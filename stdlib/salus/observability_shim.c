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
    while (i < n) {
        if (ci_starts_with(msg + i, n - i, "phi:", 4) ||
            ci_starts_with(msg + i, n - i, "patientname=", 12) ||
            ci_starts_with(msg + i, n - i, "patient_name=", 13)) {
            size_t prefix_len = ci_starts_with(msg + i, n - i, "phi:", 4)
                ? 4u
                : (ci_starts_with(msg + i, n - i, "patientname=", 12) ? 12u : 13u);
            if (!obs_buf_append_cstr(dst, "[REDACTED_PHI]")) { free(sb.data); return -1; }
            count++;
            i += prefix_len;
            while (i < n) {
                char ch = msg[i];
                if (ch == ',' || ch == ';' || ch == '|' || ch == '\r' || ch == '\n' || ch == '"' || ch == '\'') {
                    break;
                }
                if (ch == ' ' || ch == '\t') {
                    size_t next = i;
                    while (next < n && (msg[next] == ' ' || msg[next] == '\t')) ++next;
                    if (next >= n || msg[next] == ',' || msg[next] == ';' || msg[next] == '|' ||
                        msg[next] == '\r' || msg[next] == '\n' || msg[next] == '"' || msg[next] == '\'') {
                        break;
                    }
                    size_t k = next;
                    while (k < n && (isalnum((unsigned char)msg[k]) || msg[k] == '_' || msg[k] == '.' || msg[k] == '-')) {
                        ++k;
                    }
                    if ((k > next && k < n && msg[k] == '=') ||
                        ci_starts_with(msg + next, n - next, "phi:", 4) ||
                        ci_starts_with(msg + next, n - next, "bearer ", 7) ||
                        ci_starts_with(msg + next, n - next, "basic ", 6) ||
                        ci_starts_with(msg + next, n - next, "pid|", 4)) {
                        break;
                    }
                    i = next;
                    continue;
                }
                ++i;
            }
            continue;
        }
        if ((i == 0 || msg[i - 1] == '\r' || msg[i - 1] == '\n') &&
            (ci_starts_with(msg + i, n - i, "pid|", 4) || ci_starts_with(msg + i, n - i, "nk1|", 4))) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_PHI]")) { free(sb.data); return -1; }
            count++;
            i += 4;
            while (i < n && msg[i] != '\r' && msg[i] != '\n') ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "bearer ", 7)) {
            if (!obs_buf_append_cstr(dst, "Bearer [REDACTED_TOKEN]")) { free(sb.data); return -1; }
            count++;
            i += 7;
            while (i < n && !isspace((unsigned char)msg[i])) ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "basic ", 6)) {
            if (!obs_buf_append_cstr(dst, "Basic [REDACTED_TOKEN]")) { free(sb.data); return -1; }
            count++;
            i += 6;
            while (i < n && !isspace((unsigned char)msg[i])) ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "ssn=", 4)) {
            if (!obs_buf_append_cstr(dst, "ssn=[REDACTED_SSN]")) { free(sb.data); return -1; }
            count++;
            i += 4;
            while (i < n && !isspace((unsigned char)msg[i]) && msg[i] != ',' && msg[i] != ';') ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "rrn=", 4) || ci_starts_with(msg + i, n - i, "rrn:", 4)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i += 4;
            while (i < n && !isspace((unsigned char)msg[i]) && msg[i] != ',' && msg[i] != ';') ++i;
            continue;
        }
        if (i + 11 <= n &&
            (i == 0 || !isdigit((unsigned char)msg[i - 1])) &&
            (i + 11 == n || !isdigit((unsigned char)msg[i + 11])) &&
            isdigit((unsigned char)msg[i]) && isdigit((unsigned char)msg[i + 1]) && isdigit((unsigned char)msg[i + 2]) &&
            msg[i + 3] == '-' &&
            isdigit((unsigned char)msg[i + 4]) && isdigit((unsigned char)msg[i + 5]) &&
            msg[i + 6] == '-' &&
            isdigit((unsigned char)msg[i + 7]) && isdigit((unsigned char)msg[i + 8]) &&
            isdigit((unsigned char)msg[i + 9]) && isdigit((unsigned char)msg[i + 10])) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_SSN]")) { free(sb.data); return -1; }
            count++;
            i += 11;
            continue;
        }
        if (i + 14 <= n &&
            (i == 0 || !isdigit((unsigned char)msg[i - 1])) &&
            (i + 14 == n || !isdigit((unsigned char)msg[i + 14])) &&
            msg[i + 6] == '-') {
            int ok = 1;
            for (size_t k = 0; k < 6; ++k) if (!isdigit((unsigned char)msg[i + k])) ok = 0;
            for (size_t k = 7; k < 14; ++k) if (!isdigit((unsigned char)msg[i + k])) ok = 0;
            if (ok) {
                if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
                count++;
                i += 14;
                continue;
            }
        }
        if (is_kr_rrn13_at(msg, n, i)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i += 13;
            continue;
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
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    const char* lvl = (level == SALUS_LOG_ERROR) ? "ERROR" : (level == SALUS_LOG_WARN ? "WARN" : "INFO");
    char* clean_comp = NULL;
    char* clean_msg = NULL;
    int64_t comp_matched = 0;
    int64_t matched = 0;
    if (scan_and_redact_text(component, &clean_comp, &comp_matched) != 0 ||
        scan_and_redact_text(message, &clean_msg, &matched) != 0) {
        free(clean_comp);
        free(clean_msg);
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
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
