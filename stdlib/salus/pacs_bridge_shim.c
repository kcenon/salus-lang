/* Standalone C99 DICOM Part 10, PS3.15 Basic Profile de-identification, and
 * HL7 ORM^O01 -> MWL bridge implementation of runtime/abi/salus_rt_pacs.h.
 *
 * Implements real DICOM Part 10 Explicit VR Little Endian encoding/decoding:
 *   - 128-byte zero preamble + "DICM" magic
 *   - Group 0002 File Meta Information (0002,0000 Group Length .. 0002,0012)
 *   - Transfer Syntax UID (0002,0010) validation on read (Explicit VR Little Endian)
 *   - Both 2-byte length VRs and 4-byte length VRs (OB/OD/OF/OL/OV/OW/SQ/SV/UC/UN/UR/UT/UV)
 *   - Lossless raw-byte preservation for binary VRs (no strlen truncation or padding strip)
 *   - Ascending (group, element) tag ordering and mkstemp + fsync + 0600 atomic writes
 *   - Fail-closed PS3.15 Basic Profile de-identification with CSPRNG-keyed UID remapping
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

#define MAX_DATASETS 32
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

static int is_valid_vr(const char* vr) {
    return vr && vr[0] >= 'A' && vr[0] <= 'Z' && vr[1] >= 'A' && vr[1] <= 'Z' && vr[2] == '\0';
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
    if (!value) return SALUS_PACS_ERR_INVALID;
    return set_tag_bytes_locked(ds, tag_hex, vr, value, strlen(value));
}

static const char* find_tag_value_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    for (size_t i = 0; i < ds->count; ++i) {
        if (ds->tags[i].group == g && ds->tags[i].elem == e) {
            return ds->tags[i].value ? ds->tags[i].value : "";
        }
    }
    return NULL;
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
        const char* found = find_tag_value_locked(ds, g, e);
        if (found) result = pacs_copy_thread_local(found);
    }
    pthread_mutex_unlock(&g_pacs_mu);
    return result;
}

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

static uint64_t keyed_hash64(const uint8_t key[32], const char* domain, const char* input) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < 32; ++i) {
        h ^= (uint64_t)key[i];
        h *= 1099511628211ULL;
    }
    for (const char* p = domain; *p; ++p) {
        h ^= (uint64_t)(unsigned char)(*p);
        h *= 1099511628211ULL;
    }
    h ^= 0xFFULL;
    h *= 1099511628211ULL;
    for (const char* p = input; *p; ++p) {
        h ^= (uint64_t)(unsigned char)(*p);
        h *= 1099511628211ULL;
    }
    for (size_t i = 0; i < 32; ++i) {
        h ^= (uint64_t)key[31u - i];
        h *= 1099511628211ULL;
    }
    return h;
}

int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path) {
    if (!path || path[0] == '\0') return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }

    /* Build unpredictable sibling mkstemp template in target directory. */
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
    /* 128-byte zero preamble + "DICM" magic (DICOM PS3.10 Section 7.1). */
    uint8_t preamble[128];
    memset(preamble, 0, sizeof(preamble));
    if (write_all_fp(fp, preamble, sizeof(preamble)) != 0 || write_all_fp(fp, "DICM", 4) != 0) {
        io_err = 1;
    }

    /* Group 0002 File Meta Information (Explicit VR Little Endian). */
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
            uint64_t h1 = keyed_hash64(g_uid_key, "sop-default-1", seed_buf);
            uint64_t h2 = keyed_hash64(g_uid_key, "sop-default-2", seed_buf);
            snprintf(gen_sop, sizeof(gen_sop), "2.25.%llu%010llu",
                     (unsigned long long)(h1 % 1000000000000ULL),
                     (unsigned long long)(h2 % 10000000000ULL));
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

    /* Sort dataset tags in ascending (group, element) order (PS3.5 Section 7.1). */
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

    while (1) {
        uint16_t g = 0, e = 0;
        char vr[3] = {0, 0, 0};
        if (read_le16(fp, &g) != 0) break;
        if (read_le16(fp, &e) != 0 || fread(vr, 1, 2, fp) != 2 || !is_valid_vr(vr)) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        /* Sequence (SQ) elements are not supported by the flat standalone tag table: fail closed. */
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
        /* Group 0002 is File Meta Information; validate Transfer Syntax UID (0002,0010). */
        if (g == 0x0002) {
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
            }
            free(val);
            continue;
        }
        size_t store_len = vlen;
        /* Strip trailing DICOM padding ONLY for non-binary (string) VRs. */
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
    return h;
}

