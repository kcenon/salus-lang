/* Standalone C99 DICOM Part 10, allow-list PS3.15 Basic Profile de-identification,
 * and HL7 ORM^O01 -> MWL bridge implementation of runtime/abi/salus_rt_pacs.h.
 *
 * Implements real DICOM Part 10 Explicit VR Little Endian encoding/decoding:
 *   - 128-byte zero preamble + "DICM" magic
 *   - Mandatory Group 0002 File Meta Information with (0002,0010) Transfer Syntax UID
 *     validated before dataset body (Explicit VR Little Endian 1.2.840.10008.1.2.1)
 *   - Both 2-byte length VRs and 4-byte length VRs (OB/OD/OF/OL/OV/OW/SQ/SV/UC/UN/UR/UT/UV)
 *   - Lossless raw-byte preservation for binary VRs (no strlen truncation or padding strip)
 *   - Ascending (group, element) tag ordering and mkstemp + fsync + 0600 atomic writes
 *   - Fail-closed allow-list PS3.15 Basic Profile de-identification with HMAC-SHA-256 UID remapping
 *   - Thread-local return buffers (eliminating cross-thread UAF races)
 *
 * Note: DIMSE network operations (C-ECHO SCP/SCU) are intentionally unimplemented
 * in the standalone C shim (returning SALUS_PACS_ERR_IO); full DIMSE networking
 * is provided by the kcenon/pacs_system adapter (--backend kcenon).
 */

#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "../../runtime/abi/salus_rt_pacs.h"

#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_DATASETS SALUS_PACS_MAX_DATASETS
#define MAX_TAGS_PER_DS 4096
#define MAX_TAG_VAL_BYTES (1024u * 1024u)

typedef struct {
    uint16_t group;
    uint16_t elem;
    char tag_hex[9];
    char vr[3];
    char* value;
    size_t len;
} DicomTag;

typedef struct {
    int in_use;
    uint32_t gen;
    DicomTag* tags;
    size_t count;
    size_t cap;
} DicomDataset;

static DicomDataset g_ds[MAX_DATASETS];
static pthread_mutex_t g_pacs_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_uid_key_ready = 0;
static uint8_t g_uid_key[32];
static pthread_key_t g_pacs_tls_key;
static pthread_once_t g_pacs_tls_once = PTHREAD_ONCE_INIT;

static void pacs_tls_key_init(void) {
    (void)pthread_key_create(&g_pacs_tls_key, free);
}

static const char* pacs_copy_thread_local(const char* src) {
    if (!src || src[0] == '\0') return "";
    (void)pthread_once(&g_pacs_tls_once, pacs_tls_key_init);
    size_t len = strlen(src);
    char* prev = (char*)pthread_getspecific(g_pacs_tls_key);
    char* copy = (char*)malloc(len + 1u);
    if (!copy) return "";
    memcpy(copy, src, len + 1u);
    (void)pthread_setspecific(g_pacs_tls_key, copy);
    free(prev);
    return copy;
}

/* ---------------- Compact FIPS 180-4 SHA-256 + RFC 2104 HMAC-SHA-256 ---------------- */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} Sha256Ctx;

static const uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_transform(Sha256Ctx* ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + kSha256K[i] + w[i];
        uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256Ctx* ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

static void sha256_update(Sha256Ctx* ctx, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64u) {
            sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512u;
            ctx->buflen = 0;
        }
    }
}

static void sha256_final(Sha256Ctx* ctx, uint8_t out[32]) {
    ctx->bitlen += (uint64_t)ctx->buflen * 8u;
    ctx->buf[ctx->buflen++] = 0x80u;
    if (ctx->buflen > 56u) {
        while (ctx->buflen < 64u) ctx->buf[ctx->buflen++] = 0;
        sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 56u) ctx->buf[ctx->buflen++] = 0;
    for (int i = 7; i >= 0; --i) {
        ctx->buf[56 + (7 - i)] = (uint8_t)((ctx->bitlen >> (i * 8)) & 0xFFu);
    }
    sha256_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; ++i) {
        out[i * 4]     = (uint8_t)((ctx->state[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xFFu);
    }
}

static void hmac_sha256(const uint8_t key[32], const char* domain, const char* input, uint8_t out[32]) {
    uint8_t ipad[64], opad[64];
    for (size_t i = 0; i < 64u; ++i) {
        uint8_t kb = (i < 32u) ? key[i] : 0u;
        ipad[i] = (uint8_t)(kb ^ 0x36u);
        opad[i] = (uint8_t)(kb ^ 0x5cu);
    }
    uint8_t inner[32];
    Sha256Ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, ipad, 64u);
    sha256_update(&ctx, (const uint8_t*)domain, strlen(domain));
    const uint8_t sep = 0x1fu;
    sha256_update(&ctx, &sep, 1u);
    sha256_update(&ctx, (const uint8_t*)input, strlen(input));
    sha256_final(&ctx, inner);

    sha256_init(&ctx);
    sha256_update(&ctx, opad, 64u);
    sha256_update(&ctx, inner, 32u);
    sha256_final(&ctx, out);
}

/* ---------------- Handle & Tag Helpers ---------------- */

static int32_t encode_pacs_handle(int idx, uint32_t gen) {
    return (int32_t)(((gen & 0x7FFFFFu) << 8) | (uint32_t)(idx + 1));
}

static DicomDataset* get_ds_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_DATASETS || gen == 0) return NULL;
    return (g_ds[idx].in_use && g_ds[idx].gen == gen) ? &g_ds[idx] : NULL;
}

static void free_dataset_tags_locked(DicomDataset* ds) {
    if (ds->tags) {
        for (size_t i = 0; i < ds->count; ++i) {
            free(ds->tags[i].value);
        }
        free(ds->tags);
        ds->tags = NULL;
    }
    ds->count = 0;
    ds->cap = 0;
}

static int is_string_vr(const char* vr) {
    if (!vr || strlen(vr) != 2) return 0;
    static const char* const str_vrs[] = {
        "AE", "AS", "CS", "DA", "DS", "DT", "IS", "LO", "LT",
        "PN", "SH", "ST", "TM", "UC", "UI", "UR", "UT"
    };
    for (size_t i = 0; i < sizeof(str_vrs) / sizeof(str_vrs[0]); ++i) {
        if (vr[0] == str_vrs[i][0] && vr[1] == str_vrs[i][1]) return 1;
    }
    return 0;
}

