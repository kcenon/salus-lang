/* Standalone C99 separated audit, operational log, and metrics implementation
 * of runtime/abi/salus_rt_observability.h (CL-04, CL-10).
 *
 * - Audit channel: append-only JSONL/delimited log with SHA-256 rolling hash chain and fsync.
 * - Operational log channel: refuses to share a path with any audit sink (in-process or via
 *   #SALUS_AUDIT_V2 disk header) and automatically redacts PHI/RRN/SSN/Bearer/Basic/HL7 patterns.
 * - Metrics channel: bounded counter and latency-histogram tables.
 */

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

static int parse_canonical_i64(const char* s, int64_t* out) {
    if (!s || s[0] == '\0') return 0;
    const char* p = s;
    if (*p == '-') {
        ++p;
        if (*p < '1' || *p > '9') return 0;
    } else {
        if (*p < '0' || *p > '9') return 0;
        if (*p == '0' && p[1] != '\0') return 0;
    }
    while (*p) {
        if (*p < '0' || *p > '9') return 0;
        ++p;
    }
    errno = 0;
    char* endp = NULL;
    long long v = strtoll(s, &endp, 10);
    if (errno != 0 || !endp || *endp != '\0') return 0;
    *out = (int64_t)v;
    return 1;
}

static int read_audit_line(FILE* fp, char* buf, size_t cap, int* had_nul, int* io_err) {
    *had_nul = 0;
    *io_err = 0;
    size_t len = 0;
    int ch = 0;
    while ((ch = fgetc(fp)) != EOF) {
        if (ch == '\0') {
            *had_nul = 1;
            return 1;
        }
        if (ch == '\n') {
            buf[len] = '\0';
            return 1;
        }
        if (len + 1 >= cap) {
            *had_nul = 1;
            return 1;
        }
        buf[len++] = (char)ch;
    }
    if (ferror(fp)) {
        *io_err = 1;
        return 0;
    }
    if (len > 0) {
        buf[len] = '\0';
        return 1;
    }
    return 0;
}

static int parse_canonical_hex256(const char* s) {
    if (!s || strlen(s) != 64) return 0;
    for (int i = 0; i < 64; ++i) {
        char c = s[i];
        int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return 0;
    }
    return 1;
}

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

static AuditSink g_audits[MAX_SINKS];
static LogSink g_logs[MAX_SINKS];
static CounterEntry g_counters[MAX_METRICS];
static HistEntry g_hists[MAX_METRICS];
static pthread_mutex_t g_obs_mu = PTHREAD_MUTEX_INITIALIZER;

static int32_t encode_obs_handle(int idx, uint32_t gen) {
    return (int32_t)(((gen & 0x7FFFFFu) << 8) | (uint32_t)(idx + 1));
}

static AuditSink* get_audit_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_SINKS || gen == 0) return NULL;
    return (g_audits[idx].in_use && g_audits[idx].gen == gen) ? &g_audits[idx] : NULL;
}

static LogSink* get_log_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_SINKS || gen == 0) return NULL;
    return (g_logs[idx].in_use && g_logs[idx].gen == gen) ? &g_logs[idx] : NULL;
}

static void compute_audit_hash(
    const char* prev_hash,
    int64_t seq,
    const char* actor,
    const char* action,
    const char* resource_id,
    int64_t ts_ms,
    char out_hex[65]) {
    char header[192];
    uint8_t digest[32];
    salus_sha256_ctx ctx;
    snprintf(header, sizeof(header), "%s|%lld|%lld|",
             prev_hash, (long long)seq, (long long)ts_ms);
    salus_sha256_init(&ctx);
    salus_sha256_update(&ctx, (const uint8_t*)header, strlen(header));
    salus_sha256_update(&ctx, (const uint8_t*)actor, strlen(actor));
    salus_sha256_update(&ctx, (const uint8_t*)"|", 1u);
    salus_sha256_update(&ctx, (const uint8_t*)action, strlen(action));
    salus_sha256_update(&ctx, (const uint8_t*)"|", 1u);
    salus_sha256_update(&ctx, (const uint8_t*)resource_id, strlen(resource_id));
    salus_sha256_final(&ctx, digest);
    salus_sha256_to_hex(digest, sizeof(digest), out_hex);
    salus_sha256_wipe(digest, sizeof(digest));
}

static int file_has_audit_magic(const char* path) {
    int rfd = open(path, O_RDONLY | O_NOFOLLOW);
    if (rfd < 0) return 0;
    char hdr[16];
    ssize_t n = read(rfd, hdr, 15);
    close(rfd);
    if (n == 15 && memcmp(hdr, AUDIT_MAGIC, 15) == 0) return 1;
    return 0;
}

static void normalize_obs_path(const char* in, char* out, size_t out_cap) {
    if (!in || out_cap == 0) return;
    while (in[0] == '.' && in[1] == '/') {
        in += 2;
        while (*in == '/') ++in;
    }
    size_t w = 0;
    int prev_slash = 0;
    for (; *in && w + 1 < out_cap; ++in) {
        if (*in == '/') {
            if (prev_slash) continue;
            prev_slash = 1;
        } else {
            prev_slash = 0;
        }
        out[w++] = *in;
    }
    out[w] = '\0';
}

static int path_in_audit_sinks(const char* norm_path) {
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (g_audits[i].in_use && strcmp(g_audits[i].path, norm_path) == 0) return 1;
    }
    return 0;
}

static int path_in_log_sinks(const char* norm_path) {
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (g_logs[i].in_use && strcmp(g_logs[i].path, norm_path) == 0) return 1;
    }
    return 0;
}

static int dev_ino_in_audit_sinks(dev_t dev, ino_t ino) {
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (g_audits[i].in_use && g_audits[i].has_dev_ino &&
            g_audits[i].dev == dev && g_audits[i].ino == ino) {
            return 1;
        }
    }
    return 0;
}

static int dev_ino_in_log_sinks(dev_t dev, ino_t ino) {
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (g_logs[i].in_use && g_logs[i].has_dev_ino &&
            g_logs[i].dev == dev && g_logs[i].ino == ino) {
            return 1;
        }
    }
    return 0;
}

const char* salus_rt_obs_backend_name(void) {
    return "standalone-obs";
}

int32_t salus_rt_audit_open(const char* path) {
    if (!path || path[0] == '\0' || strlen(path) >= MAX_PATH_LEN) return SALUS_OBS_ERR_INVALID;
    char norm[MAX_PATH_LEN];
    normalize_obs_path(path, norm, sizeof(norm));
    pthread_mutex_lock(&g_obs_mu);
    if (path_in_log_sinks(norm) || path_in_audit_sinks(norm)) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_CHANNEL_COLLISION;
    }
    struct stat pre_st;
    if (stat(path, &pre_st) == 0 &&
        (dev_ino_in_log_sinks(pre_st.st_dev, pre_st.st_ino) ||
         dev_ino_in_audit_sinks(pre_st.st_dev, pre_st.st_ino))) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_CHANNEL_COLLISION;
    }
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (!g_audits[i].in_use) {
            int fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
            if (fd < 0) {
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            (void)fchmod(fd, 0600);
            FILE* fp = fdopen(fd, "a+");
            if (!fp) {
                close(fd);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            struct stat fd_st;
            if (fstat(fileno(fp), &fd_st) != 0) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            if (dev_ino_in_log_sinks(fd_st.st_dev, fd_st.st_ino) ||
                dev_ino_in_audit_sinks(fd_st.st_dev, fd_st.st_ino)) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_CHANNEL_COLLISION;
            }
            /* Recover existing chain state (seq, last_hash) on reopen so restarts preserve chain continuity. */
            rewind(fp);
            char line[4096];
            char expected_prev[65];
            memset(expected_prev, '0', 64);
            expected_prev[64] = '\0';
            int64_t expected_seq = 1;
            char recovered_hash[65];
            memset(recovered_hash, '0', 64);
            recovered_hash[64] = '\0';
            int64_t recovered_seq = 0;
            int saw_magic = 0;
            int line_no = 0;
            int had_nul = 0;
            int io_err = 0;
            while (read_audit_line(fp, line, sizeof(line), &had_nul, &io_err)) {
                line_no++;
                if (had_nul) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_TAMPERED;
                }
                size_t len = strlen(line);
                while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
                if (line_no == 1 && strcmp(line, AUDIT_MAGIC) == 0) {
                    saw_magic = 1;
                    continue;
                }
                if (len == 0) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_TAMPERED;
                }
                char* fields[7];
                int count = 0;
                char* p = line;
                fields[count++] = p;
                while (*p && count < 7) {
                    if (*p == '|') { *p = '\0'; fields[count++] = p + 1; }
                    ++p;
                }
                if (count != 7 ||
                    fields[2][0] == '\0' || fields[3][0] == '\0' || fields[4][0] == '\0' ||
                    strlen(fields[2]) > 256 || strlen(fields[3]) > 256 || strlen(fields[4]) > 1024) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_TAMPERED;
                }
                int64_t seq = 0;
                int64_t ts_ms = 0;
                char recomputed[65];
                if (!parse_canonical_i64(fields[0], &seq) ||
                    !parse_canonical_i64(fields[1], &ts_ms) ||
                    !parse_canonical_hex256(fields[5]) ||
                    !parse_canonical_hex256(fields[6]) ||
                    seq != expected_seq ||
                    strcmp(fields[5], expected_prev) != 0) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_TAMPERED;
                }
                compute_audit_hash(expected_prev, seq, fields[2], fields[3], fields[4], ts_ms, recomputed);
                if (strcmp(recomputed, fields[6]) != 0) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_TAMPERED;
                }
                memcpy(recovered_hash, fields[6], 65);
                recovered_seq = seq;
                memcpy(expected_prev, fields[6], 65);
                expected_seq++;
            }
            if (io_err) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            if (fseek(fp, 0, SEEK_END) != 0) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            if (line_no == 0 && !saw_magic) {
                if (fprintf(fp, "%s\n", AUDIT_MAGIC) < 0 || fflush(fp) != 0 || fsync(fileno(fp)) != 0) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_IO;
                }
            }
            uint32_t next_gen = (g_audits[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
            g_audits[i].in_use = 1;
            g_audits[i].poisoned = 0;
            g_audits[i].gen = next_gen;
            g_audits[i].fp = fp;
            snprintf(g_audits[i].path, sizeof(g_audits[i].path), "%s", norm);
            g_audits[i].has_dev_ino = 1;
            g_audits[i].dev = fd_st.st_dev;
            g_audits[i].ino = fd_st.st_ino;
            memcpy(g_audits[i].last_hash, recovered_hash, 65);
            g_audits[i].seq = recovered_seq;
            int32_t h = encode_obs_handle(i, next_gen);
            pthread_mutex_unlock(&g_obs_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
}

static int64_t count_sensitive_patterns(const char* msg);

static int ci_starts_with(const char* p, size_t rem, const char* lit, size_t lit_len) {
    if (rem < lit_len) return 0;
    for (size_t i = 0; i < lit_len; ++i) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)lit[i])) return 0;
    }
    return 1;
}

static int is_kr_rrn13_at(const char* msg, size_t n, size_t i) {
    if (i + 13 > n) return 0;
    if (i > 0 && isalnum((unsigned char)msg[i - 1])) return 0;
    if (i + 13 < n && isalnum((unsigned char)msg[i + 13])) return 0;
    for (size_t k = 0; k < 13; ++k) {
        if (!isdigit((unsigned char)msg[i + k])) return 0;
    }
    int mm = (msg[i + 2] - '0') * 10 + (msg[i + 3] - '0');
    int dd = (msg[i + 4] - '0') * 10 + (msg[i + 5] - '0');
    char g = msg[i + 6];
    return mm >= 1 && mm <= 12 && dd >= 1 && dd <= 31 && (g >= '1' && g <= '4');
}

static int is_ssn_at(const char* s, size_t n, size_t i) {
    if (i + 11u > n) return 0;
    if (i > 0u && isdigit((unsigned char)s[i - 1])) return 0;
    if (i + 11u < n && isdigit((unsigned char)s[i + 11])) return 0;
    if (s[i + 3] != '-' || s[i + 6] != '-') return 0;
    for (size_t k = 0; k < 11u; ++k) {
        if (k == 3u || k == 6u) continue;
        if (!isdigit((unsigned char)s[i + k])) return 0;
    }
    return 1;
}

static int is_rrn_dash_at(const char* s, size_t n, size_t i) {
    if (i + 14u > n) return 0;
    if (i > 0u && isdigit((unsigned char)s[i - 1])) return 0;
    if (i + 14u < n && isdigit((unsigned char)s[i + 14])) return 0;
    if (s[i + 6] != '-') return 0;
    for (size_t k = 0; k < 14u; ++k) {
        if (k == 6u) continue;
        if (!isdigit((unsigned char)s[i + k])) return 0;
    }
    return 1;
}

