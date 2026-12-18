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

/* Compact FIPS 180-4 SHA-256 for audit hash chaining (CL-10). */
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} ObsSha256Ctx;

static const uint32_t kObsSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t obs_rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32u - n));
}

static void obs_sha256_transform(ObsSha256Ctx* ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = obs_rotr32(w[i - 15], 7) ^ obs_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = obs_rotr32(w[i - 2], 17) ^ obs_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = obs_rotr32(e, 6) ^ obs_rotr32(e, 11) ^ obs_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + kObsSha256K[i] + w[i];
        uint32_t s0 = obs_rotr32(a, 2) ^ obs_rotr32(a, 13) ^ obs_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void obs_sha256_init(ObsSha256Ctx* ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

static void obs_sha256_update(ObsSha256Ctx* ctx, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64u) {
            obs_sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512u;
            ctx->buflen = 0;
        }
    }
}

static void obs_sha256_final(ObsSha256Ctx* ctx, char out_hex[65]) {
    static const char kHex[] = "0123456789abcdef";
    uint8_t digest[32];
    ctx->bitlen += (uint64_t)ctx->buflen * 8u;
    ctx->buf[ctx->buflen++] = 0x80u;
    if (ctx->buflen > 56u) {
        while (ctx->buflen < 64u) ctx->buf[ctx->buflen++] = 0;
        obs_sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 56u) ctx->buf[ctx->buflen++] = 0;
    for (int i = 7; i >= 0; --i) {
        ctx->buf[56 + (7 - i)] = (uint8_t)((ctx->bitlen >> (i * 8)) & 0xFFu);
    }
    obs_sha256_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; ++i) {
        digest[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xFFu);
        digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xFFu);
        digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xFFu);
        digest[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xFFu);
    }
    for (int i = 0; i < 32; ++i) {
        out_hex[i * 2] = kHex[(digest[i] >> 4) & 0x0Fu];
        out_hex[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
    }
    out_hex[64] = '\0';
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
    snprintf(header, sizeof(header), "%s|%lld|%lld|",
             prev_hash, (long long)seq, (long long)ts_ms);
    ObsSha256Ctx ctx;
    obs_sha256_init(&ctx);
    obs_sha256_update(&ctx, (const uint8_t*)header, strlen(header));
    obs_sha256_update(&ctx, (const uint8_t*)actor, strlen(actor));
    obs_sha256_update(&ctx, (const uint8_t*)"|", 1);
    obs_sha256_update(&ctx, (const uint8_t*)action, strlen(action));
    obs_sha256_update(&ctx, (const uint8_t*)"|", 1);
    obs_sha256_update(&ctx, (const uint8_t*)resource_id, strlen(resource_id));
    obs_sha256_final(&ctx, out_hex);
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

int32_t salus_rt_audit_verify_chain(const char* path) {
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
        memcpy(expected_prev, fields[6], 65);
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
        if (ci_starts_with(msg + i, n - i, "phi:", 4) ||
            ci_starts_with(msg + i, n - i, "rrn:", 4) ||
            ci_starts_with(msg + i, n - i, "rrn=", 4)) {
            count++;
            i += 4;
            while (i < n && !isspace((unsigned char)msg[i]) && msg[i] != ',' && msg[i] != ';') {
                ++i;
            }
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "patientname=", 12)) {
            count++;
            i += 12;
            while (i < n && !isspace((unsigned char)msg[i]) && msg[i] != ',' && msg[i] != ';') ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "patient_name=", 13)) {
            count++;
            i += 13;
            while (i < n && !isspace((unsigned char)msg[i]) && msg[i] != ',' && msg[i] != ';') ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "ssn=", 4)) {
            count++;
            i += 4;
            while (i < n && !isspace((unsigned char)msg[i]) && msg[i] != ',' && msg[i] != ';') ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "bearer ", 7)) {
            count++;
            i += 7;
            while (i < n && !isspace((unsigned char)msg[i])) ++i;
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "basic ", 6)) {
            count++;
            i += 6;
            while (i < n && !isspace((unsigned char)msg[i])) ++i;
            continue;
        }
        if ((i == 0 || msg[i - 1] == '\r' || msg[i - 1] == '\n') &&
            (ci_starts_with(msg + i, n - i, "pid|", 4) || ci_starts_with(msg + i, n - i, "nk1|", 4))) {
            count++;
            i += 4;
            while (i < n && msg[i] != '\r' && msg[i] != '\n') ++i;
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
                count++;
                i += 14;
                continue;
            }
        }
        if (is_kr_rrn13_at(msg, n, i)) {
            count++;
            i += 13;
            continue;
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