static int is_binary_vr(const char* vr) {
    if (!vr || strlen(vr) != 2) return 0;
    static const char* const bin_vrs[] = {
        "AT", "FD", "FL", "OB", "OD", "OF", "OL", "OV", "OW", "SL", "SQ", "SS", "SV", "UL", "UN", "US", "UV"
    };
    for (size_t i = 0; i < sizeof(bin_vrs) / sizeof(bin_vrs[0]); ++i) {
        if (vr[0] == bin_vrs[i][0] && vr[1] == bin_vrs[i][1]) return 1;
    }
    return 0;
}

static int is_valid_vr(const char* vr) {
    return is_string_vr(vr) || is_binary_vr(vr);
}

static int is_long_vr(const char* vr) {
    if (!vr || strlen(vr) != 2) return 0;
    static const char* const long_vrs[] = {
        "OB", "OD", "OF", "OL", "OV", "OW", "SQ", "SV", "UC", "UN", "UR", "UT", "UV"
    };
    for (size_t i = 0; i < sizeof(long_vrs) / sizeof(long_vrs[0]); ++i) {
        if (vr[0] == long_vrs[i][0] && vr[1] == long_vrs[i][1]) return 1;
    }
    return 0;
}

static int parse_tag_hex(const char* tag_hex, uint16_t* out_g, uint16_t* out_e, char out_norm[9]) {
    if (!tag_hex || strlen(tag_hex) != 8) return -1;
    for (int i = 0; i < 8; ++i) {
        if (!isxdigit((unsigned char)tag_hex[i])) return -1;
        out_norm[i] = (char)toupper((unsigned char)tag_hex[i]);
    }
    out_norm[8] = '\0';
    unsigned int g = 0, e = 0;
    if (sscanf(out_norm, "%4x%4x", &g, &e) != 2) return -1;
    *out_g = (uint16_t)g;
    *out_e = (uint16_t)e;
    return 0;
}

const char* salus_rt_pacs_backend_name(void) {
    return "standalone-dicom";
}

static int32_t set_tag_bytes_locked(DicomDataset* ds, const char* tag_hex, const char* vr,
                                    const void* data, size_t vlen) {
    if (!tag_hex || !vr || (!data && vlen > 0) || !is_valid_vr(vr)) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    if (vlen > MAX_TAG_VAL_BYTES) return SALUS_PACS_ERR_INVALID;
    if (!is_long_vr(vr) && vlen > 65534u) return SALUS_PACS_ERR_INVALID;

    char* dup = (char*)malloc(vlen + 1u);
    if (!dup) return SALUS_PACS_ERR_IO;
    if (vlen > 0) memcpy(dup, data, vlen);
    dup[vlen] = '\0';

    for (size_t i = 0; i < ds->count; ++i) {
        if (ds->tags[i].group == g && ds->tags[i].elem == e) {
            memcpy(ds->tags[i].vr, vr, 3);
            free(ds->tags[i].value);
            ds->tags[i].value = dup;
            ds->tags[i].len = vlen;
            return SALUS_PACS_OK;
        }
    }
    if (ds->count >= MAX_TAGS_PER_DS) {
        free(dup);
        return SALUS_PACS_ERR_FULL;
    }
    if (ds->count == ds->cap) {
        size_t ncap = ds->cap == 0 ? 32u : ds->cap * 2u;
        if (ncap > MAX_TAGS_PER_DS) ncap = MAX_TAGS_PER_DS;
        DicomTag* ntags = (DicomTag*)realloc(ds->tags, ncap * sizeof(DicomTag));
        if (!ntags) {
            free(dup);
            return SALUS_PACS_ERR_IO;
        }
        ds->tags = ntags;
        ds->cap = ncap;
    }
    DicomTag* t = &ds->tags[ds->count++];
    t->group = g;
    t->elem = e;
    memcpy(t->tag_hex, norm, 9);
    memcpy(t->vr, vr, 3);
    t->value = dup;
    t->len = vlen;
    return SALUS_PACS_OK;
}

static int32_t set_tag_locked(DicomDataset* ds, const char* tag_hex, const char* vr, const char* value) {
    if (!value || !is_string_vr(vr)) return SALUS_PACS_ERR_INVALID;
    return set_tag_bytes_locked(ds, tag_hex, vr, value, strlen(value));
}

static int is_valid_utf8_no_nul(const unsigned char* s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        if (c == 0x00) return 0;
        if (c < 0x80) {
            i += 1;
            continue;
        }
        if (c < 0xC2 || c > 0xF4) return 0;
        size_t w = (c < 0xE0) ? 2u : ((c < 0xF0) ? 3u : 4u);
        if (i + w > len) return 0;
        for (size_t k = 1; k < w; ++k) {
            if ((s[i + k] & 0xC0u) != 0x80u) return 0;
        }
        unsigned char second = s[i + 1];
        if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second >= 0xA0) ||
            (c == 0xF0 && second < 0x90) || (c == 0xF4 && second >= 0x90)) {
            return 0;
        }
        i += w;
    }
    return 1;
}

static int has_non_ascii_bytes(const char* s) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if (*p >= 0x80u) return 1;
    }
    return 0;
}

static const DicomTag* find_tag_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    for (size_t i = 0; i < ds->count; ++i) {
        if (ds->tags[i].group == g && ds->tags[i].elem == e) {
            return &ds->tags[i];
        }
    }
    return NULL;
}

static const char* find_tag_value_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    const DicomTag* t = find_tag_locked(ds, g, e);
    return t ? (t->value ? t->value : "") : NULL;
}