static int32_t scrub_tag_locked(DicomDataset* ds, uint16_t g, uint16_t e, const char* replacement) {
    for (size_t i = 0; i < ds->count; ++i) {
        if (ds->tags[i].group == g && ds->tags[i].elem == e) {
            size_t rlen = strlen(replacement);
            char* dup = (char*)malloc(rlen + 1u);
            if (!dup) return SALUS_PACS_ERR_IO;
            memcpy(dup, replacement, rlen + 1u);
            free(ds->tags[i].value);
            ds->tags[i].value = dup;
            ds->tags[i].len = rlen;
            return SALUS_PACS_OK;
        }
    }
    return SALUS_PACS_OK;
}

static int32_t remap_uid_tag_locked(DicomDataset* ds, uint16_t g, uint16_t e, const char* domain) {
    const char* orig = find_tag_value_locked(ds, g, e);
    if (!orig || orig[0] == '\0') return SALUS_PACS_OK;
    if (init_uid_key_locked() != 0) return SALUS_PACS_ERR_IO;
    uint64_t h1 = keyed_hash64(g_uid_key, domain, orig);
    uint64_t h2 = keyed_hash64(g_uid_key, orig, domain);
    char new_uid[64];
    snprintf(new_uid, sizeof(new_uid), "2.25.%llu%010llu",
             (unsigned long long)(h1 % 1000000000000ULL),
             (unsigned long long)(h2 % 10000000000ULL));
    return scrub_tag_locked(ds, g, e, new_uid);
}

static void strip_private_and_overlay_tags_locked(DicomDataset* ds) {
    size_t write_idx = 0;
    for (size_t i = 0; i < ds->count; ++i) {
        uint16_t grp = ds->tags[i].group;
        int is_private = (grp & 1u) != 0u;
        int is_overlay = (grp & 0xFF00u) == 0x6000u;
        if (is_private || is_overlay) {
            free(ds->tags[i].value);
            continue;
        }
        if (write_idx != i) {
            ds->tags[write_idx] = ds->tags[i];
        }
        ++write_idx;
    }
    ds->count = write_idx;
}