int32_t salus_rt_audit_append(
    int32_t handle,
    const char* actor,
    const char* action,
    const char* resource_id,
    int64_t ts_ms) {
    if (!actor || !actor[0] || !action || !action[0] || !resource_id || !resource_id[0]) {
        return SALUS_OBS_ERR_INVALID;
    }
    if (strchr(actor, '\n') || strchr(action, '\n') || strchr(resource_id, '\n') ||
        strchr(actor, '\r') || strchr(action, '\r') || strchr(resource_id, '\r') ||
        strchr(actor, '|') || strchr(action, '|') || strchr(resource_id, '|')) {
        return SALUS_OBS_ERR_INVALID;
    }
    if (strlen(actor) > 256 || strlen(action) > 256 || strlen(resource_id) > 1024) {
        return SALUS_OBS_ERR_INVALID;
    }
    if (count_sensitive_patterns(actor) > 0 || count_sensitive_patterns(action) > 0 ||
        count_sensitive_patterns(resource_id) > 0) {
        return SALUS_OBS_ERR_INVALID;
    }
    pthread_mutex_lock(&g_obs_mu);
    AuditSink* s = get_audit_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    if (s->poisoned) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    int64_t seq = s->seq + 1;
    char prev[65];
    memcpy(prev, s->last_hash, 65);
    char hash[65];
    compute_audit_hash(prev, seq, actor, action, resource_id, ts_ms, hash);

    if (fprintf(s->fp, "%lld|%lld|%s|%s|%s|%s|%s\n",
                (long long)seq, (long long)ts_ms, actor, action, resource_id,
                prev, hash) < 0) {
        s->poisoned = 1;
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    if (fflush(s->fp) != 0 || fsync(fileno(s->fp)) != 0) {
        s->poisoned = 1;
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    s->seq = seq;
    memcpy(s->last_hash, hash, 65);
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

static int verify_audit_file_chain(
    const char* path,
    int64_t query_seq,
    int* out_saw_query_seq,
    char out_query_hash[65],
    int64_t* out_last_seq,
    char out_last_hash[65]) {
    if (!path || path[0] == '\0' || strlen(path) >= MAX_PATH_LEN) return SALUS_OBS_ERR_INVALID;
    struct stat st;
    if (lstat(path, &st) != 0 || S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) return SALUS_OBS_ERR_IO;
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return SALUS_OBS_ERR_IO;
    FILE* fp = fdopen(fd, "r");
    if (!fp) {
        close(fd);
        return SALUS_OBS_ERR_IO;
    }

    char line[4096];
    char expected_prev[65];
    memset(expected_prev, '0', 64);
    expected_prev[64] = '\0';
    int64_t expected_seq = 1;
    int64_t last_seq = 0;
    char last_hash[65];
    memset(last_hash, '0', 64);
    last_hash[64] = '\0';
    if (out_saw_query_seq) *out_saw_query_seq = (query_seq == 0) ? 1 : 0;
    if (out_query_hash) {
        memset(out_query_hash, '0', 64);
        out_query_hash[64] = '\0';
    }
    int line_no = 0;
    int had_nul = 0;
    int io_err = 0;
    while (read_audit_line(fp, line, sizeof(line), &had_nul, &io_err)) {
        line_no++;
        if (had_nul) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (line_no == 1 && strcmp(line, AUDIT_MAGIC) == 0) continue;
        if (len == 0) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }

        char* fields[7];
        int count = 0;
        char* p = line;
        fields[count++] = p;
        while (*p && count < 7) {
            if (*p == '|') {
                *p = '\0';
                fields[count++] = p + 1;
            }
            ++p;
        }
        if (count != 7 ||
            fields[2][0] == '\0' || fields[3][0] == '\0' || fields[4][0] == '\0' ||
            strlen(fields[2]) > 256 || strlen(fields[3]) > 256 || strlen(fields[4]) > 1024) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        int64_t seq = 0;
        int64_t ts_ms = 0;
        char recomputed[65];
        if (!parse_canonical_i64(fields[0], &seq) ||
            !parse_canonical_i64(fields[1], &ts_ms) ||
            !parse_canonical_hex256(fields[5]) ||
            !parse_canonical_hex256(fields[6]) ||
            seq != expected_seq ||
            strcmp(fields[5], expected_prev) != 0) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        compute_audit_hash(expected_prev, seq, fields[2], fields[3], fields[4], ts_ms, recomputed);
        if (strcmp(recomputed, fields[6]) != 0) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        memcpy(last_hash, fields[6], 65);
        last_seq = seq;
        if (query_seq > 0 && seq == query_seq) {
            if (out_saw_query_seq) *out_saw_query_seq = 1;
            if (out_query_hash) memcpy(out_query_hash, fields[6], 65);
        }
        memcpy(expected_prev, fields[6], 65);
        expected_seq++;
    }
    if (io_err || ferror(fp)) {
        fclose(fp);
        return SALUS_OBS_ERR_IO;
    }
    fclose(fp);
    if (out_last_seq) *out_last_seq = last_seq;
    if (out_last_hash) memcpy(out_last_hash, last_hash, 65);
    return SALUS_OBS_OK;
}

static int parse_hmac_key_hex(const char* hex, uint8_t out_key[128], size_t* out_len) {
    if (!hex || !out_len) return 0;
    size_t hlen = strlen(hex);
    if (hlen < 32u || hlen > 256u || (hlen % 2u) != 0u) return 0;
    size_t klen = hlen / 2u;
    if (!salus_sha256_from_hex(hex, hlen, out_key, klen)) {
        salus_sha256_wipe(out_key, 128u);
        return 0;
    }
    *out_len = klen;
    return 1;
}

static void compute_checkpoint_mac(
    const uint8_t* key,
    size_t key_len,
    int64_t seq,
    const char* head_hash,
    uint8_t out_mac[32]) {
    char msg[128];
    snprintf(msg, sizeof(msg), "%lld|%s", (long long)seq, head_hash);
    salus_hmac_sha256_domain(
        key,
        key_len,
        (const uint8_t*)CHECKPOINT_DOMAIN,
        strlen(CHECKPOINT_DOMAIN),
        (const uint8_t*)msg,
        strlen(msg),
        out_mac);
    salus_sha256_wipe(msg, sizeof(msg));
}

int32_t salus_rt_audit_verify_chain(const char* path) {
    return verify_audit_file_chain(path, -1, NULL, NULL, NULL, NULL);
}

int32_t salus_rt_audit_write_checkpoint(
    const char* audit_path,
    const char* checkpoint_path,
    const char* hmac_key_hex) {
    if (!audit_path || audit_path[0] == '\0' || strlen(audit_path) >= MAX_PATH_LEN ||
        !checkpoint_path || checkpoint_path[0] == '\0' || strlen(checkpoint_path) >= MAX_PATH_LEN) {
        return SALUS_OBS_ERR_INVALID;
    }
    uint8_t key[128];
    size_t key_len = 0;
    if (!parse_hmac_key_hex(hmac_key_hex, key, &key_len)) {
        return SALUS_OBS_ERR_INVALID;
    }

    char norm_audit[MAX_PATH_LEN];
    char norm_cp[MAX_PATH_LEN];
    normalize_obs_path(audit_path, norm_audit, sizeof(norm_audit));
    normalize_obs_path(checkpoint_path, norm_cp, sizeof(norm_cp));

    pthread_mutex_lock(&g_obs_mu);
    if (strcmp(norm_audit, norm_cp) == 0 ||
        path_in_audit_sinks(norm_cp) ||
        path_in_log_sinks(norm_cp) ||
        file_has_audit_magic(checkpoint_path)) {
        pthread_mutex_unlock(&g_obs_mu);
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_CHANNEL_COLLISION;
    }
    struct stat a_st;
    int has_a_st = (stat(audit_path, &a_st) == 0);
    struct stat cp_st;
    if (stat(checkpoint_path, &cp_st) == 0) {
        if ((has_a_st && a_st.st_dev == cp_st.st_dev && a_st.st_ino == cp_st.st_ino) ||
            dev_ino_in_audit_sinks(cp_st.st_dev, cp_st.st_ino) ||
            dev_ino_in_log_sinks(cp_st.st_dev, cp_st.st_ino)) {
            pthread_mutex_unlock(&g_obs_mu);
            salus_sha256_wipe(key, sizeof(key));
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
    }
    struct stat cp_lst;
    if (lstat(checkpoint_path, &cp_lst) == 0 && (S_ISDIR(cp_lst.st_mode) || S_ISLNK(cp_lst.st_mode))) {
        pthread_mutex_unlock(&g_obs_mu);
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_IO;
    }

    int64_t head_seq = 0;
    char head_hash[65];
    int32_t vrc = verify_audit_file_chain(audit_path, -1, NULL, NULL, &head_seq, head_hash);
    if (vrc != SALUS_OBS_OK) {
        pthread_mutex_unlock(&g_obs_mu);
        salus_sha256_wipe(key, sizeof(key));
        return vrc;
    }

    uint8_t mac[32];
    compute_checkpoint_mac(key, key_len, head_seq, head_hash, mac);
    salus_sha256_wipe(key, sizeof(key));
    char mac_hex[65];
    salus_sha256_to_hex(mac, sizeof(mac), mac_hex);
    salus_sha256_wipe(mac, sizeof(mac));

    struct stat dst_st;
    if (lstat(checkpoint_path, &dst_st) == 0) {
        if (S_ISLNK(dst_st.st_mode)) {
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_ERR_IO;
        }
        if ((has_a_st && a_st.st_dev == dst_st.st_dev && a_st.st_ino == dst_st.st_ino) ||
            dev_ino_in_audit_sinks(dst_st.st_dev, dst_st.st_ino) ||
            dev_ino_in_log_sinks(dst_st.st_dev, dst_st.st_ino)) {
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_ERR_CHANNEL_COLLISION;
        }
    } else if (errno != ENOENT) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }

    static uint64_t g_ckpt_tmp_seq = 0;
    g_ckpt_tmp_seq += 1;
    char tmp_path[MAX_PATH_LEN + 64];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld.%llu",
                      checkpoint_path, (long)getpid(), (unsigned long long)g_ckpt_tmp_seq);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    (void)fchmod(fd, 0600);
    FILE* fp = fdopen(fd, "w");
    if (!fp) {
        close(fd);
        (void)unlink(tmp_path);
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    if (fprintf(fp, "%s\n%lld|%s|%s\n", CHECKPOINT_MAGIC, (long long)head_seq, head_hash, mac_hex) < 0 ||
        fflush(fp) != 0 || fsync(fileno(fp)) != 0) {
        fclose(fp);
        (void)unlink(tmp_path);
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    if (fclose(fp) != 0 || rename(tmp_path, checkpoint_path) != 0) {
        (void)unlink(tmp_path);
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    const char* slash = strrchr(checkpoint_path, '/');
    if (slash) {
        size_t dlen = (size_t)(slash - checkpoint_path);
        char dir_buf[MAX_PATH_LEN + 1];
        if (dlen == 0u) {
            int dfd = open("/", O_RDONLY);
            if (dfd >= 0) { (void)fsync(dfd); close(dfd); }
        } else if (dlen < sizeof(dir_buf)) {
            memcpy(dir_buf, checkpoint_path, dlen);
            dir_buf[dlen] = '\0';
            int dfd = open(dir_buf, O_RDONLY);
            if (dfd >= 0) { (void)fsync(dfd); close(dfd); }
        }
    } else {
        int dfd = open(".", O_RDONLY);
        if (dfd >= 0) { (void)fsync(dfd); close(dfd); }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

int32_t salus_rt_audit_verify_with_checkpoint(
    const char* audit_path,
    const char* checkpoint_path,
    const char* hmac_key_hex) {
    if (!audit_path || audit_path[0] == '\0' || strlen(audit_path) >= MAX_PATH_LEN ||
        !checkpoint_path || checkpoint_path[0] == '\0' || strlen(checkpoint_path) >= MAX_PATH_LEN) {
        return SALUS_OBS_ERR_INVALID;
    }
    uint8_t key[128];
    size_t key_len = 0;
    if (!parse_hmac_key_hex(hmac_key_hex, key, &key_len)) {
        return SALUS_OBS_ERR_INVALID;
    }

    struct stat cp_lst;
    if (lstat(checkpoint_path, &cp_lst) != 0 || S_ISDIR(cp_lst.st_mode) || S_ISLNK(cp_lst.st_mode)) {
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_IO;
    }
    int fd = open(checkpoint_path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_IO;
    }
    FILE* fp = fdopen(fd, "r");
    if (!fp) {
        close(fd);
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_IO;
    }

    char line1[256];
    char line2[512];
    char extra[64];
    int had_nul = 0;
    int io_err = 0;
    if (!read_audit_line(fp, line1, sizeof(line1), &had_nul, &io_err)) {
        fclose(fp);
        salus_sha256_wipe(key, sizeof(key));
        return io_err ? SALUS_OBS_ERR_IO : SALUS_OBS_ERR_TAMPERED;
    }
    if (had_nul) {
        fclose(fp);
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_TAMPERED;
    }
    size_t l1 = strlen(line1);
    while (l1 > 0 && (line1[l1 - 1] == '\n' || line1[l1 - 1] == '\r')) line1[--l1] = '\0';
    if (strcmp(line1, CHECKPOINT_MAGIC) != 0) {
        fclose(fp);
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_TAMPERED;
    }

    if (!read_audit_line(fp, line2, sizeof(line2), &had_nul, &io_err) || had_nul) {
        fclose(fp);
        salus_sha256_wipe(key, sizeof(key));
        return io_err ? SALUS_OBS_ERR_IO : SALUS_OBS_ERR_TAMPERED;
    }
    if (read_audit_line(fp, extra, sizeof(extra), &had_nul, &io_err) || io_err || had_nul) {
        fclose(fp);
        salus_sha256_wipe(key, sizeof(key));
        return io_err ? SALUS_OBS_ERR_IO : SALUS_OBS_ERR_TAMPERED;
    }
    fclose(fp);

    size_t l2 = strlen(line2);
    while (l2 > 0 && (line2[l2 - 1] == '\n' || line2[l2 - 1] == '\r')) line2[--l2] = '\0';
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
        !parse_canonical_i64(cp_fields[0], &cp_seq) || cp_seq < 0 ||
        !parse_canonical_hex256(cp_fields[1]) ||
        !parse_canonical_hex256(cp_fields[2]) ||
        !salus_sha256_from_hex(cp_fields[2], 64u, file_mac, sizeof(file_mac))) {
        salus_sha256_wipe(key, sizeof(key));
        return SALUS_OBS_ERR_TAMPERED;
    }
    uint8_t expected_mac[32];
    compute_checkpoint_mac(key, key_len, cp_seq, cp_fields[1], expected_mac);
    salus_sha256_wipe(key, sizeof(key));
    int mac_ok = salus_sha256_ct_eq(file_mac, expected_mac, sizeof(expected_mac));
    salus_sha256_wipe(file_mac, sizeof(file_mac));
    salus_sha256_wipe(expected_mac, sizeof(expected_mac));
    if (!mac_ok) {
        return SALUS_OBS_ERR_TAMPERED;
    }

    int saw_cp = 0;
    char actual_cp_hash[65];
    int64_t last_seq = 0;
    int32_t vrc = verify_audit_file_chain(audit_path, cp_seq, &saw_cp, actual_cp_hash, &last_seq, NULL);
    if (vrc != SALUS_OBS_OK) return vrc;
    if (!saw_cp || last_seq < cp_seq || strcmp(actual_cp_hash, cp_fields[1]) != 0) {
        return SALUS_OBS_ERR_TAMPERED;
    }
    return SALUS_OBS_OK;
}

int32_t salus_rt_audit_close(int32_t handle) {
    pthread_mutex_lock(&g_obs_mu);
    AuditSink* s = get_audit_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    uint32_t prev_gen = s->gen;
    fclose(s->fp);
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} ObsStrBuf;

static int obs_buf_append(ObsStrBuf* b, const char* s, size_t n) {
    if (!b) return 1;
    if (b->len + n + 1u > b->cap) {
        size_t ncap = b->cap == 0u ? 128u : b->cap;
        while (ncap < b->len + n + 1u) {
            if (ncap > SIZE_MAX / 2u) return 0;
            ncap *= 2u;
        }
        char* p = (char*)realloc(b->data, ncap);
        if (!p) return 0;
        b->data = p;
        b->cap = ncap;
    }
    if (n > 0u) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 1;
}

static int obs_buf_append_cstr(ObsStrBuf* b, const char* lit) {
    return obs_buf_append(b, lit, strlen(lit));
}

static int is_unicode_phi_letter(uint32_t cp) {
    if (cp < 0x80u) return isalpha((unsigned char)cp) != 0;
    if (cp == 0x00A0u) return 0;
    if (cp >= 0x2000u && cp <= 0x206Fu) return 0;
    if (cp >= 0x3000u && cp <= 0x303Fu) return 0;
    if ((cp >= 0xFF01u && cp <= 0xFF0Fu) || (cp >= 0xFF1Au && cp <= 0xFF20u)) return 0;
    return 1;
}

static int decode_utf8_cp(const unsigned char* s, size_t n, size_t pos, uint32_t* out_cp) {
    if (pos >= n) return 0;
    unsigned char b0 = s[pos];
    if (b0 < 0x80u) {
        *out_cp = b0;
        return 1;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (b0 < 0xC2u || pos + 1u >= n) return 0;
        unsigned char b1 = s[pos + 1u];
        if ((b1 & 0xC0u) != 0x80u) return 0;
        *out_cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        return 2;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 2u >= n) return 0;
        unsigned char b1 = s[pos + 1u];
        unsigned char b2 = s[pos + 2u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0;
        if (b0 == 0xE0u && b1 < 0xA0u) return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
        if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;
        *out_cp = cp;
        return 3;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (b0 > 0xF4u || pos + 3u >= n) return 0;
        unsigned char b1 = s[pos + 1u];
        unsigned char b2 = s[pos + 2u];
        unsigned char b3 = s[pos + 3u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12) |
                      ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0;
        *out_cp = cp;
        return 4;
    }
    return 0;
}

static int is_preceded_by_phi_letter(const char* s, size_t pos) {
    if (pos == 0u) return 0;
    const unsigned char* u = (const unsigned char*)s;
    size_t start = pos - 1u;
    size_t back = 0u;
    while (start > 0u && back < 3u && (u[start] & 0xC0u) == 0x80u) {
        --start;
        ++back;
    }
    uint32_t cp_before = 0u;
    int len_before = decode_utf8_cp(u, pos, start, &cp_before);
    return len_before > 0 && start + (size_t)len_before == pos && is_unicode_phi_letter(cp_before);
}

static int is_phi_apostrophe_inner(const char* s, size_t n, size_t pos) {
    if (pos == 0u || pos + 1u >= n || !is_preceded_by_phi_letter(s, pos)) return 0;
    const unsigned char* u = (const unsigned char*)s;
    uint32_t cp_after = 0u;
    int len_after = decode_utf8_cp(u, n, pos + 1u, &cp_after);
    return len_after > 0 && is_unicode_phi_letter(cp_after);
}

static int is_phi_stop_delim(char ch) {
    return ch == ',' || ch == ';' || ch == '|' || ch == '}' || ch == ']' || ch == ')' ||
           ch == '\r' || ch == '\n';
}

static size_t match_escaped_htab_unit(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] != '\\') return 0u;
    size_t bs = pos;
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

static size_t match_auth_scheme_sep(const char* s, size_t n, size_t pos) {
    if (pos >= n) return 0u;
    if (s[pos] == ' ' || s[pos] == '\t') return 1u;
    return match_escaped_htab_unit(s, n, pos);
}

static size_t match_spaced_ssn_at(const char* s, size_t n, size_t pos) {
    size_t p = pos;
    if (p + 3u > n) return 0u;
    for (size_t k = 0u; k < 3u; ++k) {
        if (!isdigit((unsigned char)s[p++])) return 0u;
    }
    size_t ws1 = 0u;
    while (p < n) {
        if (s[p] == ' ' || s[p] == '\t') {
            ++p;
            ++ws1;
        } else {
            size_t step = match_escaped_htab_unit(s, n, p);
            if (step == 0u) break;
            p += step;
            ++ws1;
        }
    }
    if (ws1 == 0u || p + 2u > n) return 0u;
    for (size_t k = 0u; k < 2u; ++k) {
        if (!isdigit((unsigned char)s[p++])) return 0u;
    }
    size_t ws2 = 0u;
    while (p < n) {
        if (s[p] == ' ' || s[p] == '\t') {
            ++p;
            ++ws2;
        } else {
            size_t step = match_escaped_htab_unit(s, n, p);
            if (step == 0u) break;
            p += step;
            ++ws2;
        }
    }
    if (ws2 == 0u || p + 4u > n) return 0u;
    for (size_t k = 0u; k < 4u; ++k) {
        if (!isdigit((unsigned char)s[p++])) return 0u;
    }
    if (p < n && isalnum((unsigned char)s[p])) return 0u;
    return p - pos;
}

static int is_phi_next_field(const char* s, size_t n, size_t pos) {
    size_t k = pos;
    while (k < n && (isalnum((unsigned char)s[k]) || s[k] == '_' || s[k] == '.' || s[k] == '-')) {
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

static int is_phi_boundary_after_quote(const char* s, size_t n, size_t pos) {
    if (pos >= n || is_phi_stop_delim(s[pos])) return 1;
    if (s[pos] == ' ' || s[pos] == '\t') {
        size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || is_phi_stop_delim(s[next]) || is_phi_next_field(s, n, next);
    }
    return 0;
}

static int is_phi_strict_outer_close(const char* s, size_t n, size_t pos) {
    if (pos >= n) return 1;
    char ch = s[pos];
    if (ch == '\r' || ch == '\n') return 1;
    if (ch == '}' || ch == ']' || ch == ')') {
        size_t next = pos;
        while (next < n && (s[next] == '}' || s[next] == ']' || s[next] == ')' ||
                            s[next] == ' ' || s[next] == '\t')) {
            ++next;
        }
        if (next >= n || s[next] == '\r' || s[next] == '\n' ||
            is_phi_next_field(s, n, next)) {
            return 1;
        }
        if (s[next] == ',' || s[next] == ';' || s[next] == '|') {
            ++next;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            return next >= n || s[next] == '\r' || s[next] == '\n' ||
                   is_phi_next_field(s, n, next);
        }
        return 0;
    }
    if (ch == ' ' || ch == '\t') {
        size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_phi_strict_outer_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    if (ch == ',' || ch == ';' || ch == '|') {
        size_t next = pos + 1u;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_phi_strict_outer_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    return 0;
}

static int has_structured_json_sensitive_key_at_impl(const char* s, size_t n, size_t pos, int allow_tail);

static int is_sensitive_field_start_impl(const char* s, size_t n, size_t pos, int allow_tail) {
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

static size_t match_escaped_ws_unit(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] != '\\') return 0u;
    size_t bs = pos;
    while (bs < n && s[bs] == '\\') ++bs;
    if (bs >= n) return 0u;
    if (s[bs] == 'r' || s[bs] == 'n' || s[bs] == 't' || s[bs] == 'f') {
        return (bs - pos) + 1u;
    }
    if ((s[bs] == 'u' || s[bs] == 'U') && bs + 4u < n &&
        s[bs + 1u] == '0' && s[bs + 2u] == '0') {
        char h = (char)tolower((unsigned char)s[bs + 4u]);
        if ((s[bs + 3u] == '0' && (h == '9' || h == 'a' || h == 'c' || h == 'd')) ||
            (s[bs + 3u] == '2' && h == '0')) {
            return (bs - pos) + 5u;
        }
    }
    return 0u;
}

static int is_hl7_start_boundary_at(const char* s, size_t n, size_t pos) {
    (void)n;
    if (pos == 0u) return 1;
    char prev = s[pos - 1u];
    char prev_l = (char)tolower((unsigned char)prev);
    return prev == '\r' || prev == '\n' || isspace((unsigned char)prev) ||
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

static int is_restart_sensitive_field_at_impl(const char* s, size_t n, size_t pos, int allow_tail) {
    if (pos >= n || !is_sensitive_field_start_impl(s, n, pos, allow_tail)) return 0;
    if (ci_starts_with(s + pos, n - pos, "pid|", 4) ||
        ci_starts_with(s + pos, n - pos, "nk1|", 4)) {
        return is_hl7_start_boundary_at(s, n, pos);
    }
    return 1;
}

static int is_restart_sensitive_field_at(const char* s, size_t n, size_t pos) {
    return is_restart_sensitive_field_at_impl(s, n, pos, 1);
}

static int is_escaped_ws_sensitive_at(const char* s, size_t n, size_t pos, size_t* checked_end) {
    if (pos >= n || s[pos] != '\\') return 0;
    if (checked_end && pos < *checked_end) return 0;
    size_t k = pos;
    int saw_esc = 0;
    while (k < n) {
        if (s[k] == '\\') {
            size_t step = match_escaped_ws_unit(s, n, k);
            if (step > 0u) {
                k += step;
                saw_esc = 1;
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
            size_t bs = pos;
            while (bs < n && s[bs] == '\\') ++bs;
            if (bs > *checked_end) *checked_end = bs;
        }
        return 0;
    }
    if (k < n && is_restart_sensitive_field_at(s, n, k)) {
        return 1;
    }
    if (checked_end && k > *checked_end) {
        *checked_end = k;
    }
    return 0;
}

static int is_json_key_at(const char* s, size_t n, size_t pos) {
    if (pos >= n || (s[pos] != '"' && s[pos] != '\'')) return 0;
    const char q = s[pos];
    size_t j = pos + 1u;
    size_t len = 0u;
    while (j < n && s[j] != '\r' && s[j] != '\n' && s[j] != '|') {
        if (s[j] == '\\' && j + 1u < n && s[j + 1u] != '\r' && s[j + 1u] != '\n') {
            j += 2u;
            ++len;
            continue;
        }
        if (s[j] == q) {
            if (len == 0u) return 0;
            ++j;
            while (j < n && (s[j] == ' ' || s[j] == '\t')) ++j;
            return j < n && s[j] == ':';
        }
        ++j;
        ++len;
    }
    return 0;
}

static int is_hl7_bracket_close(const char* s, size_t n, size_t pos) {
    size_t next = pos;
    while (next < n && (s[next] == '}' || s[next] == ']' || s[next] == ')' ||
                        s[next] == ' ' || s[next] == '\t')) {
        ++next;
    }
    if (next >= n || s[next] == '\r' || s[next] == '\n' ||
        is_phi_next_field(s, n, next)) {
        return 1;
    }
    if (s[next] == ',' || s[next] == ';') {
        ++next;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               is_phi_next_field(s, n, next) || is_json_key_at(s, n, next);
    }
    return 0;
}

static int is_hl7_comma_close(const char* s, size_t n, size_t pos) {
    size_t next = pos + 1u;
    while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
    return next >= n || s[next] == '\r' || s[next] == '\n' ||
           ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
            is_hl7_bracket_close(s, n, next)) ||
           is_phi_next_field(s, n, next) ||
           is_json_key_at(s, n, next);
}

static int is_hl7_outer_quote_close(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return 1;
    if (s[pos] == '}' || s[pos] == ']' || s[pos] == ')') {
        return is_hl7_bracket_close(s, n, pos);
    }
    if (s[pos] == ' ' || s[pos] == '\t') {
        size_t next = pos;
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
    return 0;
}

static int is_closing_line_quote_at(const char* s, size_t n, size_t pos, char line_quote) {
    if (line_quote == '\0' || pos >= n || s[pos] != line_quote) return 0;
    size_t qrun = 1u;
    while (pos + qrun < n && s[pos + qrun] == line_quote) ++qrun;
    const size_t after = pos + qrun;
    if ((qrun % 2u) == 1u) {
        return after >= n || isspace((unsigned char)s[after]) || is_phi_stop_delim(s[after]);
    }
    return after >= n || s[after] == '\r' || s[after] == '\n' || is_phi_stop_delim(s[after]);
}

static int is_esc_outer_close_boundary(const char* s, size_t n, size_t pos, char line_quote) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n' || is_phi_stop_delim(s[pos]) ||
        is_closing_line_quote_at(s, n, pos, line_quote) ||
        is_phi_boundary_after_quote(s, n, pos)) {
        return 1;
    }
    if ((s[pos] == '.' || s[pos] == '!' || s[pos] == '?') &&
        (pos + 1u >= n || isspace((unsigned char)s[pos + 1u]) ||
         is_phi_stop_delim(s[pos + 1u]) ||
         is_closing_line_quote_at(s, n, pos + 1u, line_quote))) {
        return 1;
    }
    return 0;
}

static int is_esc_strict_outer_close_boundary(const char* s, size_t n, size_t pos, char line_quote) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n' ||
        is_closing_line_quote_at(s, n, pos, line_quote) ||
        is_phi_strict_outer_close(s, n, pos)) {
        return 1;
    }
    if ((s[pos] == '.' || s[pos] == '!' || s[pos] == '?') &&
        (pos + 1u >= n || is_closing_line_quote_at(s, n, pos + 1u, line_quote) ||
         is_phi_strict_outer_close(s, n, pos + 1u))) {
        return 1;
    }
    return 0;
}

static int is_kv_assignment_at(const char* s, size_t n, size_t pos, char line_quote,
                               size_t* esc_checked_end) {
    size_t k = pos;
    while (k < n && (isalnum((unsigned char)s[k]) || s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
    }
    if (k == pos || k >= n || s[k] != '=') return 0;
    size_t v = k + 1u;
    if (v >= n || s[v] == '=' || isspace((unsigned char)s[v]) || is_phi_stop_delim(s[v]) ||
        match_escaped_ws_unit(s, n, v) > 0u) {
        return 0;
    }
    size_t p = v;
    int saw_quote = 0;
    char first_q = '\0';
    size_t first_bs = 0u;
    while (p < n) {
        if (s[p] == '"' || s[p] == '\'') {
            if (!saw_quote) { first_q = s[p]; first_bs = 0u; }
            saw_quote = 1;
            ++p;
            continue;
        }
        if (s[p] == '\\') {
            size_t bs = 0u;
            while (p + bs < n && s[p + bs] == '\\') ++bs;
            if (p + bs < n &&
                (((bs % 2u) == 1u && (s[p + bs] == '"' || s[p + bs] == '\'')) ||
                 ((bs % 2u) == 0u && bs >= 2u && line_quote != '\'' && s[p + bs] == '\''))) {
                if (!saw_quote) { first_q = s[p + bs]; first_bs = bs; }
                saw_quote = 1;
                p += bs + 1u;
                continue;
            }
        }
        break;
    }
    if (!saw_quote) {
        size_t u = v;
        while (u < n && (s[u] == '.' || s[u] == '!' || s[u] == '?' || s[u] == ':')) ++u;
        if (u > v) {
            int at_quote_end = (u < n && (s[u] == '"' || s[u] == '\''));
            if (!at_quote_end && u < n && s[u] == '\\') {
                size_t qbs = 0u;
                while (u + qbs < n && s[u + qbs] == '\\') ++qbs;
                if (qbs > 0u && u + qbs < n && (s[u + qbs] == '"' || s[u + qbs] == '\'')) {
                    at_quote_end = 1;
                }
            }
            if (at_quote_end || u >= n || isspace((unsigned char)s[u]) || is_phi_stop_delim(s[u]) ||
                match_escaped_ws_unit(s, n, u) > 0u ||
                is_closing_line_quote_at(s, n, u, line_quote) ||
                is_restart_sensitive_field_at(s, n, u)) {
                return 0;
            }
        }
        return 1;
    }
    if (p >= n || isspace((unsigned char)s[p]) || is_phi_stop_delim(s[p]) ||
        match_escaped_ws_unit(s, n, p) > 0u ||
        is_restart_sensitive_field_at(s, n, p) ||
        s[p] == '.' || s[p] == '!' || s[p] == '?' || s[p] == ':') {
        return 0;
    }
    size_t qscan = p;
    while (qscan < n && s[qscan] != '\r' && s[qscan] != '\n') {
        if (is_phi_stop_delim(s[qscan]) ||
            is_escaped_ws_sensitive_at(s, n, qscan, esc_checked_end) ||
            is_restart_sensitive_field_at(s, n, qscan)) {
            return 0;
        }
        if (first_bs > 0u) {
            if (line_quote != '\0' && s[qscan] == line_quote &&
                is_closing_line_quote_at(s, n, qscan, line_quote)) {
                return 0;
            }
            if (s[qscan] == '\\') {
                size_t cbs = 0u;
                while (qscan + cbs < n && s[qscan + cbs] == '\\') ++cbs;
                if ((cbs % 2u) == (first_bs % 2u) && cbs >= first_bs && qscan + cbs < n &&
                    s[qscan + cbs] == first_q) {
                    return 1;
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
                size_t qr = 1u;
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
                return 1;
            }
        }
        ++qscan;
    }
    return 0;
}

static size_t match_esc_quote_unit_at(const char* s, size_t n, size_t pos, size_t min_bs,
                                      int exact_bs, char esc_q, size_t q_mult,
                                      size_t tail_bs, size_t tail_count,
                                      int* out_extra_quotes) {
    (void)exact_bs;
    if (out_extra_quotes) *out_extra_quotes = 0;
    if (pos >= n || s[pos] != '\\') return 0u;
    size_t bs = 0u;
    while (pos + bs < n && bs <= min_bs && s[pos + bs] == '\\') ++bs;
    if (bs == 0u || bs != min_bs) return 0u;
    if (pos + bs >= n || s[pos + bs] != esc_q) return 0u;
    size_t q = 0u;
    while (pos + bs + q < n && q <= q_mult && s[pos + bs + q] == esc_q) ++q;
    if (q < q_mult) return 0u;
    size_t cur = pos + bs + q_mult;
    if (q > q_mult) {
        if (tail_count > 0u) return 0u;
        if (out_extra_quotes) *out_extra_quotes = 1;
        return cur;
    }
    for (size_t t = 0u; t < tail_count; ++t) {
        if (cur >= n || s[cur] != '\\') return 0u;
        size_t tb = 0u;
        while (cur + tb < n && tb <= tail_bs && s[cur + tb] == '\\') ++tb;
        if (tb != tail_bs || cur + tb >= n || s[cur + tb] != esc_q) return 0u;
        size_t tq = 0u;
        while (cur + tb + tq < n && tq <= q_mult && s[cur + tb + tq] == esc_q) ++tq;
        if (tq < q_mult) return 0u;
        cur += tb + q_mult;
        if (tq > q_mult) {
            if (t + 1u < tail_count) return 0u;
            if (out_extra_quotes) *out_extra_quotes = 1;
            return cur;
        }
    }
    return cur;
}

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

static int is_after_delim_json_key_impl(const char* s, size_t n, size_t pos, int allow_tail);

static int is_escaped_ws_sensitive_bounded_at(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] != '\\') return 0;
    size_t k = pos;
    int saw_esc = 0;
    size_t steps = 0u;
    while (k < n && steps < 16u) {
        if (s[k] == '\\') {
            size_t step = match_escaped_ws_unit(s, n, k);
            if (step > 0u) {
                k += step;
                saw_esc = 1;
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
    return saw_esc && k < n && is_restart_sensitive_field_at_impl(s, n, k, 0);
}

static int is_kv_assignment_bounded_at(const char* s, size_t n, size_t pos, char line_quote) {
    size_t k = pos;
    size_t klen = 0u;
    while (k < n && klen < 64u &&
           (isalnum((unsigned char)s[k]) || s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
        ++klen;
    }
    if (k == pos || k >= n || s[k] != '=') return 0;
    size_t v = k + 1u;
    if (v >= n || s[v] == '=' || isspace((unsigned char)s[v]) || is_phi_stop_delim(s[v]) ||
        match_escaped_ws_unit(s, n, v) > 0u) {
        return 0;
    }
    size_t p = v;
    int saw_quote = 0;
    char first_q = '\0';
    size_t first_bs = 0u;
    size_t p_steps = 0u;
    while (p < n && p_steps < 16u) {
        if (s[p] == '"' || s[p] == '\'') {
            if (!saw_quote) { first_q = s[p]; first_bs = 0u; }
            saw_quote = 1;
            ++p;
            ++p_steps;
            continue;
        }
        if (s[p] == '\\') {
            size_t bs = 0u;
            while (p + bs < n && bs <= 1024u && s[p + bs] == '\\') ++bs;
            if (bs <= 1024u && p + bs < n &&
                (((bs % 2u) == 1u && (s[p + bs] == '"' || s[p + bs] == '\'')) ||
                 ((bs % 2u) == 0u && bs >= 2u && line_quote != '\'' && s[p + bs] == '\''))) {
                if (!saw_quote) { first_q = s[p + bs]; first_bs = bs; }
                saw_quote = 1;
                p += bs + 1u;
                ++p_steps;
                continue;
            }
        }
        break;
    }
    if (!saw_quote) {
        size_t u = v;
        size_t u_steps = 0u;
        while (u < n && u_steps < 16u &&
               (s[u] == '.' || s[u] == '!' || s[u] == '?' || s[u] == ':')) {
            ++u;
            ++u_steps;
        }
        if (u > v) {
            int at_quote_end = (u < n && (s[u] == '"' || s[u] == '\''));
            if (!at_quote_end && u < n && s[u] == '\\') {
                size_t qbs = 0u;
                while (u + qbs < n && qbs <= 1024u && s[u + qbs] == '\\') ++qbs;
                if (qbs > 0u && qbs <= 1024u && u + qbs < n &&
                    (s[u + qbs] == '"' || s[u + qbs] == '\'')) {
                    at_quote_end = 1;
                }
            }
            if (at_quote_end || u >= n || isspace((unsigned char)s[u]) || is_phi_stop_delim(s[u]) ||
                match_escaped_ws_unit(s, n, u) > 0u ||
                is_closing_line_quote_at(s, n, u, line_quote) ||
                is_restart_sensitive_field_at_impl(s, n, u, 0)) {
                return 0;
            }
        }
        return 1;
    }
    if (p >= n || isspace((unsigned char)s[p]) || is_phi_stop_delim(s[p]) ||
        match_escaped_ws_unit(s, n, p) > 0u ||
        is_restart_sensitive_field_at_impl(s, n, p, 0) ||
        s[p] == '.' || s[p] == '!' || s[p] == '?' || s[p] == ':') {
        return 0;
    }
    size_t qscan = p;
    size_t qsteps = 0u;
    while (qscan < n && qsteps < 128u && s[qscan] != '\r' && s[qscan] != '\n') {
        ++qsteps;
        if (is_phi_stop_delim(s[qscan]) ||
            is_escaped_ws_sensitive_bounded_at(s, n, qscan) ||
            is_restart_sensitive_field_at_impl(s, n, qscan, 0)) {
            return 0;
        }
        if (first_bs > 0u) {
            if (line_quote != '\0' && s[qscan] == line_quote &&
                is_closing_line_quote_at(s, n, qscan, line_quote)) {
                return 0;
            }
            if (s[qscan] == '\\') {
                size_t cbs = 0u;
                while (qscan + cbs < n && cbs <= 1024u && s[qscan + cbs] == '\\') ++cbs;
                if ((cbs % 2u) == (first_bs % 2u) && cbs >= first_bs && qscan + cbs < n &&
                    s[qscan + cbs] == first_q) {
                    return 1;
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
                size_t qr = 1u;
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
                return 1;
            }
        }
        ++qscan;
    }
    return 0;
}

static int is_esc_tail_close_at(const char* s, size_t n, size_t pos, char line_quote) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return 1;
    if (line_quote != '\0' && is_closing_line_quote_at(s, n, pos, line_quote)) return 1;
    if (s[pos] == ' ' || s[pos] == '\t') return 0;
    if (s[pos] == ',' || s[pos] == ';' || s[pos] == '|') {
        if ((s[pos] == ',' || s[pos] == ';') && is_after_delim_json_key_impl(s, n, pos + 1u, 0)) {
            return 1;
        }
        size_t np = pos + 1u;
        size_t ws = 0u;
        while (np < n && ws < 16u && (s[np] == ' ' || s[np] == '\t')) {
            ++np;
            ++ws;
        }
        return np >= n || s[np] == '\r' || s[np] == '\n' ||
               s[np] == '}' || s[np] == ']' || s[np] == ')' ||
               is_restart_sensitive_field_at_impl(s, n, np, 0) ||
               is_kv_assignment_bounded_at(s, n, np, line_quote);
    }
    return is_esc_strict_outer_close_boundary(s, n, pos, line_quote);
}

static int parse_esc_quote_open_at_impl(const char* s, size_t n, size_t i, char line_quote,
                                        int allow_apostrophe_after_letter,
                                        size_t max_units, size_t* out_skip_until,
                                        int allow_tail, EscQuoteSpec* out) {
    if (i >= n || s[i] != '\\') return 0;
    size_t bs_run = 0u;
    while (i + bs_run < n && s[i + bs_run] == '\\') {
        ++bs_run;
        if (max_units > 0u && !out_skip_until && bs_run > 1024u) return 0;
    }
    if (i + bs_run >= n || (s[i + bs_run] != '"' && s[i + bs_run] != '\'')) {
        return 0;
    }
    if (max_units > 0u && bs_run > 1024u) {
        if (out_skip_until && i + bs_run > *out_skip_until) {
            *out_skip_until = i + bs_run;
        }
        return 0;
    }
    const char esc_q = s[i + bs_run];
    const int even_single_q = ((bs_run % 2u) == 0u && bs_run >= 2u && esc_q == '\'' && line_quote != '\'');
    if ((bs_run % 2u) != 1u && !even_single_q) {
        return 0;
    }
    if (!allow_apostrophe_after_letter && esc_q == '\'' && is_preceded_by_phi_letter(s, i)) {
        return 0;
    }
    size_t q_mult = 0u;
    while (i + bs_run + q_mult < n && s[i + bs_run + q_mult] == esc_q) {
        ++q_mult;
        if (max_units > 0u && !out_skip_until && q_mult > 16u) return 0;
    }
    if (max_units > 0u && q_mult > 16u) {
        if (out_skip_until && i + bs_run + q_mult > 16u &&
            i + bs_run + q_mult - 16u > *out_skip_until) {
            *out_skip_until = i + bs_run + q_mult - 16u;
        }
        return 0;
    }
    size_t tail_bs = 0u;
    size_t tail_count = 0u;
    size_t p = i + bs_run + q_mult;
    if (allow_tail && bs_run > 1u && p < n && s[p] == '\\') {
        size_t tb = 0u;
        while (p + tb < n && tb < bs_run && s[p + tb] == '\\') ++tb;
        if ((tb % 2u) == (bs_run % 2u) && tb < bs_run && p + tb < n && s[p + tb] == esc_q) {
            size_t tq = 0u;
            while (p + tb + tq < n && tq <= q_mult && s[p + tb + tq] == esc_q) ++tq;
            if (tq >= q_mult) {
                size_t cand_end = p;
                size_t cand_cnt = 0u;
                while (cand_end < n && s[cand_end] == '\\') {
                    size_t cb = 0u;
                    while (cand_end + cb < n && cb <= tb && s[cand_end + cb] == '\\') ++cb;
                    if (cb != tb || cand_end + cb >= n || s[cand_end + cb] != esc_q) break;
                    size_t cq = 0u;
                    while (cand_end + cb + cq < n && cq <= q_mult && s[cand_end + cb + cq] == esc_q) ++cq;
                    if (cq < q_mult) break;
                    cand_end += cb + q_mult;
                    ++cand_cnt;
                    if (max_units > 0u && cand_cnt > max_units) {
                        if (out_skip_until && cand_end > *out_skip_until) {
                            *out_skip_until = cand_end;
                        }
                        return 0;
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
    size_t ring[16];
    const size_t ring_cap = (max_units > 0u && max_units <= 16u) ? max_units : 16u;
    ring[0] = i;
    size_t unit_count = 1u;
    size_t last_unit_start = i;
    for (;;) {
        int extra_q = 0;
        size_t next_p = match_esc_quote_unit_at(
            s, n, p, bs_run, 1, esc_q, q_mult, tail_bs, tail_count, &extra_q);
        if (next_p == 0u) break;
        if (max_units > 0u) {
            ring[unit_count % ring_cap] = p;
        }
        last_unit_start = p;
        p = next_p;
        ++unit_count;
        if (max_units > 0u && unit_count > max_units && !out_skip_until) {
            return 0;
        }
        if (extra_q) break;
    }
    if (max_units > 0u && unit_count > max_units) {
        if (out_skip_until) {
            const size_t keep_pos = ring[unit_count % ring_cap];
            if (keep_pos > *out_skip_until) *out_skip_until = keep_pos;
        }
        return 0;
    }
    out->bs_run = bs_run;
    out->esc_q = esc_q;
    out->q_mult = q_mult;
    out->tail_bs = tail_bs;
    out->tail_count = tail_count;
    out->unit_count = unit_count;
    out->last_unit_start = last_unit_start;
    out->after_open = p;
    return 1;
}

static int parse_esc_quote_open_at_bounded(const char* s, size_t n, size_t i, char line_quote,
                                           int allow_apostrophe_after_letter,
                                           size_t max_units, size_t* out_skip_until,
                                           EscQuoteSpec* out) {
    return parse_esc_quote_open_at_impl(
        s, n, i, line_quote, allow_apostrophe_after_letter, max_units, out_skip_until, 1, out);
}

static int parse_esc_quote_open_at(const char* s, size_t n, size_t i, char line_quote,
                                   int allow_apostrophe_after_letter, EscQuoteSpec* out) {
    return parse_esc_quote_open_at_impl(
        s, n, i, line_quote, allow_apostrophe_after_letter, 0u, NULL, 1, out);
}

static size_t skip_esc_ws_bounded(const char* s, size_t n, size_t pos) {
    while (pos < n) {
        if (s[pos] == ' ' || s[pos] == '\t') {
            ++pos;
            continue;
        }
        if (s[pos] == '\\') {
            size_t wstep = match_escaped_ws_unit(s, n, pos);
            if (wstep > 0u) {
                pos += wstep;
                continue;
            }
        }
        break;
    }
    return pos;
}

static int is_esc_container_close_after(const char* s, size_t n, size_t pos) {
    size_t p = skip_esc_ws_bounded(s, n, pos);
    if (p >= n) return 0;
    if (s[p] == ':' || s[p] == '}' || s[p] == ']') return 1;
    if (s[p] == ',') {
        size_t q = skip_esc_ws_bounded(s, n, p + 1u);
        if (q >= n) return 0;
        const char ch = s[q];
        return ch == '\\' || ch == '"' || ch == '\'' || ch == '{' || ch == '[' ||
               ch == '-' || (ch >= '0' && ch <= '9') || ch == 't' || ch == 'f' || ch == 'n';
    }
    return 0;
}

static int is_after_delim_json_key(const char* s, size_t n, size_t pos);

static size_t skip_esc_closing_brackets_and_ws(const char* s, size_t n, size_t pos) {
    size_t steps = 0u;
    size_t p = skip_esc_ws_bounded(s, n, pos);
    while (p < n && steps < 64u && (s[p] == '}' || s[p] == ']')) {
        ++p;
        ++steps;
        p = skip_esc_ws_bounded(s, n, p);
    }
    return p;
}

static int is_esc_json_close_after(const char* s, size_t n, size_t pos, char line_quote) {
    size_t p = skip_esc_ws_bounded(s, n, pos);
    if (p >= n) return 0;
    if (s[p] == ',') {
        return is_after_delim_json_key(s, n, p + 1u);
    }
    if (s[p] == '}' || s[p] == ']') {
        p = skip_esc_closing_brackets_and_ws(s, n, p);
        if (p < n && s[p] == '\\') {
            EscQuoteSpec ks;
            if (parse_esc_quote_open_at_bounded(s, n, p, '\0', 1, 16u, NULL, &ks)) {
                size_t ap = skip_esc_closing_brackets_and_ws(s, n, ks.after_open);
                if (ap >= n || s[ap] == '\r' || s[ap] == '\n' ||
                    is_closing_line_quote_at(s, n, ap, line_quote) ||
                    (s[ap] == ',' && is_after_delim_json_key(s, n, ap + 1u))) {
                    return 1;
                }
            }
        }
        if (p >= n || s[p] == '\r' || s[p] == '\n' ||
            is_closing_line_quote_at(s, n, p, line_quote)) {
            return 1;
        }
        if (s[p] == ',') {
            return is_after_delim_json_key(s, n, p + 1u);
        }
    }
    return 0;
}

static int skip_esc_quote_nonclose_backslash_run(const char* s, size_t n, size_t pos,
                                               size_t bs_run, char esc_q, size_t q_mult,
                                               size_t tail_bs, size_t tail_count,
                                               size_t unit_count, char line_quote,
                                               int in_container, size_t* out_next) {
    size_t cbs = 0u;
    while (pos + cbs < n && s[pos + cbs] == '\\') ++cbs;
    const int has_next = (pos + cbs < n);
    if ((cbs % 2u) == (bs_run % 2u) && cbs < bs_run && has_next && s[pos + cbs] == esc_q) {
        *out_next = pos;
        return 1;
    }
    if (cbs > bs_run && (cbs % 2u) == (bs_run % 2u) && has_next && s[pos + cbs] == esc_q) {
        size_t eq = 0u;
        while (pos + cbs + eq < n && s[pos + cbs + eq] == esc_q) ++eq;
        if (eq >= q_mult) {
            size_t cur = pos + cbs + q_mult;
            size_t matched_tail = 0u;
            if (eq == q_mult && tail_count > 0u) {
                for (size_t t = 0u; t < tail_count; ++t) {
                    if (cur >= n || s[cur] != '\\') break;
                    size_t tb = 0u;
                    while (cur + tb < n && s[cur + tb] == '\\') ++tb;
                    if (tb != tail_bs || cur + tb >= n || s[cur + tb] != esc_q) break;
                    size_t tq = 0u;
                    while (cur + tb + tq < n && s[cur + tb + tq] == esc_q) ++tq;
                    if (tq < q_mult) break;
                    cur += tb + q_mult;
                    if (tq == q_mult) ++matched_tail;
                    if (tq > q_mult) break;
                }
            }
            const size_t close_mod = ((bs_run % 2u) == 1u) ? (2u * (bs_run + 1u)) : (4u * bs_run);
            if (eq == q_mult && matched_tail == tail_count &&
                ((cbs - bs_run) % close_mod) == 0u) {
                size_t close_units = 1u;
                size_t after_units = cur;
                while (close_units < unit_count) {
                    int nx_extra = 0;
                    size_t nx = match_esc_quote_unit_at(
                        s, n, after_units, bs_run, 1, esc_q, q_mult,
                        tail_bs, tail_count, &nx_extra);
                    if (nx == 0u || nx_extra) break;
                    after_units = nx;
                    ++close_units;
                }
                if (close_units == unit_count &&
                    (is_esc_strict_outer_close_boundary(s, n, after_units, line_quote) ||
                     is_esc_json_close_after(s, n, after_units, line_quote) ||
                     (in_container && is_esc_container_close_after(s, n, after_units)))) {
                    *out_next = after_units;
                    return 1;
                }
                if (unit_count > 1u && (unit_count % 2u) == 1u && close_units == 1u &&
                    (is_esc_strict_outer_close_boundary(s, n, cur, line_quote) ||
                     (in_container && is_esc_container_close_after(s, n, cur)))) {
                    *out_next = cur;
                    return 1;
                }
            }
            *out_next = cur;
            return 0;
        }
    }
    if ((cbs % 2u) == 0u) {
        *out_next = pos + cbs;
        return 0;
    }
    if (has_next && s[pos + cbs] != '\r' && s[pos + cbs] != '\n') {
        *out_next = pos + cbs + 1u;
    } else {
        *out_next = pos + cbs;
    }
    return 0;
}

static int is_esc_plain_close_after(const char* s, size_t n, size_t pos, char line_quote) {
    if (is_esc_strict_outer_close_boundary(s, n, pos, line_quote)) return 1;
    if (line_quote != '\0' && pos < n && s[pos] == '\\') {
        size_t bs = 0u;
        while (pos + bs < n && s[pos + bs] == '\\') ++bs;
        if ((bs % 2u) == 1u && pos + bs < n && s[pos + bs] == line_quote) {
            size_t q = 0u;
            while (pos + bs + q < n && s[pos + bs + q] == line_quote) ++q;
            if (is_esc_strict_outer_close_boundary(s, n, pos + bs + q, line_quote)) {
                return 1;
            }
        }
    }
    return 0;
}

static size_t skip_plain_quote_backslash_run(const char* s, size_t n, size_t pos,
                                             char active_q, size_t run, char line_quote) {
    size_t cbs = 0u;
    while (pos + cbs < n && s[pos + cbs] == '\\') ++cbs;
    if ((cbs % 2u) == 0u) {
        if (cbs >= 2u && line_quote != '\0' && active_q != line_quote &&
            pos + cbs < n && s[pos + cbs] == active_q) {
            size_t eq = 0u;
            while (pos + cbs + eq < n && s[pos + cbs + eq] == active_q) ++eq;
            const size_t step = (run > 1u && eq >= run) ? run : 1u;
            if ((line_quote == '\'' && (cbs % 4u) != 0u) ||
                !is_esc_plain_close_after(s, n, pos + cbs + step, line_quote)) {
                return pos + cbs + step;
            }
        }
        return pos + cbs;
    }
    if (pos + cbs < n) {
        if (run > 1u && s[pos + cbs] == active_q) {
            size_t eq = 0u;
            while (pos + cbs + eq < n && s[pos + cbs + eq] == active_q) ++eq;
            if (eq >= run) return pos + cbs + run;
        }
        if (line_quote != '\0' && line_quote != active_q && s[pos + cbs] == line_quote) {
            size_t lq = 0u;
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

static size_t consume_json_key_ident_chars(const char* s, size_t n, size_t pos, size_t* out_klen) {
    size_t klen = out_klen ? *out_klen : 0u;
    while (pos < n && klen < 64u) {
        if (isalnum((unsigned char)s[pos]) || s[pos] == '_' || s[pos] == '-' || s[pos] == '.') {
            ++pos;
            ++klen;
            continue;
        }
        if (s[pos] == '\\') {
            size_t cbs = 0u;
            while (pos + cbs < n && cbs <= 1024u && s[pos + cbs] == '\\') ++cbs;
            if (cbs >= 1u && cbs <= 1024u && pos + cbs + 5u <= n &&
                (s[pos + cbs] == 'u' || s[pos + cbs] == 'U')) {
                unsigned cp = 0u;
                int hex_ok = 1;
                for (size_t h = 0u; h < 4u; ++h) {
                    char hc = s[pos + cbs + 1u + h];
                    unsigned nib = 0u;
                    if (hc >= '0' && hc <= '9') nib = (unsigned)(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') nib = 10u + (unsigned)(hc - 'a');
                    else if (hc >= 'A' && hc <= 'F') nib = 10u + (unsigned)(hc - 'A');
                    else { hex_ok = 0; break; }
                    cp = (cp << 4) | nib;
                }
                if (hex_ok && cp <= 0x7Fu &&
                    (isalnum((int)cp) || cp == '_' || cp == '-' || cp == '.')) {
                    pos += cbs + 5u;
                    ++klen;
                    continue;
                }
            }
        }
        break;
    }
    if (out_klen) *out_klen = klen;
    return pos;
}

static int is_after_delim_json_key_impl(const char* s, size_t n, size_t pos, int allow_tail) {
    pos = skip_esc_ws_bounded(s, n, pos);
    if (pos >= n) return 0;
    if (s[pos] == '"' || s[pos] == '\'') {
        const char q = s[pos];
        size_t q_mult = 0u;
        while (pos + q_mult < n && q_mult < 16u && s[pos + q_mult] == q) ++q_mult;
        if (q_mult == 0u || pos + q_mult >= n || s[pos + q_mult] == q) return 0;
        size_t k = pos + q_mult;
        size_t klen = 0u;
        k = consume_json_key_ident_chars(s, n, k, &klen);
        if (klen == 0u || k + q_mult > n) return 0;
        for (size_t u = 0u; u < q_mult; ++u) {
            if (s[k + u] != q) return 0;
        }
        k += q_mult;
        if (k < n && s[k] == q) return 0;
        k = skip_esc_ws_bounded(s, n, k);
        return k < n && s[k] == ':';
    }
    if (s[pos] == '\\') {
        EscQuoteSpec ks;
        if (!parse_esc_quote_open_at_impl(s, n, pos, '\0', 1, 16u, NULL, allow_tail, &ks)) return 0;
        size_t k = ks.after_open;
        size_t klen = 0u;
        k = consume_json_key_ident_chars(s, n, k, &klen);
        if (klen == 0u) return 0;
        for (size_t u = 0u; u < ks.unit_count; ++u) {
            int extra = 0;
            size_t nx = match_esc_quote_unit_at(
                s, n, k, ks.bs_run, 1, ks.esc_q, ks.q_mult, ks.tail_bs, ks.tail_count, &extra);
            if (nx == 0u || extra) return 0;
            k = nx;
        }
        k = skip_esc_ws_bounded(s, n, k);
        return k < n && s[k] == ':';
    }
    return 0;
}

static int is_after_delim_json_key(const char* s, size_t n, size_t pos) {
    return is_after_delim_json_key_impl(s, n, pos, 1);
}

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

static int match_json_sensitive_key_name(const char* s, size_t n, size_t kpos,
                                         size_t* out_end, const char** out_tag, int* out_is_ssn) {
    char decoded[14];
    size_t dec_len = 0u;
    size_t p = kpos;
    while (dec_len < 13u && p < n) {
        if (s[p] == '\\') {
            size_t cbs = 0u;
            while (p + cbs < n && cbs <= 1024u && s[p + cbs] == '\\') ++cbs;
            if (cbs == 0u || cbs > 1024u) break;
            if (p + cbs + 4u < n && (s[p + cbs] == 'u' || s[p + cbs] == 'U')) {
                uint32_t cp = 0u;
                int hex_ok = 1;
                for (size_t h = 0u; h < 4u; ++h) {
                    char hc = s[p + cbs + 1u + h];
                    uint32_t nib = 0u;
                    if (hc >= '0' && hc <= '9') nib = (uint32_t)(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') nib = 10u + (uint32_t)(hc - 'a');
                    else if (hc >= 'A' && hc <= 'F') nib = 10u + (uint32_t)(hc - 'A');
                    else { hex_ok = 0; break; }
                    cp = (cp << 4) | nib;
                }
                if (hex_ok && cp <= 0x7Fu && (isalpha((unsigned char)cp) || cp == '_')) {
                    decoded[dec_len++] = (char)tolower((unsigned char)cp);
                    p += cbs + 5u;
                    continue;
                }
            }
            break;
        }
        if (isalpha((unsigned char)s[p]) || s[p] == '_') {
            decoded[dec_len++] = (char)tolower((unsigned char)s[p]);
            ++p;
            continue;
        }
        break;
    }
    const char* tag = NULL;
    int is_ssn = 0;
    if (dec_len == 12u && memcmp(decoded, "patient_name", 12u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 11u && memcmp(decoded, "patientname", 11u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 3u && memcmp(decoded, "phi", 3u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 3u && memcmp(decoded, "ssn", 3u) == 0) {
        tag = "[REDACTED_SSN]";
        is_ssn = 1;
    } else if (dec_len == 3u && memcmp(decoded, "rrn", 3u) == 0) {
        tag = "[REDACTED_RRN]";
    } else {
        return 0;
    }
    if (out_end) *out_end = p;
    if (out_tag) *out_tag = tag;
    if (out_is_ssn) *out_is_ssn = is_ssn;
    return 1;
}

static int match_structured_json_sensitive_key_impl(const char* s, size_t n, size_t pos,
                                                    char line_quote, int allow_tail,
                                                    StructuredJsonKey* out,
                                                    size_t* esc_key_skip_end,
                                                    size_t* plain_key_skip_end) {
    if (pos >= n) return 0;
    size_t bs_run = 0u;
    char quote = '\0';
    size_t q_mult = 0u;
    size_t tail_bs = 0u;
    size_t tail_count = 0u;
    size_t unit_count = 1u;
    size_t kpos = 0u;
    if (s[pos] == '\\') {
        if (esc_key_skip_end && pos < *esc_key_skip_end) return 0;
        if (pos > 0u && s[pos - 1u] == '\\') return 0;
        EscQuoteSpec spec;
        if (!parse_esc_quote_open_at_impl(
                s, n, pos, line_quote, 1, 16u, esc_key_skip_end, allow_tail, &spec)) {
            return 0;
        }
        if (spec.bs_run > 1024u || spec.q_mult > 16u) return 0;
        bs_run = spec.bs_run;
        quote = spec.esc_q;
        q_mult = spec.q_mult;
        tail_bs = spec.tail_bs;
        tail_count = spec.tail_count;
        unit_count = spec.unit_count;
        kpos = spec.after_open;
    } else if (s[pos] == '"' || s[pos] == '\'') {
        if (plain_key_skip_end && pos < *plain_key_skip_end) return 0;
        if (pos > 0u &&
            (s[pos - 1u] == '\\' || isalnum((unsigned char)s[pos - 1u]) || s[pos - 1u] == '_')) {
            return 0;
        }
        quote = s[pos];
        while (pos + q_mult < n && q_mult < 17u && s[pos + q_mult] == quote) ++q_mult;
        if (q_mult > 16u) {
            if (plain_key_skip_end) {
                size_t qend = pos + q_mult;
                while (qend < n && s[qend] == quote) ++qend;
                if (qend > 16u && qend - 16u > *plain_key_skip_end) {
                    *plain_key_skip_end = qend - 16u;
                }
            }
            return 0;
        }
        if (q_mult == 0u || pos + q_mult >= n || s[pos + q_mult] == quote) return 0;
        kpos = pos + q_mult;
    } else {
        return 0;
    }
    const char* tag = NULL;
    size_t key_end = 0u;
    int is_ssn = 0;
    if (!match_json_sensitive_key_name(s, n, kpos, &key_end, &tag, &is_ssn)) {
        return 0;
    }
    kpos = key_end;
    if (bs_run == 0u) {
        if (kpos + q_mult > n) return 0;
        for (size_t u = 0u; u < q_mult; ++u) {
            if (s[kpos + u] != quote) return 0;
        }
        kpos += q_mult;
        if (kpos < n && s[kpos] == quote) return 0;
    } else {
        for (size_t u = 0u; u < unit_count; ++u) {
            int extra = 0;
            size_t nx = match_esc_quote_unit_at(
                s, n, kpos, bs_run, 1, quote, q_mult, tail_bs, tail_count, &extra);
            if (nx == 0u || extra) return 0;
            kpos = nx;
        }
    }
    while (kpos < n) {
        if (s[kpos] == ' ' || s[kpos] == '\t' || s[kpos] == '\r' || s[kpos] == '\n') {
            ++kpos;
            continue;
        }
        if (bs_run > 0u && s[kpos] == '\\') {
            size_t wstep = match_escaped_ws_unit(s, n, kpos);
            if (wstep > 0u) {
                kpos += wstep;
                continue;
            }
        }
        break;
    }
    if (kpos >= n || s[kpos] != ':') return 0;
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
    return 1;
}

static int match_structured_json_sensitive_key(const char* s, size_t n, size_t pos,
                                               char line_quote, StructuredJsonKey* out,
                                               size_t* esc_key_skip_end,
                                               size_t* plain_key_skip_end) {
    return match_structured_json_sensitive_key_impl(
        s, n, pos, line_quote, 1, out, esc_key_skip_end, plain_key_skip_end);
}

static int has_structured_json_sensitive_key_at_impl(const char* s, size_t n, size_t pos, int allow_tail) {
    return match_structured_json_sensitive_key_impl(s, n, pos, '\0', allow_tail, NULL, NULL, NULL);
}

static int is_token_quote_close_at(const char* s, size_t n, size_t pos, char line_quote,
                                   size_t* esc_checked_end) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return 1;
    if (line_quote != '\0' && is_closing_line_quote_at(s, n, pos, line_quote)) return 1;
    if (s[pos] == ' ' || s[pos] == '\t') return 0;
    if (s[pos] == ',' || s[pos] == ';' || s[pos] == '|') {
        if ((s[pos] == ',' || s[pos] == ';') && is_after_delim_json_key(s, n, pos + 1u)) return 1;
        size_t np = pos + 1u;
        while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
        return np >= n || s[np] == '\r' || s[np] == '\n' ||
               s[np] == '}' || s[np] == ']' || s[np] == ')' ||
               is_restart_sensitive_field_at(s, n, np) ||
               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end);
    }
    return is_esc_strict_outer_close_boundary(s, n, pos, line_quote);
}

static size_t consume_token_value(const char* s, size_t n, size_t i, char line_quote,
                                    int allow_spaced_ssn, size_t* esc_checked_end) {
    const size_t start = i;
    int saw_esc_ws = 0;
    int saw_esc_non_tab = 0;
    while (i < n) {
        if (s[i] == ' ' || s[i] == '\t') {
            ++i;
            continue;
        }
        if (s[i] == '\\') {
            if (is_escaped_ws_sensitive_at(s, n, i, esc_checked_end)) return start;
            size_t wstep = match_escaped_ws_unit(s, n, i);
            if (wstep > 0u) {
                if (match_escaped_htab_unit(s, n, i) == 0u) saw_esc_non_tab = 1;
                saw_esc_ws = 1;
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
        size_t ssn_len = match_spaced_ssn_at(s, n, i);
        if (ssn_len > 0u) return i + ssn_len;
    }
    EscQuoteSpec esc;
    if (parse_esc_quote_open_at(s, n, i, line_quote, 1, &esc)) {
        const size_t bs_run = esc.bs_run;
        const char esc_q = esc.esc_q;
        const size_t q_mult = esc.q_mult;
        const size_t tail_bs = esc.tail_bs;
        const size_t tail_count = esc.tail_count;
        const size_t unit_count = esc.unit_count;
        const size_t last_unit_start = esc.last_unit_start;
        const size_t after_open = esc.after_open;
        if (is_token_quote_close_at(s, n, after_open, line_quote, esc_checked_end)) {
            return ((unit_count % 2u) == 1u) ? last_unit_start : after_open;
        }
        if (s[after_open] == ' ' || s[after_open] == '\t') {
            size_t next = after_open;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            if (is_token_quote_close_at(s, n, next, line_quote, esc_checked_end) ||
                is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                is_restart_sensitive_field_at(s, n, next) ||
                is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                return ((unit_count % 2u) == 1u) ? last_unit_start : after_open;
            }
        }
        const int balanced_sp =
            ((unit_count % 2u) == 0u && tail_count == 0u &&
             (s[after_open] == ' ' || s[after_open] == '\t'));
        size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                size_t np = j + 1u;
                while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
                if (np < n && (is_restart_sensitive_field_at(s, n, np) ||
                               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end))) {
                    return j;
                }
            }
            if (s[j] == '\\') {
                int extra_q = 0;
                size_t first_end = match_esc_quote_unit_at(
                    s, n, j, bs_run, 0, esc_q, q_mult, tail_bs, tail_count, &extra_q);
                if (first_end > 0u) {
                    size_t c_end = first_end;
                    size_t last_close_start = j;
                    size_t close_units = 1u;
                    if (!extra_q) {
                        for (;;) {
                            int nx_extra = 0;
                            size_t next_end = match_esc_quote_unit_at(
                                s, n, c_end, bs_run, 0, esc_q, q_mult,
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
                        if (c_end >= n || isspace((unsigned char)s[c_end]) ||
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
                size_t next_j = j;
                if (skip_esc_quote_nonclose_backslash_run(
                        s, n, j, bs_run, esc_q, q_mult, tail_bs, tail_count,
                        unit_count, line_quote, 0, &next_j)) {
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
                size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const size_t after = j + qrun;
                if ((qrun % 2u) == 1u &&
                    (after >= n || isspace((unsigned char)s[after]) ||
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
        size_t run = 1u;
        while (i + run < n && s[i + run] == q) ++run;
        const size_t after_open = i + run;
        if (is_token_quote_close_at(s, n, after_open, line_quote, esc_checked_end)) {
            return after_open;
        }
        if ((run % 2u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t')) {
            size_t next = after_open;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            if (is_token_quote_close_at(s, n, next, line_quote, esc_checked_end) ||
                is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                is_restart_sensitive_field_at(s, n, next) ||
                is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                return after_open;
            }
        }
        const int balanced_sp =
            ((run % 2u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t'));
        size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                size_t np = j + 1u;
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
                size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const size_t after = j + qrun;
                if ((qrun % 2u) == 1u &&
                    (after >= n || isspace((unsigned char)s[after]) ||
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
                size_t qrun = 1u;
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
                    if (j + qrun >= n || isspace((unsigned char)s[j + qrun]) ||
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
        size_t run = 1u;
        while (i + run < n && s[i + run] == line_quote) ++run;
        const size_t after_open = i + run;
        if ((run % 2u) == 1u) {
            if (is_token_quote_close_at(s, n, after_open, '\0', esc_checked_end)) {
                return i + run - 1u;
            }
            if (s[after_open] == ' ' || s[after_open] == '\t') {
                size_t next = after_open;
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
                size_t next = after_open;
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
        const int balanced_sp =
            ((run % 4u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t'));
        size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                size_t np = j + 1u;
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
                size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const size_t after = j + qrun;
                if ((run % 2u) == 0u && (qrun % (2u * run)) == 0u) {
                    j += qrun;
                    continue;
                }
                if ((run % 2u) == 1u && (qrun % 2u) == 0u &&
                    !is_esc_strict_outer_close_boundary(s, n, after, '\0')) {
                    j += qrun;
                    continue;
                }
                if (after >= n || isspace((unsigned char)s[after]) ||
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
    while (i < n && !isspace((unsigned char)s[i]) && !is_phi_stop_delim(s[i])) {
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
                size_t qrun = 1u;
                while (i + qrun < n && s[i + qrun] == line_quote) ++qrun;
                const size_t after = i + qrun;
                if (after >= n || isspace((unsigned char)s[after]) || is_phi_stop_delim(s[after])) {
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

static int try_consume_phi_embedded_id(const char* msg, size_t n, size_t next,
                                       ObsStrBuf* dst, int64_t* count, size_t* out_i) {
    if (is_ssn_at(msg, n, next) &&
        (next + 11u == n || !isalnum((unsigned char)msg[next + 11u]))) {
        if (!obs_buf_append_cstr(dst, " [REDACTED_SSN]")) return -1;
        (*count)++;
        *out_i = next + 11u;
        return 1;
    }
    if (is_rrn_dash_at(msg, n, next) &&
        (next + 14u == n || !isalnum((unsigned char)msg[next + 14u]))) {
        if (!obs_buf_append_cstr(dst, " [REDACTED_RRN]")) return -1;
        (*count)++;
        *out_i = next + 14u;
        return 1;
    }
    if (is_kr_rrn13_at(msg, n, next)) {
        if (!obs_buf_append_cstr(dst, " [REDACTED_RRN]")) return -1;
        (*count)++;
        *out_i = next + 13u;
        return 1;
    }
    return 0;
}

/* Scans and optionally emits per-token typed redactions matching kcenon::logger identically. */
static int scan_and_redact_text(const char* msg, char** out_alloc, int64_t* out_count) {
    if (out_count) *out_count = 0;
    if (out_alloc) *out_alloc = NULL;
    if (!msg) return 0;
    size_t n = strlen(msg);
    ObsStrBuf sb = {NULL, 0u, 0u};
    ObsStrBuf* dst = out_alloc ? &sb : NULL;
    if (dst) {
        size_t init_cap = n + 32u;
        sb.data = (char*)malloc(init_cap);
        if (!sb.data) return -1;
        sb.cap = init_cap;
        sb.data[0] = '\0';
    }
    int64_t count = 0;
    size_t i = 0;
    size_t esc_checked_end = 0u;
    size_t esc_key_skip_end = 0u;
    size_t plain_key_skip_end = 0u;
    char line_quote = '\0';
    while (i < n) {
        {
            StructuredJsonKey jk;
            if (match_structured_json_sensitive_key(
                    msg, n, i, line_quote, &jk, &esc_key_skip_end, &plain_key_skip_end)) {
                if (!obs_buf_append(dst, msg + i, jk.after_colon - i)) {
                    free(sb.data);
                    return -1;
                }
                size_t v = jk.after_colon;
                while (v < n) {
                    if (msg[v] == ' ' || msg[v] == '\t' || msg[v] == '\r' || msg[v] == '\n') {
                        if (!obs_buf_append(dst, msg + v, 1u)) { free(sb.data); return -1; }
                        ++v;
                        continue;
                    }
                    if (jk.bs_run > 0u && msg[v] == '\\') {
                        size_t wstep = match_escaped_ws_unit(msg, n, v);
                        if (wstep > 0u) {
                            if (!obs_buf_append(dst, msg + v, wstep)) { free(sb.data); return -1; }
                            v += wstep;
                            continue;
                        }
                    }
                    break;
                }
                count++;
                int consumed_structured = 0;
                size_t v_bs_run = jk.bs_run;
                char v_q = jk.quote;
                size_t v_q_mult = jk.q_mult;
                size_t v_tail_bs = jk.tail_bs;
                size_t v_tail_count = jk.tail_count;
                size_t v_unit_count = jk.unit_count;
                int v_use_esc = (jk.bs_run > 0u && v < n && msg[v] == '\\');
                if (!v_use_esc && jk.bs_run == 0u && v < n && msg[v] == '\\') {
                    EscQuoteSpec vq_spec;
                    if (parse_esc_quote_open_at(msg, n, v, line_quote, 1, &vq_spec)) {
                        v_bs_run = vq_spec.bs_run;
                        v_q = vq_spec.esc_q;
                        v_q_mult = vq_spec.q_mult;
                        v_tail_bs = vq_spec.tail_bs;
                        v_tail_count = vq_spec.tail_count;
                        v_unit_count = vq_spec.unit_count;
                        if ((v_unit_count % 2u) == 0u) {
                            size_t ap = skip_esc_ws_bounded(msg, n, vq_spec.after_open);
                            if (ap >= n || msg[ap] == '}' || msg[ap] == ']' ||
                                msg[ap] == '\r' || msg[ap] == '\n' ||
                                is_closing_line_quote_at(msg, n, ap, line_quote) ||
                                (msg[ap] == ',' && is_after_delim_json_key(msg, n, ap + 1u))) {
                                v_unit_count /= 2u;
                            }
                        }
                        v_use_esc = 1;
                    }
                }
                if (v_use_esc) {
                    size_t open_end = v;
                    size_t matched_open = 0u;
                    for (size_t u = 0u; u < v_unit_count; ++u) {
                        int extra = 0;
                        size_t nx = match_esc_quote_unit_at(
                            msg, n, open_end, v_bs_run, 1, v_q, v_q_mult,
                            v_tail_bs, v_tail_count, &extra);
                        if (nx == 0u || extra) break;
                        open_end = nx;
                        ++matched_open;
                    }
                    if (matched_open == v_unit_count) {
                        if (!obs_buf_append(dst, msg + v, open_end - v) ||
                            !obs_buf_append_cstr(dst, jk.tag)) {
                            free(sb.data);
                            return -1;
                        }
                        size_t cur = open_end;
                        while (cur < n && msg[cur] != '\r' && msg[cur] != '\n') {
                            if (msg[cur] == '\\') {
                                int extra_q = 0;
                                size_t first_end = match_esc_quote_unit_at(
                                    msg, n, cur, v_bs_run, 0, v_q, v_q_mult,
                                    v_tail_bs, v_tail_count, &extra_q);
                                if (first_end > 0u) {
                                    size_t c_end = first_end;
                                    size_t close_units = 1u;
                                    size_t emit_start = cur;
                                    if (!extra_q) {
                                        while (close_units < v_unit_count || (v_unit_count > 1u && (close_units % (2u * v_unit_count)) != 0u)) {
                                            int nx_extra = 0;
                                            size_t nx = match_esc_quote_unit_at(
                                                msg, n, c_end, v_bs_run, 0, v_q, v_q_mult,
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
                                                int nx_extra = 0;
                                                size_t nx = match_esc_quote_unit_at(
                                                    msg, n, c_end, v_bs_run, 0, v_q, v_q_mult,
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
                                        if (!obs_buf_append(dst, msg + emit_start,
                                                            (v_unit_count == 1u) ? (first_end - cur)
                                                                                 : (open_end - v))) {
                                            free(sb.data);
                                            return -1;
                                        }
                                        cur = (v_unit_count == 1u) ? first_end : c_end;
                                        break;
                                    }
                                    cur = c_end;
                                    continue;
                                }
                                size_t next_cur = cur;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        msg, n, cur, v_bs_run, v_q, v_q_mult,
                                        v_tail_bs, v_tail_count, v_unit_count, line_quote, 0, &next_cur)) {
                                    const size_t unit_span = open_end - v;
                                    if (next_cur >= cur + unit_span) {
                                        if (!obs_buf_append(dst, msg + next_cur - unit_span,
                                                            unit_span)) {
                                            free(sb.data);
                                            return -1;
                                        }
                                    }
                                    cur = next_cur;
                                    break;
                                }
                                cur = next_cur;
                                continue;
                            }
                            if (line_quote != '\0' && msg[cur] == line_quote) {
                                size_t lq_run = 1u;
                                while (cur + lq_run < n && msg[cur + lq_run] == line_quote) ++lq_run;
                                const size_t after = cur + lq_run;
                                const int is_close = ((lq_run % 2u) == 1u)
                                    ? (after >= n || isspace((unsigned char)msg[after]) ||
                                       is_phi_stop_delim(msg[after]))
                                    : (after >= n || msg[after] == '\r' || msg[after] == '\n' ||
                                       is_phi_stop_delim(msg[after]));
                                if (is_close) break;
                                cur = after;
                                continue;
                            }
                            ++cur;
                        }
                        i = cur;
                        consumed_structured = 1;
                    }
                }
                if (!consumed_structured && v < n && (msg[v] == '"' || msg[v] == '\'')) {
                    const char vq = msg[v];
                    size_t vrun = 0u;
                    while (v + vrun < n && msg[v + vrun] == vq) ++vrun;
                    size_t vq_mult = 1u;
                    if (vq == jk.quote && jk.bs_run == 0u) {
                        vq_mult = jk.q_mult;
                    } else if (line_quote != '\0' && vq == line_quote) {
                        if (vrun >= 4u) {
                            vq_mult = 2u;
                        } else if (vrun == 2u) {
                            size_t sp = skip_esc_ws_bounded(msg, n, v + 2u);
                            if (sp < n && msg[sp] != ',' && msg[sp] != '}' &&
                                msg[sp] != ']' && msg[sp] != '\r' && msg[sp] != '\n' &&
                                !is_closing_line_quote_at(msg, n, sp, line_quote)) {
                                vq_mult = 2u;
                            }
                        }
                    }
                    if (vrun >= vq_mult) {
                        if (!obs_buf_append(dst, msg + v, vq_mult) ||
                            !obs_buf_append_cstr(dst, jk.tag)) {
                            free(sb.data);
                            return -1;
                        }
                        const char inner_lq = (vq_mult == 1u && line_quote != vq) ? line_quote : '\0';
                        size_t cur = v + vq_mult;
                        while (cur < n && msg[cur] != '\r' && msg[cur] != '\n') {
                            if (msg[cur] == '\\') {
                                cur = skip_plain_quote_backslash_run(msg, n, cur, vq, vq_mult, inner_lq);
                                continue;
                            }
                            if (msg[cur] == vq) {
                                size_t qrun = 0u;
                                while (cur + qrun < n && msg[cur + qrun] == vq) ++qrun;
                                if (vq_mult == 1u) {
                                    if (!obs_buf_append(dst, msg + cur, 1u)) {
                                        free(sb.data);
                                        return -1;
                                    }
                                    cur += 1u;
                                    break;
                                }
                                if ((qrun % (2u * vq_mult)) == 0u) {
                                    cur += qrun;
                                    continue;
                                }
                                if (qrun >= vq_mult) {
                                    if (!obs_buf_append(dst, msg + cur, vq_mult)) {
                                        free(sb.data);
                                        return -1;
                                    }
                                    cur += ((qrun % 2u) == 0u) ? qrun : (qrun - 1u);
                                    break;
                                }
                                cur += qrun;
                                continue;
                            }
                            ++cur;
                        }
                        i = cur;
                        consumed_structured = 1;
                    }
                }
                if (!consumed_structured && v < n && (msg[v] == '{' || msg[v] == '[')) {
                    if (!obs_buf_append_cstr(dst, jk.tag)) { free(sb.data); return -1; }
                    size_t depth = 1u;
                    size_t cur = v + 1u;
                    size_t lq_scan_end = 0u;
                    int lq_scan_boundary = 0;
                    int in_str = 0;
                    char str_q = '\0';
                    while (cur < n && depth > 0u) {
                        if (in_str) {
                            if (jk.bs_run > 0u && msg[cur] == '\\') {
                                size_t c_end = cur;
                                size_t close_units = 0u;
                                int extra_q = 0;
                                while (close_units < 2u * jk.unit_count) {
                                    size_t nx = match_esc_quote_unit_at(
                                        msg, n, c_end, jk.bs_run, 1, str_q, jk.q_mult,
                                        jk.tail_bs, jk.tail_count, &extra_q);
                                    if (nx == 0u || extra_q) break;
                                    c_end = nx;
                                    ++close_units;
                                }
                                if (close_units >= jk.unit_count) {
                                    if ((close_units % (2u * jk.unit_count)) != 0u) {
                                        size_t odd_end = cur;
                                        for (size_t u = 0u; u < jk.unit_count; ++u) {
                                            int ex = 0;
                                            odd_end = match_esc_quote_unit_at(
                                                msg, n, odd_end, jk.bs_run, 1, str_q, jk.q_mult,
                                                jk.tail_bs, jk.tail_count, &ex);
                                        }
                                        cur = odd_end;
                                        in_str = 0;
                                        continue;
                                    }
                                    cur = c_end;
                                    continue;
                                }
                                size_t next_cur = cur;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        msg, n, cur, jk.bs_run, str_q, jk.q_mult,
                                        jk.tail_bs, jk.tail_count, jk.unit_count, line_quote, 1, &next_cur)) {
                                    if (next_cur == cur) {
                                        depth = 0u;
                                        break;
                                    }
                                    cur = next_cur;
                                    in_str = 0;
                                    continue;
                                }
                                cur = next_cur;
                                continue;
                            }
                            if (jk.bs_run == 0u) {
                                if (msg[cur] == '\\') {
                                    cur = skip_plain_quote_backslash_run(msg, n, cur, str_q, jk.q_mult, '\0');
                                    continue;
                                }
                                if (msg[cur] == str_q) {
                                    if (jk.q_mult == 1u) {
                                        cur += 1u;
                                        in_str = 0;
                                        continue;
                                    }
                                    size_t qrun = 0u;
                                    while (cur + qrun < n && msg[cur + qrun] == str_q) ++qrun;
                                    if ((qrun % (2u * jk.q_mult)) != 0u && qrun >= jk.q_mult) {
                                        cur += ((qrun % 2u) == 0u) ? qrun : (qrun - 1u);
                                        in_str = 0;
                                        continue;
                                    }
                                    cur += qrun;
                                    continue;
                                }
                            }
                            if (msg[cur] == '\r' || msg[cur] == '\n') break;
                            ++cur;
                            continue;
                        }
                        if (line_quote != '\0' && msg[cur] == line_quote) {
                            if (cur >= lq_scan_end) {
                                lq_scan_end = cur;
                                while (lq_scan_end < n && msg[lq_scan_end] == line_quote) ++lq_scan_end;
                                lq_scan_boundary =
                                    is_esc_strict_outer_close_boundary(msg, n, lq_scan_end, '\0');
                            }
                            const size_t lq_run = lq_scan_end - cur;
                            if ((lq_run % 2u) == 1u && lq_scan_boundary) {
                                break;
                            }
                            if (jk.bs_run > 0u) {
                                cur = lq_scan_end;
                                continue;
                            }
                        }
                        if (jk.bs_run > 0u && msg[cur] == '\\') {
                            size_t open_end = cur;
                            size_t matched_open = 0u;
                            int extra_q = 0;
                            for (size_t u = 0u; u < jk.unit_count; ++u) {
                                size_t nx = match_esc_quote_unit_at(
                                    msg, n, open_end, jk.bs_run, 1, jk.quote, jk.q_mult,
                                    jk.tail_bs, jk.tail_count, &extra_q);
                                if (nx == 0u || extra_q) break;
                                open_end = nx;
                                ++matched_open;
                            }
                            if (matched_open == jk.unit_count) {
                                in_str = 1;
                                str_q = jk.quote;
                                cur = open_end;
                                continue;
                            }
                            while (cur < n && msg[cur] == '\\') ++cur;
                            continue;
                        } else if (jk.bs_run == 0u && (msg[cur] == '"' || msg[cur] == '\'')) {
                            const char cq = msg[cur];
                            size_t qrun = 0u;
                            while (cur + qrun < n && qrun < jk.q_mult && msg[cur + qrun] == cq) {
                                ++qrun;
                            }
                            if (qrun >= jk.q_mult) {
                                in_str = 1;
                                str_q = cq;
                                cur += jk.q_mult;
                                continue;
                            }
                            cur += qrun;
                            continue;
                        }
                        if (msg[cur] == '{' || msg[cur] == '[') {
                            ++depth;
                        } else if (msg[cur] == '}' || msg[cur] == ']') {
                            --depth;
                        }
                        ++cur;
                    }
                    i = cur;
                    consumed_structured = 1;
                }
                if (!consumed_structured) {
                    if (!obs_buf_append_cstr(dst, jk.tag)) { free(sb.data); return -1; }
                    if (v >= n || msg[v] == ',' || msg[v] == '}' || msg[v] == ']') {
                        i = v;
                    } else {
                        i = consume_token_value(msg, n, v, line_quote, jk.is_ssn, &esc_checked_end);
                    }
                }
                continue;
            }
        }
        if (ci_starts_with(msg + i, n - i, "phi:", 4) ||
            ci_starts_with(msg + i, n - i, "patientname=", 12) ||
            ci_starts_with(msg + i, n - i, "patient_name=", 13)) {
            size_t prefix_len = ci_starts_with(msg + i, n - i, "phi:", 4)
                ? 4u
                : (ci_starts_with(msg + i, n - i, "patientname=", 12) ? 12u : 13u);
            char outer_q = (line_quote != '\0')
                ? line_quote
                : ((i > 0u && (msg[i - 1u] == '"' || msg[i - 1u] == '\'')) ? msg[i - 1u] : '\0');
            if (!obs_buf_append_cstr(dst, "[REDACTED_PHI]")) { free(sb.data); return -1; }
            count++;
            i += prefix_len;
            size_t ws_pos = i;
            int saw_esc_ws = 0;
            int saw_esc_non_tab = 0;
            while (ws_pos < n) {
                if (msg[ws_pos] == ' ' || msg[ws_pos] == '\t') {
                    ++ws_pos;
                    continue;
                }
                if (msg[ws_pos] == '\\') {
                    if (is_escaped_ws_sensitive_at(msg, n, ws_pos, &esc_checked_end)) break;
                    size_t wstep = match_escaped_ws_unit(msg, n, ws_pos);
                    if (wstep > 0u) {
                        if (match_escaped_htab_unit(msg, n, ws_pos) == 0u) saw_esc_non_tab = 1;
                        saw_esc_ws = 1;
                        ws_pos += wstep;
                        continue;
                    }
                }
                break;
            }
            if (saw_esc_ws) {
                int stop_before_ws =
                    (ws_pos >= n || msg[ws_pos] == '\r' || msg[ws_pos] == '\n' ||
                     is_phi_stop_delim(msg[ws_pos]) ||
                     is_escaped_ws_sensitive_at(msg, n, ws_pos, &esc_checked_end) ||
                     is_restart_sensitive_field_at(msg, n, ws_pos) ||
                     (saw_esc_non_tab && is_phi_next_field(msg, n, ws_pos)));
                if (!stop_before_ws && outer_q != '\0' && msg[ws_pos] == outer_q) {
                    size_t nrun = 1u;
                    while (ws_pos + nrun < n && msg[ws_pos + nrun] == outer_q) ++nrun;
                    if ((nrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, ws_pos + nrun)) {
                        stop_before_ws = 1;
                    }
                }
                if (stop_before_ws) {
                    continue;
                }
                i = ws_pos;
            }
            size_t val_start = i;
            size_t first_non_ws = ws_pos;
            while (i < n) {
                char ch = msg[i];
                if (ch == ',' || ch == ';' || ch == '|' || ch == '\r' || ch == '\n' ||
                    is_escaped_ws_sensitive_at(msg, n, i, &esc_checked_end) ||
                    is_restart_sensitive_field_at(msg, n, i)) {
                    break;
                }
                if (ch == '\\') {
                    EscQuoteSpec spec;
                    if (parse_esc_quote_open_at(msg, n, i, outer_q, (i == first_non_ws), &spec)) {
                        const int is_outer_esc_open = (i == first_non_ws);
                        const int at_esc_empty_close =
                            (spec.after_open >= n || msg[spec.after_open] == '\r' ||
                             msg[spec.after_open] == '\n' ||
                             is_closing_line_quote_at(msg, n, spec.after_open, outer_q) ||
                             is_esc_strict_outer_close_boundary(msg, n, spec.after_open, outer_q) ||
                             ((msg[spec.after_open] == ',' || msg[spec.after_open] == ';') &&
                              is_after_delim_json_key(msg, n, spec.after_open + 1u)));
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
                        size_t span_start = i;
                        int closed_outer = 0;
                        while (i < n) {
                            char qch = msg[i];
                            if (qch == '\r' || qch == '\n' ||
                                is_escaped_ws_sensitive_at(msg, n, i, &esc_checked_end)) {
                                break;
                            }
                            if (qch == '\\') {
                                int extra_q = 0;
                                size_t first_end = match_esc_quote_unit_at(
                                    msg, n, i, spec.bs_run, 0, spec.esc_q, spec.q_mult,
                                    spec.tail_bs, spec.tail_count, &extra_q);
                                if (first_end > 0u) {
                                    size_t c_end = first_end;
                                    size_t last_close_start = i;
                                    size_t close_units = 1u;
                                    if (!extra_q) {
                                        for (;;) {
                                            int nx_extra = 0;
                                            size_t next_end = match_esc_quote_unit_at(
                                                msg, n, c_end, spec.bs_run, 0, spec.esc_q,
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
                                                if (is_esc_strict_outer_close_boundary(msg, n, c_end, outer_q)) {
                                                    i = last_close_start;
                                                    closed_outer = 1;
                                                    break;
                                                }
                                                i = c_end;
                                                continue;
                                            }
                                            int at_outer_close =
                                                is_esc_outer_close_boundary(msg, n, c_end, outer_q);
                                            if (!at_outer_close && outer_q != '\0' &&
                                                c_end < n && msg[c_end] == outer_q) {
                                                size_t qrun = 1u;
                                                while (c_end + qrun < n && msg[c_end + qrun] == outer_q) ++qrun;
                                                if (is_phi_boundary_after_quote(msg, n, c_end + qrun)) {
                                                    at_outer_close = 1;
                                                }
                                            }
                                            i = c_end;
                                            closed_outer = is_outer_esc_open && at_outer_close;
                                            break;
                                        }
                                        if ((close_units % 2u) == 1u) {
                                            if (is_esc_outer_close_boundary(msg, n, c_end, outer_q)) {
                                                i = last_close_start;
                                                closed_outer = 1;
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
                                            if (is_esc_outer_close_boundary(msg, n, c_end, outer_q)) {
                                                i = c_end;
                                                closed_outer = 1;
                                                break;
                                            }
                                            i = c_end;
                                            continue;
                                        }
                                        if (is_esc_strict_outer_close_boundary(msg, n, c_end, outer_q)) {
                                            i = c_end;
                                            closed_outer = is_outer_esc_open;
                                            break;
                                        }
                                        i = c_end;
                                        continue;
                                    }
                                    if (((spec.unit_count > 1u && (spec.unit_count % 2u) == 1u && close_units == 1u) ||
                                         (spec.unit_count > 2u && (spec.unit_count % 4u) == 2u && close_units == 2u)) &&
                                        is_esc_strict_outer_close_boundary(msg, n, c_end, outer_q)) {
                                        i = c_end;
                                        closed_outer = is_outer_esc_open;
                                        break;
                                    }
                                    i = c_end;
                                    continue;
                                }
                                size_t next_i = i;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        msg, n, i, spec.bs_run, spec.esc_q, spec.q_mult,
                                        spec.tail_bs, spec.tail_count, spec.unit_count, outer_q, 0, &next_i)) {
                                    i = next_i;
                                    closed_outer = 1;
                                    break;
                                }
                                i = next_i;
                                continue;
                            }
                            if (outer_q != '\0' && qch == outer_q) {
                                if (qch == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                                    ++i;
                                    continue;
                                }
                                size_t qrun = 1u;
                                while (i + qrun < n && msg[i + qrun] == outer_q) ++qrun;
                                if ((qrun % 2u) == 1u &&
                                    is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                    i += qrun - 1u;
                                    closed_outer = 1;
                                    break;
                                }
                                if ((qrun % 2u) == 0u &&
                                    is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                    i += qrun;
                                    closed_outer = 1;
                                    break;
                                }
                                if (qrun > 1u) {
                                    i += qrun;
                                    continue;
                                }
                            }
                            if (qch == ' ' || qch == '\t' || i == span_start) {
                                size_t next = (qch == ' ' || qch == '\t') ? i : span_start;
                                while (next < n && (msg[next] == ' ' || msg[next] == '\t')) ++next;
                                size_t new_i = next;
                                int id_rc = try_consume_phi_embedded_id(msg, n, next, dst, &count, &new_i);
                                if (id_rc < 0) { free(sb.data); return -1; }
                                if (id_rc > 0) { i = new_i; continue; }
                                if (qch == ' ' || qch == '\t') { i = next; continue; }
                            }
                            ++i;
                        }
                        if (closed_outer) break;
                        continue;
                    }
                    size_t cbs = 0u;
                    while (i + cbs < n && msg[i + cbs] == '\\') ++cbs;
                    if ((cbs % 2u) == 0u) {
                        i += cbs;
                        continue;
                    }
                    if (i + cbs < n && msg[i + cbs] != '\r' && msg[i + cbs] != '\n') {
                        i += cbs + 1u;
                        continue;
                    }
                    i += cbs;
                    continue;
                }
                if (ch == '"' || ch == '\'') {
                    char q = ch;
                    if (q == '\'' && i > first_non_ws && is_phi_apostrophe_inner(msg, n, i)) {
                        ++i;
                        continue;
                    }
                    if (q == '\'' && q != outer_q && i > val_start && is_preceded_by_phi_letter(msg, i)) {
                        ++i;
                        continue;
                    }
                    size_t run = 1u;
                    while (i + run < n && msg[i + run] == q) ++run;
                    int is_csv_outer = 0;
                    if (q == outer_q) {
                        const int at_plain_empty_close = (i > first_non_ws)
                            ? is_phi_boundary_after_quote(msg, n, i + run)
                            : (is_esc_strict_outer_close_boundary(msg, n, i + run, outer_q) ||
                               (i + run < n && (msg[i + run] == ',' || msg[i + run] == ';') &&
                                (is_after_delim_json_key(msg, n, i + run + 1u) ||
                                 (msg[i + run] == ',' && i + run + 1u < n &&
                                  (msg[i + run + 1u] == outer_q ||
                                   isdigit((unsigned char)msg[i + run + 1u]))))));
                        if ((run % 2u) == 1u && at_plain_empty_close) {
                            i += run - 1u;
                            break;
                        }
                        if (run >= 2u && is_esc_strict_outer_close_boundary(msg, n, i + run, outer_q)) {
                            i += run;
                            continue;
                        }
                        if (run == 1u && i != first_non_ws) {
                            ++i;
                            continue;
                        }
                        if (run >= 2u && (run % 2u) == 0u) is_csv_outer = 1;
                    } else {
                        if (run == 1u && i > first_non_ws &&
                            msg[i - 1u] != ' ' && msg[i - 1u] != '\t' &&
                            is_phi_boundary_after_quote(msg, n, i + 1u)) {
                            break;
                        }
                        if (run >= 2u && is_esc_strict_outer_close_boundary(msg, n, i + run, outer_q)) {
                            i += run;
                            continue;
                        }
                    }
                    i += run;
                    size_t span_start = i;
                    while (i < n) {
                        char qch = msg[i];
                        if (qch == '\r' || qch == '\n' ||
                            is_escaped_ws_sensitive_at(msg, n, i, &esc_checked_end)) {
                            break;
                        }
                        if (qch == '\\') {
                            i = skip_plain_quote_backslash_run(msg, n, i, q, run, outer_q);
                            continue;
                        }
                        if (!is_csv_outer && outer_q != '\0' && q != outer_q && qch == outer_q) {
                            if (qch == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                                ++i;
                                continue;
                            }
                            size_t qrun = 1u;
                            while (i + qrun < n && msg[i + qrun] == outer_q) ++qrun;
                            const size_t after = i + qrun;
                            if ((qrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, after)) {
                                i += qrun - 1u;
                                break;
                            }
                            if ((qrun % 2u) == 0u &&
                                (after >= n || msg[after] == '\r' || msg[after] == '\n' ||
                                 msg[after] == '}' || msg[after] == ']' || msg[after] == ')')) {
                                break;
                            }
                            i += qrun;
                            continue;
                        }
                        if (qch == q) {
                            if (q == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                                ++i;
                                continue;
                            }
                            size_t qrun = 1u;
                            while (i + qrun < n && msg[i + qrun] == q) ++qrun;
                            if (is_csv_outer) {
                                if ((qrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                    i += qrun - 1u;
                                    break;
                                }
                                if ((qrun % (2u * run)) == 0u) {
                                    i += qrun;
                                    continue;
                                }
                                if (qrun >= run && (qrun % 2u) == 0u) {
                                    if ((qrun % run) != 0u) {
                                        if (is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                            i += qrun;
                                            break;
                                        }
                                    } else if (is_esc_strict_outer_close_boundary(msg, n, i + qrun, outer_q)) {
                                        i += qrun;
                                        break;
                                    }
                                }
                                i += qrun;
                                continue;
                            } else if (q == outer_q) {
                                if ((qrun % 2u) == 0u) {
                                    if (is_phi_strict_outer_close(msg, n, i + qrun)) {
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
                                            if (is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                                i += qrun;
                                                break;
                                            }
                                        } else if (is_esc_strict_outer_close_boundary(msg, n, i + qrun, outer_q)) {
                                            i += qrun;
                                            break;
                                        }
                                    }
                                    i += qrun;
                                    continue;
                                }
                                if (qrun >= run ||
                                    (run > 1u && (run % 2u) == 1u && qrun == 1u &&
                                     is_phi_strict_outer_close(msg, n, i + 1u))) {
                                    i += qrun;
                                    break;
                                }
                                i += qrun;
                                continue;
                            }
                        }
                        if (qch == ' ' || qch == '\t' || i == span_start) {
                            size_t next = (qch == ' ' || qch == '\t') ? i : span_start;
                            while (next < n && (msg[next] == ' ' || msg[next] == '\t')) ++next;
                            size_t new_i = next;
                            int id_rc = try_consume_phi_embedded_id(msg, n, next, dst, &count, &new_i);
                            if (id_rc < 0) { free(sb.data); return -1; }
                            if (id_rc > 0) { i = new_i; continue; }
                            if (qch == ' ' || qch == '\t') { i = next; continue; }
                        }
                        ++i;
                    }
                    continue;
                }
                if (ch == ' ' || ch == '\t') {
                    size_t next = i;
                    while (next < n && (msg[next] == ' ' || msg[next] == '\t')) ++next;
                    if (next >= n || msg[next] == ',' || msg[next] == ';' || msg[next] == '|' ||
                        msg[next] == '\r' || msg[next] == '\n') {
                        break;
                    }
                    if (outer_q != '\0' && msg[next] == outer_q) {
                        size_t nrun = 1u;
                        while (next + nrun < n && msg[next + nrun] == outer_q) ++nrun;
                        if ((nrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, next + nrun)) {
                            i = next + nrun - 1u;
                            break;
                        }
                    }
                    if (msg[next] == '"' || msg[next] == '\'') {
                        i = next;
                        continue;
                    }
                    if (is_phi_next_field(msg, n, next) ||
                        is_escaped_ws_sensitive_at(msg, n, next, &esc_checked_end) ||
                        is_restart_sensitive_field_at(msg, n, next)) {
                        break;
                    }
                    size_t new_i = next;
                    int id_rc = try_consume_phi_embedded_id(msg, n, next, dst, &count, &new_i);
                    if (id_rc < 0) { free(sb.data); return -1; }
                    if (id_rc > 0) {
                        i = new_i;
                        continue;
                    }
                    i = next;
                    continue;
                }
                ++i;
            }
            continue;
        }
        if (is_hl7_start_boundary_at(msg, n, i) &&
            (ci_starts_with(msg + i, n - i, "pid|", 4) ||
             ci_starts_with(msg + i, n - i, "nk1|", 4))) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_PHI]")) { free(sb.data); return -1; }
            count++;
            i += 4;
            while (i < n && msg[i] != '\r' && msg[i] != '\n') {
                if (line_quote != '\0') {
                    if (msg[i] == '\\' && i + 1u < n &&
                        (msg[i + 1u] == '\\' || msg[i + 1u] == line_quote)) {
                        i += 2u;
                        continue;
                    }
                    if (msg[i] == line_quote) {
                        if (line_quote == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                            ++i;
                            continue;
                        }
                        size_t qrun = 1u;
                        while (i + qrun < n && msg[i + qrun] == line_quote) ++qrun;
                        const size_t after = i + qrun;
                        if (after >= n ||
                            ((qrun % 2u) == 1u && is_hl7_outer_quote_close(msg, n, after))) {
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
        if (ci_starts_with(msg + i, n - i, "bearer", 6)) {
            size_t sep = match_auth_scheme_sep(msg, n, i + 6u);
            if (sep > 0u) {
                if (!obs_buf_append_cstr(dst, "Bearer [REDACTED_TOKEN]")) { free(sb.data); return -1; }
                count++;
                i = consume_token_value(msg, n, i + 6u + sep, line_quote, 0, &esc_checked_end);
                continue;
            }
        }
        if (ci_starts_with(msg + i, n - i, "basic", 5)) {
            size_t sep = match_auth_scheme_sep(msg, n, i + 5u);
            if (sep > 0u) {
                if (!obs_buf_append_cstr(dst, "Basic [REDACTED_TOKEN]")) { free(sb.data); return -1; }
                count++;
                i = consume_token_value(msg, n, i + 5u + sep, line_quote, 0, &esc_checked_end);
                continue;
            }
        }
        if (ci_starts_with(msg + i, n - i, "ssn=", 4)) {
            if (!obs_buf_append_cstr(dst, "ssn=[REDACTED_SSN]")) { free(sb.data); return -1; }
            count++;
            i = consume_token_value(msg, n, i + 4u, line_quote, 1, &esc_checked_end);
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "rrn=", 4) || ci_starts_with(msg + i, n - i, "rrn:", 4)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i = consume_token_value(msg, n, i + 4u, line_quote, 0, &esc_checked_end);
            continue;
        }
        if (is_ssn_at(msg, n, i)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_SSN]")) { free(sb.data); return -1; }
            count++;
            i += 11;
            continue;
        }
        if (is_rrn_dash_at(msg, n, i)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i += 14;
            continue;
        }
        if (is_kr_rrn13_at(msg, n, i)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i += 13;
            continue;
        }
        if (msg[i] == '\r' || msg[i] == '\n') {
            line_quote = '\0';
        } else if (line_quote != '\0') {
            if (msg[i] == '\\' && i + 1u < n &&
                (msg[i + 1u] == '\\' || msg[i + 1u] == line_quote)) {
                if (!obs_buf_append(dst, msg + i, 2u)) { free(sb.data); return -1; }
                i += 2u;
                continue;
            }
            if (msg[i] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                    if (!obs_buf_append(dst, msg + i, 1u)) { free(sb.data); return -1; }
                    ++i;
                    continue;
                }
                if (i + 1u < n && msg[i + 1u] == line_quote &&
                    !is_phi_boundary_after_quote(msg, n, i + 2u)) {
                    if (i + 2u < n &&
                        match_structured_json_sensitive_key(
                            msg, n, i + 1u, line_quote, NULL, &esc_key_skip_end,
                            &plain_key_skip_end)) {
                        if (!obs_buf_append(dst, msg + i, 1u)) { free(sb.data); return -1; }
                        ++i;
                        continue;
                    }
                    if (!obs_buf_append(dst, msg + i, 2u)) { free(sb.data); return -1; }
                    i += 2u;
                    continue;
                }
                line_quote = '\0';
            }
        } else if (msg[i] == '"' ||
                   (msg[i] == '\'' && !(i > 0u && is_preceded_by_phi_letter(msg, i)))) {
            line_quote = msg[i];
        }
        if (!obs_buf_append(dst, msg + i, 1u)) { free(sb.data); return -1; }
        ++i;
    }
    if (out_count) *out_count = count;
    if (out_alloc) *out_alloc = sb.data;
    return 0;
}

static int64_t count_sensitive_patterns(const char* msg) {
    int64_t count = 0;
    (void)scan_and_redact_text(msg, NULL, &count);
    return count;
}

int32_t salus_rt_log_open(const char* path) {
    if (!path || path[0] == '\0' || strlen(path) >= MAX_PATH_LEN) return SALUS_OBS_ERR_INVALID;
    char norm[MAX_PATH_LEN];
    normalize_obs_path(path, norm, sizeof(norm));
    pthread_mutex_lock(&g_obs_mu);
    if (path_in_audit_sinks(norm) || file_has_audit_magic(path)) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_CHANNEL_COLLISION;
    }
    struct stat pre_st;
    if (stat(path, &pre_st) == 0 && dev_ino_in_audit_sinks(pre_st.st_dev, pre_st.st_ino)) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_CHANNEL_COLLISION;
    }
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (!g_logs[i].in_use) {
            int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
            if (fd < 0) {
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            (void)fchmod(fd, 0600);
            FILE* fp = fdopen(fd, "a");
            if (!fp) {
                close(fd);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            struct stat fd_st;
            if (fstat(fileno(fp), &fd_st) != 0) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            if (dev_ino_in_audit_sinks(fd_st.st_dev, fd_st.st_ino)) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_CHANNEL_COLLISION;
            }
            uint32_t next_gen = (g_logs[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
            g_logs[i].in_use = 1;
            g_logs[i].gen = next_gen;
            g_logs[i].fp = fp;
            snprintf(g_logs[i].path, sizeof(g_logs[i].path), "%s", norm);
            g_logs[i].has_dev_ino = 1;
            g_logs[i].dev = fd_st.st_dev;
            g_logs[i].ino = fd_st.st_ino;
            g_logs[i].redactions = 0;
            int32_t h = encode_obs_handle(i, next_gen);
            pthread_mutex_unlock(&g_obs_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
}

static int write_json_escaped(FILE* fp, const char* s) {
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        unsigned char c = *p;
        if (c == '"') {
            if (fputs("\\\"", fp) == EOF) return -1;
        } else if (c == '\\') {
            if (fputs("\\\\", fp) == EOF) return -1;
        } else if (c == '\n') {
            if (fputs("\\n", fp) == EOF) return -1;
        } else if (c == '\r') {
            if (fputs("\\r", fp) == EOF) return -1;
        } else if (c == '\t') {
            if (fputs("\\t", fp) == EOF) return -1;
        } else if (c < 0x20) {
            if (fprintf(fp, "\\u%04x", (unsigned int)c) < 0) return -1;
        } else {
            if (fputc((int)c, fp) == EOF) return -1;
        }
    }
    return 0;
}

int32_t salus_rt_log_write(int32_t handle, int32_t level, const char* component, const char* message) {
    if (!component || !message || level < SALUS_LOG_INFO || level > SALUS_LOG_ERROR) {
        return SALUS_OBS_ERR_INVALID;
    }
    char* clean_comp = NULL;
    char* clean_msg = NULL;
    int64_t comp_matched = 0;
    int64_t matched = 0;
    if (scan_and_redact_text(component, &clean_comp, &comp_matched) != 0 ||
        scan_and_redact_text(message, &clean_msg, &matched) != 0) {
        free(clean_comp);
        free(clean_msg);
        return SALUS_OBS_ERR_IO;
    }
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        free(clean_comp);
        free(clean_msg);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    const char* lvl = (level == SALUS_LOG_ERROR) ? "ERROR" : (level == SALUS_LOG_WARN ? "WARN" : "INFO");
    s->redactions += comp_matched + matched;
    if (fprintf(s->fp, "{\"level\":\"%s\",\"component\":\"", lvl) < 0 ||
        write_json_escaped(s->fp, clean_comp) < 0 ||
        fputs("\",\"msg\":\"", s->fp) == EOF ||
        write_json_escaped(s->fp, clean_msg) < 0 ||
        fputs("\"}\n", s->fp) == EOF) {
        free(clean_comp);
        free(clean_msg);
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    free(clean_comp);
    free(clean_msg);
    if (fflush(s->fp) != 0) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

int64_t salus_rt_log_redaction_count(int32_t handle) {
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    int64_t rc = s ? s->redactions : (int64_t)SALUS_OBS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_obs_mu);
    return rc;
}

int32_t salus_rt_log_close(int32_t handle) {
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    uint32_t prev_gen = s->gen;
    fclose(s->fp);
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

int32_t salus_rt_metric_counter_inc(const char* name, int64_t delta) {
    if (!name || name[0] == '\0' || strlen(name) >= 128) return SALUS_OBS_ERR_INVALID;
    pthread_mutex_lock(&g_obs_mu);
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_counters[i].in_use && strcmp(g_counters[i].name, name) == 0) {
            if ((delta > 0 && g_counters[i].value > INT64_MAX - delta) ||
                (delta < 0 && g_counters[i].value < INT64_MIN - delta)) {
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_INVALID;
            }
            g_counters[i].value += delta;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (!g_counters[i].in_use) {
            g_counters[i].in_use = 1;
            snprintf(g_counters[i].name, sizeof(g_counters[i].name), "%s", name);
            g_counters[i].value = delta;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
}

int64_t salus_rt_metric_counter_get(const char* name) {
    if (!name || name[0] == '\0') return 0;
    pthread_mutex_lock(&g_obs_mu);
    int64_t val = 0;
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_counters[i].in_use && strcmp(g_counters[i].name, name) == 0) {
            val = g_counters[i].value;
            break;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return val;
}

int32_t salus_rt_metric_hist_observe_ms(const char* name, int64_t value_ms) {
    if (!name || name[0] == '\0' || strlen(name) >= 128 ||
        value_ms < 0 || value_ms > SALUS_OBS_MAX_HIST_MS) {
        return SALUS_OBS_ERR_INVALID;
    }
    pthread_mutex_lock(&g_obs_mu);
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_hists[i].in_use && strcmp(g_hists[i].name, name) == 0) {
            g_hists[i].count++;
            if (value_ms > g_hists[i].max_ms) g_hists[i].max_ms = value_ms;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (!g_hists[i].in_use) {
            g_hists[i].in_use = 1;
            snprintf(g_hists[i].name, sizeof(g_hists[i].name), "%s", name);
            g_hists[i].count = 1;
            g_hists[i].max_ms = value_ms;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
}

int64_t salus_rt_metric_hist_count(const char* name) {
    if (!name || name[0] == '\0') return 0;
    pthread_mutex_lock(&g_obs_mu);
    int64_t val = 0;
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_hists[i].in_use && strcmp(g_hists[i].name, name) == 0) {
            val = g_hists[i].count;
            break;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return val;
}

int64_t salus_rt_metric_hist_max_ms(const char* name) {
    if (!name || name[0] == '\0') return 0;
    pthread_mutex_lock(&g_obs_mu);
    int64_t val = 0;
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_hists[i].in_use && strcmp(g_hists[i].name, name) == 0) {
            val = g_hists[i].max_ms;
            break;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return val;
}
