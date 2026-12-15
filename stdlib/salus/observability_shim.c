/* Standalone C99 separated audit, operational log, and metrics implementation
 * of runtime/abi/salus_rt_observability.h (CL-04, CL-10).
 *
 * - Audit channel: append-only JSONL with 64-bit FNV-1a rolling hash chain and fsync.
 * - Operational log channel: refuses to share a path with any open audit sink and
 *   automatically redacts PHI:/SSN/RRN/Bearer patterns before writing.
 * - Metrics channel: bounded counter and latency-histogram tables.
 */

#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "../../runtime/abi/salus_rt_observability.h"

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

typedef struct {
    int in_use;
    int poisoned;
    uint32_t gen;
    FILE* fp;
    char path[MAX_PATH_LEN];
    int has_dev_ino;
    dev_t dev;
    ino_t ino;
    uint64_t last_hash;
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

static int parse_canonical_hex64(const char* s, uint64_t* out) {
    if (!s || strlen(s) != 16) return 0;
    for (int i = 0; i < 16; ++i) {
        char c = s[i];
        int ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return 0;
    }
    errno = 0;
    char* endp = NULL;
    unsigned long long v = strtoull(s, &endp, 16);
    if (errno != 0 || !endp || *endp != '\0') return 0;
    *out = (uint64_t)v;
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

static uint64_t fnv1a_step(uint64_t seed, const char* s) {
    uint64_t h = seed;
    while (*s) {
        h ^= (uint8_t)(*s++);
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t compute_audit_hash(
    uint64_t prev_hash,
    int64_t seq,
    const char* actor,
    const char* action,
    const char* resource_id,
    int64_t ts_ms) {
    char header[128];
    snprintf(header, sizeof(header), "%016llx|%lld|%lld|",
             (unsigned long long)prev_hash, (long long)seq, (long long)ts_ms);
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_step(h, header);
    h = fnv1a_step(h, actor);
    h = fnv1a_step(h, "|");
    h = fnv1a_step(h, action);
    h = fnv1a_step(h, "|");
    h = fnv1a_step(h, resource_id);
    return h;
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
            int fd = open(path, O_RDWR | O_CREAT | O_APPEND, 0600);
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
            uint64_t expected_prev = 0ULL;
            int64_t expected_seq = 1;
            uint64_t recovered_hash = 0ULL;
            int64_t recovered_seq = 0;
            int had_nul = 0;
            int io_err = 0;
            while (read_audit_line(fp, line, sizeof(line), &had_nul, &io_err)) {
                if (had_nul) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_TAMPERED;
                }
                size_t len = strlen(line);
                while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
                if (len == 0) continue;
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
                uint64_t prev = 0;
                uint64_t stored_hash = 0;
                if (!parse_canonical_i64(fields[0], &seq) ||
                    !parse_canonical_i64(fields[1], &ts_ms) ||
                    !parse_canonical_hex64(fields[5], &prev) ||
                    !parse_canonical_hex64(fields[6], &stored_hash) ||
                    seq != expected_seq || prev != expected_prev ||
                    compute_audit_hash(prev, seq, fields[2], fields[3], fields[4], ts_ms) != stored_hash) {
                    fclose(fp);
                    pthread_mutex_unlock(&g_obs_mu);
                    return SALUS_OBS_ERR_TAMPERED;
                }
                recovered_hash = stored_hash;
                recovered_seq = seq;
                expected_prev = stored_hash;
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
            g_audits[i].last_hash = recovered_hash;
            g_audits[i].seq = recovered_seq;
            int32_t h = encode_obs_handle(i, next_gen);
            pthread_mutex_unlock(&g_obs_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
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
    uint64_t prev = s->last_hash;
    uint64_t hash = compute_audit_hash(prev, seq, actor, action, resource_id, ts_ms);

    if (fprintf(s->fp, "%lld|%lld|%s|%s|%s|%016llx|%016llx\n",
                (long long)seq, (long long)ts_ms, actor, action, resource_id,
                (unsigned long long)prev, (unsigned long long)hash) < 0) {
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
    s->last_hash = hash;
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

int32_t salus_rt_audit_verify_chain(const char* path) {
    if (!path || path[0] == '\0' || strlen(path) >= MAX_PATH_LEN) return SALUS_OBS_ERR_INVALID;
    struct stat st;
    if (stat(path, &st) != 0 || S_ISDIR(st.st_mode)) return SALUS_OBS_ERR_IO;
    FILE* fp = fopen(path, "r");
    if (!fp) return SALUS_OBS_ERR_IO;

    char line[4096];
    uint64_t expected_prev = 0ULL;
    int64_t expected_seq = 1;
    int had_nul = 0;
    int io_err = 0;
    while (read_audit_line(fp, line, sizeof(line), &had_nul, &io_err)) {
        if (had_nul) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0) continue;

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
        uint64_t prev = 0;
        uint64_t stored_hash = 0;
        if (!parse_canonical_i64(fields[0], &seq) ||
            !parse_canonical_i64(fields[1], &ts_ms) ||
            !parse_canonical_hex64(fields[5], &prev) ||
            !parse_canonical_hex64(fields[6], &stored_hash) ||
            seq != expected_seq || prev != expected_prev) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        uint64_t recomputed = compute_audit_hash(prev, seq, fields[2], fields[3], fields[4], ts_ms);
        if (recomputed != stored_hash) {
            fclose(fp);
            return SALUS_OBS_ERR_TAMPERED;
        }
        expected_prev = stored_hash;
        expected_seq++;
    }
    if (io_err || ferror(fp)) {
        fclose(fp);
        return SALUS_OBS_ERR_IO;
    }
    fclose(fp);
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

/* Counts every sensitive pattern occurrence using the same left-to-right scan as kcenon::logger. */
static int64_t count_sensitive_patterns(const char* msg) {
    if (!msg) return 0;
    size_t n = strlen(msg);
    int64_t count = 0;
    size_t i = 0;
    while (i < n) {
        if (i + 4 <= n && memcmp(msg + i, "PHI:", 4) == 0) {
            count++;
            i += 4;
            while (i < n && !isspace((unsigned char)msg[i]) && msg[i] != ',' && msg[i] != ';') {
                ++i;
            }
            continue;
        }
        if (i + 7 <= n && memcmp(msg + i, "Bearer ", 7) == 0) {
            count++;
            i += 7;
            while (i < n && !isspace((unsigned char)msg[i])) {
                ++i;
            }
            continue;
        }
        if (i + 11 <= n &&
            isdigit((unsigned char)msg[i]) && isdigit((unsigned char)msg[i + 1]) && isdigit((unsigned char)msg[i + 2]) &&
            msg[i + 3] == '-' &&
            isdigit((unsigned char)msg[i + 4]) && isdigit((unsigned char)msg[i + 5]) &&
            msg[i + 6] == '-' &&
            isdigit((unsigned char)msg[i + 7]) && isdigit((unsigned char)msg[i + 8]) &&
            isdigit((unsigned char)msg[i + 9]) && isdigit((unsigned char)msg[i + 10])) {
            count++;
            i += 11;
            continue;
        }
        if (i + 14 <= n && msg[i + 6] == '-') {
            int ok = 1;
            for (size_t k = 0; k < 6; ++k) if (!isdigit((unsigned char)msg[i + k])) ok = 0;
            for (size_t k = 7; k < 14; ++k) if (!isdigit((unsigned char)msg[i + k])) ok = 0;
            if (ok) {
                count++;
                i += 14;
                continue;
            }
        }
        ++i;
    }
    return count;
}

int32_t salus_rt_log_open(const char* path) {
    if (!path || path[0] == '\0' || strlen(path) >= MAX_PATH_LEN) return SALUS_OBS_ERR_INVALID;
    char norm[MAX_PATH_LEN];
    normalize_obs_path(path, norm, sizeof(norm));
    pthread_mutex_lock(&g_obs_mu);
    if (path_in_audit_sinks(norm)) {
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
            int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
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
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    const char* lvl = (level == SALUS_LOG_ERROR) ? "ERROR" : (level == SALUS_LOG_WARN ? "WARN" : "INFO");
    const char* out_comp = component;
    int64_t comp_matched = count_sensitive_patterns(component);
    if (comp_matched > 0) {
        out_comp = "[REDACTED]";
        s->redactions += comp_matched;
    }
    const char* out_msg = message;
    int64_t matched = count_sensitive_patterns(message);
    if (matched > 0) {
        out_msg = "[REDACTED]";
        s->redactions += matched;
    }
    if (fprintf(s->fp, "{\"level\":\"%s\",\"component\":\"", lvl) < 0 ||
        write_json_escaped(s->fp, out_comp) < 0 ||
        fputs("\",\"msg\":\"", s->fp) == EOF ||
        write_json_escaped(s->fp, out_msg) < 0 ||
        fputs("\"}\n", s->fp) == EOF) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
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