int32_t salus_rt_dicom_deidentify_ps315(int32_t handle) {
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    /* Fail closed if any un-deidentifiable Sequence (SQ) tags are present. */
    for (size_t i = 0; i < ds->count; ++i) {
        if (strcmp(ds->tags[i].vr, "SQ") == 0) {
            pthread_mutex_unlock(&g_pacs_mu);
            return SALUS_PACS_ERR_INVALID;
        }
    }

    int32_t rc = SALUS_PACS_OK;
    /* Patient & clinical identity tags (PS3.15 Table E.1-1 Basic Profile). */
    static const struct { uint16_t g; uint16_t e; const char* rep; } scrub_table[] = {
        {0x0010, 0x0010, "ANONYMIZED"}, /* PatientName */
        {0x0010, 0x0020, "ANON-ID"},    /* PatientID */
        {0x0010, 0x0030, ""},           /* PatientBirthDate */
        {0x0010, 0x0032, ""},           /* PatientBirthTime */
        {0x0010, 0x0040, ""},           /* PatientSex */
        {0x0010, 0x1000, ""},           /* OtherPatientIDs */
        {0x0010, 0x1001, ""},           /* OtherPatientNames */
        {0x0010, 0x1010, ""},           /* PatientAge */
        {0x0010, 0x1040, ""},           /* PatientAddress */
        {0x0010, 0x2154, ""},           /* PatientTelephoneNumbers */
        {0x0010, 0x4000, ""},           /* PatientComments */
        {0x0008, 0x0012, ""},           /* InstanceCreationDate */
        {0x0008, 0x0013, ""},           /* InstanceCreationTime */
        {0x0008, 0x0020, ""},           /* StudyDate */
        {0x0008, 0x0021, ""},           /* SeriesDate */
        {0x0008, 0x0022, ""},           /* AcquisitionDate */
        {0x0008, 0x0023, ""},           /* ContentDate */
        {0x0008, 0x002A, ""},           /* AcquisitionDateTime */
        {0x0008, 0x0030, ""},           /* StudyTime */
        {0x0008, 0x0031, ""},           /* SeriesTime */
        {0x0008, 0x0032, ""},           /* AcquisitionTime */
        {0x0008, 0x0033, ""},           /* ContentTime */
        {0x0008, 0x0050, ""},           /* AccessionNumber */
        {0x0008, 0x0080, ""},           /* InstitutionName */
        {0x0008, 0x0081, ""},           /* InstitutionAddress */
        {0x0008, 0x0090, ""},           /* ReferringPhysicianName */
        {0x0008, 0x1010, ""},           /* StationName */
        {0x0008, 0x1030, ""},           /* StudyDescription */
        {0x0008, 0x103E, ""},           /* SeriesDescription */
        {0x0008, 0x1048, ""},           /* PhysiciansOfRecord */
        {0x0008, 0x1050, ""},           /* PerformingPhysicianName */
        {0x0008, 0x1070, ""},           /* OperatorsName */
        {0x0018, 0x1000, ""},           /* DeviceSerialNumber */
        {0x0020, 0x0010, ""},           /* StudyID */
        {0x0020, 0x4000, ""},           /* ImageComments */
    };
    for (size_t i = 0; i < sizeof(scrub_table) / sizeof(scrub_table[0]); ++i) {
        rc = scrub_tag_locked(ds, scrub_table[i].g, scrub_table[i].e, scrub_table[i].rep);
        if (rc != SALUS_PACS_OK) {
            pthread_mutex_unlock(&g_pacs_mu);
            return rc;
        }
    }

    /* Keyed CSPRNG remapping of Study/Series/SOP/FrameOfReference UIDs. */
    if (rc == SALUS_PACS_OK) rc = remap_uid_tag_locked(ds, 0x0020, 0x000D, "salus-study-uid");
    if (rc == SALUS_PACS_OK) rc = remap_uid_tag_locked(ds, 0x0020, 0x000E, "salus-series-uid");
    if (rc == SALUS_PACS_OK) rc = remap_uid_tag_locked(ds, 0x0008, 0x0018, "salus-sop-uid");
    if (rc == SALUS_PACS_OK) rc = remap_uid_tag_locked(ds, 0x0020, 0x0052, "salus-for-uid");
    if (rc != SALUS_PACS_OK) {
        pthread_mutex_unlock(&g_pacs_mu);
        return rc;
    }

    strip_private_and_overlay_tags_locked(ds);

    rc = set_tag_locked(ds, "00120062", "CS", "YES");
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00120063", "LO", "PS3.15-Basic-Profile");
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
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

/* Returns 0 on success, -1 if field exceeded out_cap (no silent truncation). */
static int extract_hl7_field(const char* seg, int field_idx, int first_component_only,
                             char field_sep, char comp_sep, char rep_sep, char esc_char, char sub_sep,
                             char* out, size_t out_cap) {
    out[0] = '\0';
    int cur = 0;
    const char* p = seg;
    while (*p && *p != '\r' && *p != '\n') {
        if (cur == field_idx) {
            size_t out_len = 0;
            while (*p && *p != field_sep && *p != '\r' && *p != '\n') {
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

int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle) {
    const char* msh = find_hl7_segment_from(hl7_orm, "MSH");
    if (!hl7_orm || !msh || msh[3] == '\0' || msh[3] == '\r' || msh[3] == '\n') {
        return SALUS_PACS_ERR_INVALID;
    }
    char field_sep = msh[3];
    char comp_sep = '^', rep_sep = '~', esc_char = '\\', sub_sep = '&';
    if (msh[4] && msh[4] != field_sep && msh[4] != '\r' && msh[4] != '\n') {
        comp_sep = msh[4];
        if (msh[5] && msh[5] != field_sep && msh[5] != '\r' && msh[5] != '\n') {
            rep_sep = msh[5];
            if (msh[6] && msh[6] != field_sep && msh[6] != '\r' && msh[6] != '\n') {
                esc_char = msh[6];
                if (msh[7] && msh[7] != field_sep && msh[7] != '\r' && msh[7] != '\n') {
                    sub_sep = msh[7];
                }
            }
        }
    }

    char msg_type[32];
    if (extract_hl7_field(msh, 8, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                          msg_type, sizeof(msg_type)) != 0 ||
        (strcmp(msg_type, "ORM") != 0 && strcmp(msg_type, "OMG") != 0)) {
        return SALUS_PACS_ERR_INVALID;
    }

    /* Inspect MSH-18 (Character Set, field index 17 after MSH) to preserve charset. */
    char msh18[64];
    const char* dicom_charset = "ISO_IR 192";
    if (extract_hl7_field(msh, 17, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                          msh18, sizeof(msh18)) == 0 && msh18[0] != '\0') {
        if (strcmp(msh18, "ISO 2022 IR 149") == 0 || strcmp(msh18, "EUC-KR") == 0 ||
            strcmp(msh18, "KS X 1001") == 0) {
            dicom_charset = "ISO 2022 IR 149";
        } else if (strcmp(msh18, "8859/1") == 0 || strcmp(msh18, "ISO-8859-1") == 0) {
            dicom_charset = "ISO_IR 100";
        }
    }

    /* Inspect EVERY ORC segment: reject cancelled, discontinued, or held orders. */
    char orc_prefix[5] = {'O', 'R', 'C', field_sep, '\0'};
    const char* scan = hl7_orm;
    while (1) {
        const char* orc = find_hl7_segment_from(scan, orc_prefix);
        if (!orc) break;
        char order_ctrl[16];
        if (extract_hl7_field(orc, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                              order_ctrl, sizeof(order_ctrl)) != 0) {
            return SALUS_PACS_ERR_INVALID;
        }
        if (strcmp(order_ctrl, "CA") == 0 || strcmp(order_ctrl, "OC") == 0 ||
            strcmp(order_ctrl, "CR") == 0 || strcmp(order_ctrl, "DC") == 0 ||
            strcmp(order_ctrl, "OD") == 0 || strcmp(order_ctrl, "DR") == 0 ||
            strcmp(order_ctrl, "OH") == 0 || strcmp(order_ctrl, "HD") == 0) {
            return SALUS_PACS_ERR_INVALID;
        }
        if (strcmp(order_ctrl, "SC") == 0) {
            char order_status[16];
            if (extract_hl7_field(orc, 5, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                                  order_status, sizeof(order_status)) != 0) {
                return SALUS_PACS_ERR_INVALID;
            }
            if (strcmp(order_status, "CA") == 0 || strcmp(order_status, "DC") == 0) {
                return SALUS_PACS_ERR_INVALID;
            }
        }
        scan = next_hl7_line(orc);
    }

    char pid_prefix[5] = {'P', 'I', 'D', field_sep, '\0'};
    char obr_prefix[5] = {'O', 'B', 'R', field_sep, '\0'};
    const char* pid = find_hl7_segment_from(hl7_orm, pid_prefix);
    const char* obr = find_hl7_segment_from(hl7_orm, obr_prefix);
    if (!pid || !obr) return SALUS_PACS_ERR_INVALID;

    char pat_id[512], pat_name[512], accession[512], modality[64], proc_desc[512];
    if (extract_hl7_field(pid, 3, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, pat_id, sizeof(pat_id)) != 0 ||
        extract_hl7_field(pid, 5, 0, field_sep, comp_sep, rep_sep, esc_char, sub_sep, pat_name, sizeof(pat_name)) != 0 ||
        extract_hl7_field(obr, 3, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, accession, sizeof(accession)) != 0 ||
        extract_hl7_field(obr, 24, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, modality, sizeof(modality)) != 0 ||
        extract_hl7_field(obr, 4, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, proc_desc, sizeof(proc_desc)) != 0) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (pat_id[0] == '\0' || pat_name[0] == '\0' || accession[0] == '\0') {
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