int32_t salus_rt_dicom_new(void) {
    pthread_mutex_lock(&g_pacs_mu);
    for (int i = 0; i < MAX_DATASETS; ++i) {
        if (!g_ds[i].in_use) {
            uint32_t next_gen = (g_ds[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
            memset(&g_ds[i], 0, sizeof(g_ds[i]));
            g_ds[i].in_use = 1;
            g_ds[i].gen = next_gen;
            if (set_tag_locked(&g_ds[i], "00080005", "CS", "ISO_IR 192") != SALUS_PACS_OK) {
                free_dataset_tags_locked(&g_ds[i]);
                g_ds[i].in_use = 0;
                pthread_mutex_unlock(&g_pacs_mu);
                return SALUS_PACS_ERR_IO;
            }
            int32_t h = encode_pacs_handle(i, next_gen);
            pthread_mutex_unlock(&g_pacs_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_pacs_mu);
    return SALUS_PACS_ERR_FULL;
}

int32_t salus_rt_dicom_set_tag(int32_t handle, const char* tag_hex, const char* vr, const char* value) {
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_locked(ds, tag_hex, vr, value) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

const char* salus_rt_dicom_get_tag(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return "";
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return "";
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    const char* result = "";
    if (ds) {
        const DicomTag* t = find_tag_locked(ds, g, e);
        if (t && t->value && !is_binary_vr(t->vr) &&
            is_valid_utf8_no_nul((const unsigned char*)t->value, t->len)) {
            result = pacs_copy_thread_local(t->value);
        }
    }
    pthread_mutex_unlock(&g_pacs_mu);
    return result;
}

/* ---------------- Part 10 Binary I/O ---------------- */

static int write_all_fp(FILE* fp, const void* buf, size_t len) {
    if (len == 0) return 0;
    return fwrite(buf, 1, len, fp) == len ? 0 : -1;
}

static int write_le16(FILE* fp, uint16_t v) {
    uint8_t b[2] = { (uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu) };
    return write_all_fp(fp, b, 2);
}

static int write_le32(FILE* fp, uint32_t v) {
    uint8_t b[4] = {
        (uint8_t)(v & 0xFFu),
        (uint8_t)((v >> 8) & 0xFFu),
        (uint8_t)((v >> 16) & 0xFFu),
        (uint8_t)((v >> 24) & 0xFFu)
    };
    return write_all_fp(fp, b, 4);
}

static int read_le16(FILE* fp, uint16_t* out) {
    uint8_t b[2];
    if (fread(b, 1, 2, fp) != 2) return -1;
    *out = (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
    return 0;
}

static int read_le32(FILE* fp, uint32_t* out) {
    uint8_t b[4];
    if (fread(b, 1, 4, fp) != 4) return -1;
    *out = (uint32_t)b[0] |
           ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
    return 0;
}

static size_t encoded_element_size(const char* vr, size_t raw_len) {
    size_t padded = (raw_len % 2u == 1u) ? raw_len + 1u : raw_len;
    size_t hdr = is_long_vr(vr) ? 12u : 8u;
    return hdr + padded;
}

static int write_dicom_element(FILE* fp, uint16_t g, uint16_t e, const char* vr,
                               const void* data, size_t raw_len) {
    size_t padded = (raw_len % 2u == 1u) ? raw_len + 1u : raw_len;
    if (write_le16(fp, g) != 0 || write_le16(fp, e) != 0 || write_all_fp(fp, vr, 2) != 0) {
        return -1;
    }
    if (is_long_vr(vr)) {
        uint8_t z[2] = {0, 0};
        if (write_all_fp(fp, z, 2) != 0 || write_le32(fp, (uint32_t)padded) != 0) return -1;
    } else {
        if (padded > 65534u || write_le16(fp, (uint16_t)padded) != 0) return -1;
    }
    if (write_all_fp(fp, data, raw_len) != 0) return -1;
    if (padded > raw_len) {
        uint8_t pad = (strcmp(vr, "UI") == 0 || is_binary_vr(vr)) ? 0x00 : 0x20;
        if (write_all_fp(fp, &pad, 1) != 0) return -1;
    }
    return 0;
}

static int cmp_tag_ptr(const void* a, const void* b) {
    const DicomTag* ta = *(const DicomTag* const*)a;
    const DicomTag* tb = *(const DicomTag* const*)b;
    if (ta->group != tb->group) return (ta->group < tb->group) ? -1 : 1;
    if (ta->elem != tb->elem) return (ta->elem < tb->elem) ? -1 : 1;
    return 0;
}

static int init_uid_key_locked(void) {
    const char* env_key = getenv("SALUS_DEID_HMAC_KEY");
    if (env_key && env_key[0] != '\0') {
        Sha256Ctx st;
        sha256_init(&st);
        const char dom[] = "salus-deid-key-v1";
        sha256_update(&st, (const uint8_t*)dom, sizeof(dom) - 1u);
        sha256_update(&st, (const uint8_t*)env_key, strlen(env_key));
        sha256_final(&st, g_uid_key);
        g_uid_key_ready = 1;
        return 0;
    }
    if (g_uid_key_ready) return 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    size_t got = 0;
    while (got < sizeof(g_uid_key)) {
        ssize_t n = read(fd, g_uid_key + got, sizeof(g_uid_key) - got);
        if (n <= 0) {
            close(fd);
            return -1;
        }
        got += (size_t)n;
    }
    close(fd);
    g_uid_key_ready = 1;
    return 0;
}

static void format_hmac_patient_id(const uint8_t key[32], const char* input, char out[32]) {
    uint8_t mac[32];
    hmac_sha256(key, "salus-patient-id", input, mac);
    snprintf(out, 32u, "PAT-%02x%02x%02x%02x%02x%02x%02x%02x",
             (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2], (unsigned)mac[3],
             (unsigned)mac[4], (unsigned)mac[5], (unsigned)mac[6], (unsigned)mac[7]);
}

static void format_hmac_uid(const uint8_t key[32], const char* domain, const char* input,
                            char out[64]) {
    uint8_t mac[32];
    hmac_sha256(key, domain, input, mac);
    uint64_t hi = 0, lo = 0;
    for (int i = 0; i < 8; ++i) {
        hi = (hi << 8) | (uint64_t)mac[i];
        lo = (lo << 8) | (uint64_t)mac[8 + i];
    }
    snprintf(out, 64u, "2.25.%llu%010llu",
             (unsigned long long)(hi % 1000000000000000ULL),
             (unsigned long long)(lo % 10000000000ULL));
}

static void fsync_parent_dir(const char* path) {
    const char* slash = strrchr(path, '/');
    char dir_buf[1024];
    const char* dir_path = ".";
    if (slash) {
        size_t dlen = (slash == path) ? 1u : (size_t)(slash - path);
        if (dlen >= sizeof(dir_buf)) return;
        memcpy(dir_buf, path, dlen);
        dir_buf[dlen] = '\0';
        dir_path = dir_buf;
    }
    int dir_fd = open(dir_path, O_RDONLY | O_DIRECTORY);
    if (dir_fd >= 0) {
        (void)fsync(dir_fd);
        close(dir_fd);
    }
}

int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path) {
    if (!path || path[0] == '\0') return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }

    const char* slash = strrchr(path, '/');
    size_t dir_len = slash ? (size_t)(slash - path + 1) : 0u;
    size_t tmp_cap = dir_len + 32u;
    char* tmp_path = (char*)malloc(tmp_cap);
    if (!tmp_path) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    if (dir_len > 0) {
        memcpy(tmp_path, path, dir_len);
        snprintf(tmp_path + dir_len, tmp_cap - dir_len, ".salus-dcm-XXXXXX");
    } else {
        snprintf(tmp_path, tmp_cap, ".salus-dcm-XXXXXX");
    }
    int fd = mkstemp(tmp_path);
    if (fd < 0) {
        free(tmp_path);
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    (void)fchmod(fd, 0600);
    FILE* fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        unlink(tmp_path);
        free(tmp_path);
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }

    int io_err = 0;
    uint8_t preamble[128];
    memset(preamble, 0, sizeof(preamble));
    if (write_all_fp(fp, preamble, sizeof(preamble)) != 0 || write_all_fp(fp, "DICM", 4) != 0) {
        io_err = 1;
    }

    const uint8_t meta_ver[2] = {0x00, 0x01};
    const char* sop_class = find_tag_value_locked(ds, 0x0008, 0x0016);
    if (!sop_class || sop_class[0] == '\0') sop_class = "1.2.840.10008.5.1.4.1.1.7";
    const char* sop_inst = find_tag_value_locked(ds, 0x0008, 0x0018);
    char gen_sop[64];
    if (!sop_inst || sop_inst[0] == '\0') {
        if (init_uid_key_locked() != 0) {
            io_err = 1;
            sop_inst = "2.25.1";
        } else {
            char seed_buf[64];
            snprintf(seed_buf, sizeof(seed_buf), "%p:%u", (const void*)ds, (unsigned int)ds->gen);
            format_hmac_uid(g_uid_key, "sop-default", seed_buf, gen_sop);
            sop_inst = gen_sop;
        }
    }
    const char* ts_uid = "1.2.840.10008.1.2.1";
    const char* impl_uid = "2.25.3141592653589793238462643383279";

    uint32_t meta_group_len = (uint32_t)(
        encoded_element_size("OB", sizeof(meta_ver)) +
        encoded_element_size("UI", strlen(sop_class)) +
        encoded_element_size("UI", strlen(sop_inst)) +
        encoded_element_size("UI", strlen(ts_uid)) +
        encoded_element_size("UI", strlen(impl_uid))
    );
    uint8_t mgl_bytes[4] = {
        (uint8_t)(meta_group_len & 0xFFu),
        (uint8_t)((meta_group_len >> 8) & 0xFFu),
        (uint8_t)((meta_group_len >> 16) & 0xFFu),
        (uint8_t)((meta_group_len >> 24) & 0xFFu)
    };
    if (!io_err) {
        if (write_dicom_element(fp, 0x0002, 0x0000, "UL", mgl_bytes, 4) != 0 ||
            write_dicom_element(fp, 0x0002, 0x0001, "OB", meta_ver, sizeof(meta_ver)) != 0 ||
            write_dicom_element(fp, 0x0002, 0x0002, "UI", sop_class, strlen(sop_class)) != 0 ||
            write_dicom_element(fp, 0x0002, 0x0003, "UI", sop_inst, strlen(sop_inst)) != 0 ||
            write_dicom_element(fp, 0x0002, 0x0010, "UI", ts_uid, strlen(ts_uid)) != 0 ||
            write_dicom_element(fp, 0x0002, 0x0012, "UI", impl_uid, strlen(impl_uid)) != 0) {
            io_err = 1;
        }
    }

    const DicomTag** sorted = NULL;
    size_t n_data = 0;
    if (!io_err && ds->count > 0) {
        sorted = (const DicomTag**)malloc(ds->count * sizeof(DicomTag*));
        if (!sorted) {
            io_err = 1;
        } else {
            for (size_t i = 0; i < ds->count; ++i) {
                if (ds->tags[i].group != 0x0002) {
                    sorted[n_data++] = &ds->tags[i];
                }
            }
            if (n_data > 1) {
                qsort(sorted, n_data, sizeof(DicomTag*), cmp_tag_ptr);
            }
            for (size_t i = 0; i < n_data; ++i) {
                const DicomTag* t = sorted[i];
                if (write_dicom_element(fp, t->group, t->elem, t->vr, t->value, t->len) != 0) {
                    io_err = 1;
                    break;
                }
            }
            free(sorted);
        }
    }

    if (fflush(fp) != 0) io_err = 1;
    if (!io_err && fsync(fileno(fp)) != 0) io_err = 1;
    if (fclose(fp) != 0) io_err = 1;
    if (io_err || rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        free(tmp_path);
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    fsync_parent_dir(path);
    free(tmp_path);
    pthread_mutex_unlock(&g_pacs_mu);
    return SALUS_PACS_OK;
}

int32_t salus_rt_dicom_read_part10(const char* path) {
    if (!path || path[0] == '\0') return SALUS_PACS_ERR_INVALID;
    FILE* fp = fopen(path, "rb");
    if (!fp) return SALUS_PACS_ERR_IO;

    uint8_t header[132];
    if (fread(header, 1, sizeof(header), fp) != sizeof(header) ||
        memcmp(header + 128, "DICM", 4) != 0) {
        fclose(fp);
        return SALUS_PACS_ERR_BAD_DICM;
    }

    int32_t h = salus_rt_dicom_new();
    if (h < 1) {
        fclose(fp);
        return h;
    }

    int seen_valid_ts = 0;
    int seen_body = 0;
    int have_prev_meta = 0;
    uint16_t prev_meta_e = 0;
    int have_prev_body = 0;
    uint16_t prev_body_g = 0;
    uint16_t prev_body_e = 0;

    while (1) {
        uint8_t gbytes[2];
        size_t gr = fread(gbytes, 1, 2, fp);
        if (gr == 0) break;
        if (gr != 2) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        uint16_t g = (uint16_t)((uint16_t)gbytes[0] | ((uint16_t)gbytes[1] << 8));
        uint16_t e = 0;
        char vr[3] = {0, 0, 0};
        if (read_le16(fp, &e) != 0 || fread(vr, 1, 2, fp) != 2 || !is_valid_vr(vr)) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        /* Reject duplicate or out-of-order (group, elem) tags inside Group 0002 or dataset body. */
        if (g == 0x0002) {
            if (have_prev_meta && e <= prev_meta_e) {
                salus_rt_dicom_free(h);
                fclose(fp);
                return SALUS_PACS_ERR_BAD_DICM;
            }
            have_prev_meta = 1;
            prev_meta_e = e;
        } else {
            if (have_prev_body && (g < prev_body_g || (g == prev_body_g && e <= prev_body_e))) {
                salus_rt_dicom_free(h);
                fclose(fp);
                return SALUS_PACS_ERR_BAD_DICM;
            }
            have_prev_body = 1;
            prev_body_g = g;
            prev_body_e = e;
        }
        if (strcmp(vr, "SQ") == 0) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        uint32_t vlen = 0;
        if (is_long_vr(vr)) {
            uint16_t reserved = 0;
            if (read_le16(fp, &reserved) != 0 || read_le32(fp, &vlen) != 0) {
                salus_rt_dicom_free(h);
                fclose(fp);
                return SALUS_PACS_ERR_BAD_DICM;
            }
        } else {
            uint16_t vlen16 = 0;
            if (read_le16(fp, &vlen16) != 0) {
                salus_rt_dicom_free(h);
                fclose(fp);
                return SALUS_PACS_ERR_BAD_DICM;
            }
            vlen = vlen16;
        }
        if (vlen == 0xFFFFFFFFu || vlen > MAX_TAG_VAL_BYTES) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        char* val = (char*)malloc((size_t)vlen + 1u);
        if (!val) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_IO;
        }
        if (vlen > 0 && fread(val, 1, vlen, fp) != vlen) {
            free(val);
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        val[vlen] = '\0';

        /* Group 0002 must precede dataset body and MUST declare Explicit VR Little Endian TS. */
        if (g == 0x0002) {
            if (seen_body) {
                free(val);
                salus_rt_dicom_free(h);
                fclose(fp);
                return SALUS_PACS_ERR_BAD_DICM;
            }
            if (e == 0x0010) {
                size_t tlen = vlen;
                while (tlen > 0 && (val[tlen - 1] == ' ' || val[tlen - 1] == '\0')) {
                    val[--tlen] = '\0';
                }
                if (strcmp(val, "1.2.840.10008.1.2.1") != 0) {
                    free(val);
                    salus_rt_dicom_free(h);
                    fclose(fp);
                    return SALUS_PACS_ERR_BAD_DICM;
                }
                seen_valid_ts = 1;
            }
            free(val);
            continue;
        }
        if (!seen_valid_ts) {
            free(val);
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        seen_body = 1;

        size_t store_len = vlen;
        if (!is_binary_vr(vr)) {
            while (store_len > 0 && (val[store_len - 1] == ' ' || val[store_len - 1] == '\0')) {
                val[--store_len] = '\0';
            }
        }
        char tag_hex[9];
        snprintf(tag_hex, sizeof(tag_hex), "%04X%04X", (unsigned int)g, (unsigned int)e);
        pthread_mutex_lock(&g_pacs_mu);
        DicomDataset* ds = get_ds_locked(h);
        int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, vr, val, store_len) : SALUS_PACS_ERR_NOT_FOUND;
        pthread_mutex_unlock(&g_pacs_mu);
        free(val);
        if (rc != SALUS_PACS_OK) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return rc;
        }
    }

    fclose(fp);
    if (!seen_valid_ts) {
        salus_rt_dicom_free(h);
        return SALUS_PACS_ERR_BAD_DICM;
    }
    return h;
}

/* ---------------- Allow-List PS3.15 Basic Profile De-identification ---------------- */

static int has_ctl_or_nul(const char* s, size_t len) {
    if (!s && len > 0u) return 1;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == 0x7Fu) return 1;
    }
    return 0;
}

static int vr_eq(const char* a, const char* b) {
    return a && b && a[0] == b[0] && a[1] == b[1] && a[2] == '\0';
}

static int is_safe_technical_tag(const DicomTag* t) {
    if (!t) return 0;
    const uint16_t g = t->group;
    const uint16_t e = t->elem;
    const char* vr = t->vr;
    if (strcmp(vr, "UN") == 0 || strcmp(vr, "SQ") == 0) return 0;
    if ((g & 1u) != 0u) return 0; /* private */
    if ((g & 0xFF00u) == 0x5000u || (g & 0xFF00u) == 0x6000u) return 0; /* curves / overlays */
    if (g == 0x7FE0 && e == 0x0010) {
        return vr_eq(vr, "OB") || vr_eq(vr, "OW");
    }
    const char* req_vr = NULL;
    const char* alt_vr = NULL;
    size_t max_len = 64u;
    if (g == 0x0008) {
        if (e == 0x0005 || e == 0x0008 || e == 0x0060 || e == 0x0064) {
            req_vr = "CS";
            max_len = (e == 0x0008 || e == 0x0005) ? 64u : 16u;
        } else if (e == 0x0016) {
            req_vr = "UI";
            max_len = 64u;
        }
    } else if (g == 0x0012) {
        if (e == 0x0062) { req_vr = "CS"; max_len = 16u; }
        else if (e == 0x0063) { req_vr = "LO"; max_len = 64u; }
    } else if (g == 0x0018) {
        if (e == 0x0015) { req_vr = "CS"; max_len = 16u; }
        else if (e == 0x0050 || e == 0x0060 || e == 0x0088) { req_vr = "DS"; max_len = 32u; }
    } else if (g == 0x0020) {
        if (e == 0x0011 || e == 0x0013) { req_vr = "IS"; max_len = 16u; }
        else if (e == 0x0032 || e == 0x0037 || e == 0x1041) { req_vr = "DS"; max_len = 128u; }
    } else if (g == 0x0028) {
        if (e == 0x0002 || e == 0x0006 || e == 0x0010 || e == 0x0011 ||
            e == 0x0100 || e == 0x0101 || e == 0x0102 || e == 0x0103) {
            if (vr_eq(vr, "US") && t->len == 2u) return 1;
            if (vr_eq(vr, "IS") && t->len <= 12u && !has_ctl_or_nul(t->value, t->len)) return 1;
            return 0;
        } else if (e == 0x0004 || e == 0x0301) {
            req_vr = "CS"; max_len = 16u;
        } else if (e == 0x0008) {
            req_vr = "IS"; max_len = 12u;
        } else if (e == 0x0030 || e == 0x1050 || e == 0x1051 || e == 0x1052 || e == 0x1053) {
            req_vr = "DS"; max_len = 32u;
        } else if (e == 0x1054) {
            req_vr = "LO"; alt_vr = "CS"; max_len = 64u;
        }
    }
    if (!req_vr) return 0;
    if (!vr_eq(vr, req_vr) && (!alt_vr || !vr_eq(vr, alt_vr))) return 0;
    if (t->len > max_len || has_ctl_or_nul(t->value, t->len)) return 0;
    return 1;
}

static int is_strict_no_cs(const char* raw, size_t len) {
    if (!raw) return 0;
    size_t a = 0;
    while (a < len && (raw[a] == ' ' || raw[a] == '\t' || raw[a] == '\r' || raw[a] == '\n')) ++a;
    size_t b = len;
    while (b > a && (raw[b - 1] == ' ' || raw[b - 1] == '\t' || raw[b - 1] == '\r' || raw[b - 1] == '\n' || raw[b - 1] == '\0')) --b;
    return (b - a == 2u) && (raw[a] == 'N' || raw[a] == 'n') && (raw[a + 1] == 'O' || raw[a + 1] == 'o');
}

static const char* uid_remap_domain(uint16_t g, uint16_t e) {
    if (g == 0x0020 && e == 0x000D) return "salus-study-uid";
    if (g == 0x0020 && e == 0x000E) return "salus-series-uid";
    if (g == 0x0008 && e == 0x0018) return "salus-sop-uid";
    if (g == 0x0020 && e == 0x0052) return "salus-for-uid";
    if (g == 0x0008 && e == 0x0014) return "salus-creator-uid";
    if (g == 0x0020 && e == 0x0200) return "salus-sync-for-uid";
    if (g == 0x0008 && e == 0x3010) return "salus-irrad-uid";
    if (g == 0x0028 && e == 0x1199) return "salus-pal-uid";
    if (g == 0x0028 && e == 0x1214) return "salus-lpal-uid";
    return NULL;
}

int32_t salus_rt_dicom_deidentify_ps315(int32_t handle) {
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    /* Fail closed on any Sequence (SQ), and require explicit Burned-In Annotation (0028,0301 == "NO"). */
    int saw_burned_no = 0;
    for (size_t i = 0; i < ds->count; ++i) {
        if (strcmp(ds->tags[i].vr, "SQ") == 0) {
            pthread_mutex_unlock(&g_pacs_mu);
            return SALUS_PACS_ERR_INVALID;
        }
        if (ds->tags[i].group == 0x0028 && ds->tags[i].elem == 0x0301) {
            if (!vr_eq(ds->tags[i].vr, "CS") || !is_strict_no_cs(ds->tags[i].value, ds->tags[i].len)) {
                pthread_mutex_unlock(&g_pacs_mu);
                return SALUS_PACS_ERR_INVALID;
            }
            saw_burned_no = 1;
        }
    }
    if (!saw_burned_no) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }

    /* Phase 1: build a brand-new allow-listed tag array without mutating `ds` until all allocations succeed.
     * On any failure, free only the staging array so `ds` remains intact with zero double-free risk. */
    if (init_uid_key_locked() != 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    DicomDataset staged;
    memset(&staged, 0, sizeof(staged));
    int32_t rc = SALUS_PACS_OK;
    for (size_t i = 0; i < ds->count && rc == SALUS_PACS_OK; ++i) {
        const DicomTag* t = &ds->tags[i];
        if (t->group == 0x0010 && t->elem == 0x0010) {
            rc = set_tag_locked(&staged, t->tag_hex, "PN", "ANONYMIZED");
        } else if (t->group == 0x0010 && t->elem == 0x0020) {
            if (t->value && t->value[0] != '\0') {
                char anon_pat[32];
                format_hmac_patient_id(g_uid_key, t->value, anon_pat);
                rc = set_tag_locked(&staged, t->tag_hex, "LO", anon_pat);
            } else {
                rc = set_tag_locked(&staged, t->tag_hex, "LO", "ANON-ID");
            }
        } else if (uid_remap_domain(t->group, t->elem) != NULL && strcmp(t->vr, "UI") == 0) {
            if (t->value && t->value[0] != '\0') {
                char new_uid[64];
                format_hmac_uid(g_uid_key, uid_remap_domain(t->group, t->elem), t->value, new_uid);
                rc = set_tag_locked(&staged, t->tag_hex, t->vr, new_uid);
            }
        } else if (is_safe_technical_tag(t)) {
            rc = set_tag_bytes_locked(&staged, t->tag_hex, t->vr, t->value, t->len);
        }
    }
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(&staged, "00120062", "CS", "YES");
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(&staged, "00120063", "LO", "PS3.15-Basic-Profile");
    if (rc != SALUS_PACS_OK) {
        free_dataset_tags_locked(&staged);
        pthread_mutex_unlock(&g_pacs_mu);
        return rc;
    }

    /* Phase 2: commit staged dataset atomically. */
    free_dataset_tags_locked(ds);
    ds->tags = staged.tags;
    ds->count = staged.count;
    ds->cap = staged.cap;
    pthread_mutex_unlock(&g_pacs_mu);
    return SALUS_PACS_OK;
}

int32_t salus_rt_dicom_free(int32_t handle) {
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    uint32_t prev_gen = ds->gen;
    free_dataset_tags_locked(ds);
    memset(ds, 0, sizeof(*ds));
    ds->gen = prev_gen;
    pthread_mutex_unlock(&g_pacs_mu);
    return SALUS_PACS_OK;
}

/* ---------------- HL7 ORM^O01 -> MWL Bridge ---------------- */

static int has_invalid_dicom_str_chars(const char* s) {
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if (*p == '\\' || *p < 0x20u || *p == 0x7Fu) return 1;
    }
    return 0;
}

static int is_valid_cs_str(const char* s) {
    size_t n = strlen(s);
    if (n > 16u) return 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '_';
        if (!ok) return 0;
    }
    return 1;
}

/* Returns 0 on success, -1 if field exceeded out_cap (no silent truncation). */
static int extract_hl7_field(const char* seg, int field_idx, int first_component_only, int stop_at_rep,
                             char field_sep, char comp_sep, char rep_sep, char esc_char, char sub_sep,
                             char* out, size_t out_cap) {
    out[0] = '\0';
    int cur = 0;
    const char* p = seg;
    while (*p && *p != '\r' && *p != '\n') {
        if (cur == field_idx) {
            size_t out_len = 0;
            while (*p && *p != field_sep && *p != '\r' && *p != '\n') {
                if (stop_at_rep && *p == rep_sep) break;
                if (first_component_only && (*p == comp_sep || *p == rep_sep)) break;
                if (out_len + 1 >= out_cap) {
                    out[0] = '\0';
                    return -1;
                }
                if (*p == esc_char && p[1] && p[2] == esc_char) {
                    char decoded = 0;
                    if (p[1] == 'F') decoded = field_sep;
                    else if (p[1] == 'S') decoded = comp_sep;
                    else if (p[1] == 'R') decoded = rep_sep;
                    else if (p[1] == 'E') decoded = esc_char;
                    else if (p[1] == 'T') decoded = sub_sep;
                    if (decoded != 0) {
                        out[out_len++] = decoded;
                        p += 3;
                        continue;
                    }
                }
                out[out_len++] = *p++;
            }
            out[out_len] = '\0';
            return 0;
        }
        if (*p == field_sep) cur++;
        p++;
    }
    return 0;
}

/* Split raw HL7 XPN field on comp_sep BEFORE unescaping each component,
 * reject any unescaped component containing '^' (fail-closed against DICOM PN
 * component shifting or >5-component injection), and map XPN(1..5) to
 * DICOM PS3.5 PN(Family^Given^Middle^Prefix^Suffix). */
static int extract_hl7_xpn_to_pn(const char* seg, int field_idx,
                                 char field_sep, char comp_sep, char rep_sep,
                                 char esc_char, char sub_sep,
                                 char* out, size_t out_cap) {
    out[0] = '\0';
    int cur = 0;
    const char* p = seg;
    while (*p && *p != '\r' && *p != '\n' && cur < field_idx) {
        if (*p == field_sep) cur++;
        p++;
    }
    if (cur != field_idx) return 0;

    char comps[5][128];
    size_t comp_lens[5] = {0, 0, 0, 0, 0};
    for (int i = 0; i < 5; ++i) comps[i][0] = '\0';

    int comp_idx = 0;
    while (*p && *p != field_sep && *p != rep_sep && *p != '\r' && *p != '\n') {
        if (*p == comp_sep) {
            comp_idx++;
            p++;
            continue;
        }
        char decoded = 0;
        size_t step = 1;
        if (*p == esc_char && p[1] && p[2] == esc_char) {
            if (p[1] == 'F') decoded = field_sep;
            else if (p[1] == 'S') decoded = comp_sep;
            else if (p[1] == 'R') decoded = rep_sep;
            else if (p[1] == 'E') decoded = esc_char;
            else if (p[1] == 'T') decoded = sub_sep;
            if (decoded != 0) step = 3;
        }
        char ch = (decoded != 0) ? decoded : *p;
        if (comp_idx < 5) {
            if (ch == '^' || ch == '=') return -1;
            if (comp_lens[comp_idx] + 1 >= sizeof(comps[comp_idx])) return -1;
            comps[comp_idx][comp_lens[comp_idx]++] = ch;
            comps[comp_idx][comp_lens[comp_idx]] = '\0';
        }
        p += step;
    }

    const int order[5] = {0, 1, 2, 4, 3}; /* Family, Given, Middle, Prefix, Suffix */
    int last = 5;
    while (last > 0 && comp_lens[order[last - 1]] == 0) --last;
    size_t out_len = 0;
    for (int idx = 0; idx < last; ++idx) {
        if (idx > 0) {
            if (out_len + 1 >= out_cap) return -1;
            out[out_len++] = '^';
        }
        size_t clen = comp_lens[order[idx]];
        if (out_len + clen >= out_cap) return -1;
        if (clen > 0) memcpy(out + out_len, comps[order[idx]], clen);
        out_len += clen;
    }
    out[out_len] = '\0';
    return 0;
}

static const char* find_hl7_segment_from(const char* start, const char* prefix) {
    if (!start || !prefix) return NULL;
    const size_t plen = strlen(prefix);
    const char* p = start;
    while (*p) {
        if (strncmp(p, prefix, plen) == 0) return p;
        while (*p && *p != '\r' && *p != '\n') ++p;
        while (*p == '\r' || *p == '\n') ++p;
    }
    return NULL;
}

static const char* next_hl7_line(const char* seg) {
    const char* p = seg;
    while (*p && *p != '\r' && *p != '\n') ++p;
    while (*p == '\r' || *p == '\n') ++p;
    return p;
}

static void trim_ws(char* s) {
    if (!s) return;
    size_t len = strlen(s);
    size_t a = 0;
    while (a < len && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = len;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    if (a > 0 && b > a) memmove(s, s + a, b - a);
    s[b - a] = '\0';
}

static int is_msh2_sep_char(unsigned char c, unsigned char fsep) {
    if (c < 33u || c > 126u || c == fsep) return 0;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return 0;
    return 1;
}

static int is_active_orc1(const char* ctrl) {
    static const char* const kAllowed[] = {
        "NW", "XO", "SC", "RE", "RO", "RL", "RU", "PA", "CH"
    };
    for (size_t i = 0; i < sizeof(kAllowed) / sizeof(kAllowed[0]); ++i) {
        if (strcmp(ctrl, kAllowed[i]) == 0) return 1;
    }
    return 0;
}

static int is_active_orc5(const char* status) {
    if (status[0] == '\0') return 1;
    static const char* const kAllowed[] = {"IP", "SC", "CM", "A"};
    for (size_t i = 0; i < sizeof(kAllowed) / sizeof(kAllowed[0]); ++i) {
        if (strcmp(status, kAllowed[i]) == 0) return 1;
    }
    return 0;
}

int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle) {
    if (!hl7_orm || strncmp(hl7_orm, "MSH", 3) != 0 || strlen(hl7_orm) < 9u) {
        return SALUS_PACS_ERR_INVALID;
    }
    const char* msh = hl7_orm;
    char field_sep = msh[3];
    if (field_sep != '|') return SALUS_PACS_ERR_INVALID;
    for (int i = 4; i < 8; ++i) {
        if (!is_msh2_sep_char((unsigned char)msh[i], (unsigned char)field_sep)) {
            return SALUS_PACS_ERR_INVALID;
        }
        for (int j = 4; j < i; ++j) {
            if (msh[i] == msh[j]) return SALUS_PACS_ERR_INVALID;
        }
    }
    if (msh[8] != field_sep) return SALUS_PACS_ERR_INVALID;
    char comp_sep = msh[4];
    char rep_sep = msh[5];
    char esc_char = msh[6];
    char sub_sep = msh[7];

    char msg_type[32];
    if (extract_hl7_field(msh, 8, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                          msg_type, sizeof(msg_type)) != 0 ||
        (strcmp(msg_type, "ORM") != 0 && strcmp(msg_type, "OMG") != 0)) {
        return SALUS_PACS_ERR_INVALID;
    }

    /* Inspect MSH-18 (Character Set): map known charsets, reject unknown ones, and
     * fail closed on non-ASCII bytes under non-UTF-8 charsets to prevent mojibake (N9-L4). */
    char msh18[64];
    const char* dicom_charset = "ISO_IR 192";
    int require_ascii = 0;
    if (extract_hl7_field(msh, 17, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                          msh18, sizeof(msh18)) != 0) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (msh18[0] != '\0') {
        if (strcmp(msh18, "UNICODE UTF-8") == 0 || strcmp(msh18, "UTF-8") == 0 ||
            strcmp(msh18, "ISO_IR 192") == 0) {
            dicom_charset = "ISO_IR 192";
        } else if (strcmp(msh18, "ASCII") == 0) {
            dicom_charset = "ISO_IR 192";
            require_ascii = 1;
        } else if (strcmp(msh18, "ISO 2022 IR 149") == 0 || strcmp(msh18, "EUC-KR") == 0 ||
                   strcmp(msh18, "KS X 1001") == 0) {
            dicom_charset = "ISO 2022 IR 149";
            require_ascii = 1;
        } else if (strcmp(msh18, "8859/1") == 0 || strcmp(msh18, "ISO-8859-1") == 0) {
            dicom_charset = "ISO_IR 100";
            require_ascii = 1;
        } else {
            return SALUS_PACS_ERR_CHARSET;
        }
    }

    /* Inspect EVERY ORC segment: enforce strict allowlist of active schedulable order codes. */
    char orc_prefix[5] = {'O', 'R', 'C', field_sep, '\0'};
    const char* scan = hl7_orm;
    while (1) {
        const char* orc = find_hl7_segment_from(scan, orc_prefix);
        if (!orc) break;
        char order_ctrl[16];
        if (extract_hl7_field(orc, 1, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                              order_ctrl, sizeof(order_ctrl)) != 0) {
            return SALUS_PACS_ERR_INVALID;
        }
        trim_ws(order_ctrl);
        if (!is_active_orc1(order_ctrl)) {
            return SALUS_PACS_ERR_INVALID;
        }
        char order_status[16];
        if (extract_hl7_field(orc, 5, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                              order_status, sizeof(order_status)) != 0) {
            return SALUS_PACS_ERR_INVALID;
        }
        trim_ws(order_status);
        if (!is_active_orc5(order_status)) {
            return SALUS_PACS_ERR_INVALID;
        }
        scan = next_hl7_line(orc);
    }

    char pid_prefix[5] = {'P', 'I', 'D', field_sep, '\0'};
    char obr_prefix[5] = {'O', 'B', 'R', field_sep, '\0'};
    const char* pid = find_hl7_segment_from(hl7_orm, pid_prefix);
    const char* obr = find_hl7_segment_from(hl7_orm, obr_prefix);
    if (!pid || !obr) return SALUS_PACS_ERR_INVALID;
    /* Fail closed on multi-patient / multi-order batch messages (>1 PID or >1 OBR segment). */
    if (find_hl7_segment_from(next_hl7_line(pid), pid_prefix) != NULL ||
        find_hl7_segment_from(next_hl7_line(obr), obr_prefix) != NULL) {
        return SALUS_PACS_ERR_INVALID;
    }

    char pat_id[128], pat_name[128], accession[64], modality[32], proc_desc[128];
    if (extract_hl7_field(pid, 3, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, pat_id, sizeof(pat_id)) != 0 ||
        extract_hl7_xpn_to_pn(pid, 5, field_sep, comp_sep, rep_sep, esc_char, sub_sep, pat_name, sizeof(pat_name)) != 0 ||
        extract_hl7_field(obr, 3, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, accession, sizeof(accession)) != 0 ||
        extract_hl7_field(obr, 24, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, modality, sizeof(modality)) != 0 ||
        extract_hl7_field(obr, 4, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, proc_desc, sizeof(proc_desc)) != 0) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (pat_id[0] == '\0' || pat_name[0] == '\0' || accession[0] == '\0') {
        return SALUS_PACS_ERR_INVALID;
    }
    /* Enforce DICOM VR length & character constraints (no backslash VM injection / control chars). */
    if (strlen(pat_id) > 64u || strlen(pat_name) > 64u || strlen(accession) > 16u || strlen(proc_desc) > 64u) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (has_invalid_dicom_str_chars(pat_id) || has_invalid_dicom_str_chars(pat_name) ||
        has_invalid_dicom_str_chars(accession) || has_invalid_dicom_str_chars(proc_desc)) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (require_ascii) {
        if (has_non_ascii_bytes(pat_id) || has_non_ascii_bytes(pat_name) ||
            has_non_ascii_bytes(accession) || has_non_ascii_bytes(proc_desc)) {
            return SALUS_PACS_ERR_CHARSET;
        }
    } else {
        if (!is_valid_utf8_no_nul((const unsigned char*)pat_id, strlen(pat_id)) ||
            !is_valid_utf8_no_nul((const unsigned char*)pat_name, strlen(pat_name)) ||
            !is_valid_utf8_no_nul((const unsigned char*)accession, strlen(accession)) ||
            !is_valid_utf8_no_nul((const unsigned char*)proc_desc, strlen(proc_desc))) {
            return SALUS_PACS_ERR_CHARSET;
        }
    }
    if (modality[0] != '\0' && !is_valid_cs_str(modality)) {
        return SALUS_PACS_ERR_INVALID;
    }

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(dst_dicom_handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    int32_t rc = SALUS_PACS_OK;
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00080005", "CS", dicom_charset);
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00100020", "LO", pat_id);
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00100010", "PN", pat_name);
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00080050", "SH", accession);
    if (rc == SALUS_PACS_OK && modality[0] != '\0') rc = set_tag_locked(ds, "00080060", "CS", modality);
    if (rc == SALUS_PACS_OK && proc_desc[0] != '\0') rc = set_tag_locked(ds, "00400007", "LO", proc_desc);
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

/* DIMSE network endpoints are intentionally unimplemented in the standalone C shim;
 * use --backend kcenon (kcenon/pacs_system) for live C-ECHO/C-STORE/C-FIND networking. */
int32_t salus_rt_dimse_echo_scp_start(const char* ae_title, int32_t port) {
    (void)ae_title;
    (void)port;
    return SALUS_PACS_ERR_IO;
}

int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle) {
    (void)server_handle;
    return SALUS_PACS_ERR_INVALID;
}

int32_t salus_rt_dimse_c_echo(const char* host, int32_t port,
                              const char* calling_ae, const char* called_ae,
                              int32_t timeout_ms) {
    (void)host;
    (void)port;
    (void)calling_ae;
    (void)called_ae;
    (void)timeout_ms;
    return SALUS_PACS_ERR_IO;
}
