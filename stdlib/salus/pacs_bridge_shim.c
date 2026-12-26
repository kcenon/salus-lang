/* Standalone C99 DICOM Part 10 (Explicit & Implicit VR Little Endian, nested SQ),
 * strict KS X 1001 / ISO 2022 IR 149 / Latin-1 / UTF-8 charset decoding, allow-list
 * PS3.15 Basic Profile de-identification, HL7 ORM^O01 -> MWL bridge, and live
 * PS3.7/PS3.8 DIMSE C-ECHO & C-STORE SCP/SCU over TCP and TLS 1.3 / mTLS.
 */

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "../../runtime/abi/salus_rt_pacs.h"
#include "../../runtime/abi/salus_rt_sha256.h"
#include "../../runtime/abi/salus_rt_ksx1001.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if !defined(SALUS_PACS_NO_TLS)
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

#define MAX_DATASETS SALUS_PACS_MAX_DATASETS
#define MAX_SERVERS 16
#define MAX_TAGS_PER_DS 4096
#define MAX_TAG_VAL_BYTES (16u * 1024u * 1024u)
#define MAX_PIXEL_VAL_BYTES (64u * 1024u * 1024u)
#define MAX_DIMSE_BYTES (64u * 1024u * 1024u)
#define MAX_SQ_DEPTH 16
#define MAX_SQ_ITEMS 256
#define DEFAULT_MAX_PDU_SIZE 16384u

static const char* const kDicomAppContextUid = "1.2.840.10008.3.1.1.1";
static const char* const kDicomTsImplicitLe = "1.2.840.10008.1.2";
static const char* const kDicomTsExplicitLe = "1.2.840.10008.1.2.1";
static const char* const kDicomVerificationSop = "1.2.840.10008.1.1";
static const char* const kDicomCtStorageSop = "1.2.840.10008.5.1.4.1.1.2";
static const char* const kSalusImplUid = "2.25.3141592653589793238462643383279";
static const char* const kSalusImplVer = "SALUS_PACS_01";

typedef struct DicomDataset DicomDataset;

typedef struct {
    uint16_t group;
    uint16_t elem;
    char tag_hex[9];
    char vr[3];
    char* value;
    size_t len;
    DicomDataset* seq_items;
    size_t seq_count;
    size_t seq_cap;
} DicomTag;

struct DicomDataset {
    int in_use;
    uint32_t gen;
    DicomTag* tags;
    size_t count;
    size_t cap;
    uint32_t* idx_keys;
    size_t* idx_slots;
    size_t idx_cap;
};

static DicomDataset g_ds[MAX_DATASETS];
static pthread_mutex_t g_pacs_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_uid_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_uid_key_ready = 0;
static uint8_t g_uid_key[32];
static pthread_key_t g_pacs_tls_key;
static pthread_once_t g_pacs_tls_once = PTHREAD_ONCE_INIT;
static int g_pacs_tls_ready = 0;

typedef struct {
    char* ret_str;
    char* fetched_str;
    int64_t last_i64;
    double last_f64;
} SalusPacsTlsState;

static void pacs_tls_state_free(void* ptr) {
    SalusPacsTlsState* st = (SalusPacsTlsState*)ptr;
    if (!st) return;
    free(st->ret_str);
    free(st->fetched_str);
    free(st);
}

static void pacs_tls_key_init(void) {
    if (pthread_key_create(&g_pacs_tls_key, pacs_tls_state_free) == 0) {
        g_pacs_tls_ready = 1;
    }
}

static SalusPacsTlsState* get_pacs_tls_state(int create) {
    (void)pthread_once(&g_pacs_tls_once, pacs_tls_key_init);
    if (!g_pacs_tls_ready) return NULL;
    SalusPacsTlsState* st = (SalusPacsTlsState*)pthread_getspecific(g_pacs_tls_key);
    if (!st && create) {
        st = (SalusPacsTlsState*)calloc(1u, sizeof(SalusPacsTlsState));
        if (!st) return NULL;
        if (pthread_setspecific(g_pacs_tls_key, st) != 0) {
            free(st);
            return NULL;
        }
    }
    return st;
}

static const char* pacs_copy_thread_local_n(const char* src, size_t len) {
    if (!src || len == 0u) return "";
    SalusPacsTlsState* st = get_pacs_tls_state(1);
    if (!st) return "";
    char* copy = (char*)malloc(len + 1u);
    if (!copy) return "";
    memcpy(copy, src, len);
    copy[len] = '\0';
    free(st->ret_str);
    st->ret_str = copy;
    return copy;
}

static const char* pacs_copy_thread_local(const char* src) {
    if (!src || src[0] == '\0') return "";
    return pacs_copy_thread_local_n(src, strlen(src));
}

static int32_t pacs_store_fetched_str_n(const char* src, size_t len) {
    SalusPacsTlsState* st = get_pacs_tls_state(1);
    if (!st) return SALUS_PACS_ERR_IO;
    free(st->fetched_str);
    st->fetched_str = NULL;
    if (!src || len == 0u) return SALUS_PACS_OK;
    char* copy = (char*)malloc(len + 1u);
    if (!copy) return SALUS_PACS_ERR_IO;
    memcpy(copy, src, len);
    copy[len] = '\0';
    st->fetched_str = copy;
    return SALUS_PACS_OK;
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
    if (!ds) return;
    if (ds->tags) {
        for (size_t i = 0; i < ds->count; ++i) {
            free(ds->tags[i].value);
            if (ds->tags[i].seq_items) {
                for (size_t k = 0; k < ds->tags[i].seq_count; ++k) {
                    free_dataset_tags_locked(&ds->tags[i].seq_items[k]);
                }
                free(ds->tags[i].seq_items);
            }
        }
        free(ds->tags);
        ds->tags = NULL;
    }
    free(ds->idx_keys);
    ds->idx_keys = NULL;
    free(ds->idx_slots);
    ds->idx_slots = NULL;
    ds->idx_cap = 0u;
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

static int vr_eq(const char* a, const char* b) {
    return a && b && a[0] == b[0] && a[1] == b[1] && a[2] == '\0';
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

static size_t max_bytes_for_tag(uint16_t g, uint16_t e) {
    return (g == 0x7FE0u && e == 0x0010u) ? MAX_PIXEL_VAL_BYTES : MAX_TAG_VAL_BYTES;
}

static const char* lookup_implicit_vr(uint16_t g, uint16_t e, uint32_t vlen) {
    if (e == 0x0000u) return "UL";
    if (vlen == 0xFFFFFFFFu) return "SQ";
    if (g == 0x0000u) {
        switch (e) {
            case 0x0002u: case 0x0003u: case 0x1000u: case 0x1001u: return "UI";
            case 0x0100u: case 0x0110u: case 0x0120u: case 0x0700u:
            case 0x0800u: case 0x0900u: case 0x0903u: case 0x1002u:
            case 0x1008u: case 0x1020u: case 0x1021u: case 0x1022u:
            case 0x1023u: case 0x1031u: return "US";
            case 0x0600u: case 0x1030u: return "AE";
            case 0x0901u: case 0x1005u: return "AT";
            case 0x0902u: return "LO";
            default: return "UN";
        }
    }
    static const struct {
        uint16_t g;
        uint16_t e;
        const char* vr;
    } kDict[] = {
        {0x0002u, 0x0001u, "OB"}, {0x0002u, 0x0002u, "UI"}, {0x0002u, 0x0003u, "UI"},
        {0x0002u, 0x0010u, "UI"}, {0x0002u, 0x0012u, "UI"}, {0x0002u, 0x0013u, "SH"},
        {0x0002u, 0x0016u, "AE"},
        {0x0008u, 0x0005u, "CS"}, {0x0008u, 0x0008u, "CS"}, {0x0008u, 0x0012u, "DA"},
        {0x0008u, 0x0013u, "TM"}, {0x0008u, 0x0014u, "UI"}, {0x0008u, 0x0016u, "UI"},
        {0x0008u, 0x0018u, "UI"}, {0x0008u, 0x0020u, "DA"}, {0x0008u, 0x0021u, "DA"},
        {0x0008u, 0x0022u, "DA"}, {0x0008u, 0x0023u, "DA"}, {0x0008u, 0x0030u, "TM"},
        {0x0008u, 0x0031u, "TM"}, {0x0008u, 0x0032u, "TM"}, {0x0008u, 0x0033u, "TM"},
        {0x0008u, 0x0050u, "SH"}, {0x0008u, 0x0060u, "CS"}, {0x0008u, 0x0061u, "CS"},
        {0x0008u, 0x0064u, "CS"}, {0x0008u, 0x0070u, "LO"}, {0x0008u, 0x0080u, "LO"},
        {0x0008u, 0x0081u, "ST"}, {0x0008u, 0x0090u, "PN"}, {0x0008u, 0x1010u, "SH"},
        {0x0008u, 0x1030u, "LO"}, {0x0008u, 0x103Eu, "LO"}, {0x0008u, 0x1050u, "PN"},
        {0x0008u, 0x1070u, "PN"}, {0x0008u, 0x1090u, "LO"}, {0x0008u, 0x1110u, "SQ"},
        {0x0008u, 0x1115u, "SQ"}, {0x0008u, 0x1120u, "SQ"}, {0x0008u, 0x1140u, "SQ"},
        {0x0008u, 0x1150u, "UI"}, {0x0008u, 0x1155u, "UI"}, {0x0008u, 0x2111u, "ST"},
        {0x0008u, 0x2112u, "SQ"}, {0x0008u, 0x3010u, "UI"},
        {0x0010u, 0x0010u, "PN"}, {0x0010u, 0x0020u, "LO"}, {0x0010u, 0x0021u, "LO"},
        {0x0010u, 0x0030u, "DA"}, {0x0010u, 0x0032u, "TM"}, {0x0010u, 0x0040u, "CS"},
        {0x0010u, 0x1000u, "LO"}, {0x0010u, 0x1001u, "PN"}, {0x0010u, 0x1010u, "AS"},
        {0x0010u, 0x1020u, "DS"}, {0x0010u, 0x1030u, "DS"}, {0x0010u, 0x1040u, "LO"},
        {0x0010u, 0x2160u, "SH"}, {0x0010u, 0x21B0u, "LT"}, {0x0010u, 0x4000u, "LT"},
        {0x0012u, 0x0062u, "CS"}, {0x0012u, 0x0063u, "LO"},
        {0x0018u, 0x0015u, "CS"}, {0x0018u, 0x0050u, "DS"}, {0x0018u, 0x0060u, "DS"},
        {0x0018u, 0x0088u, "DS"}, {0x0018u, 0x1030u, "LO"},
        {0x0020u, 0x000Du, "UI"}, {0x0020u, 0x000Eu, "UI"}, {0x0020u, 0x0010u, "SH"},
        {0x0020u, 0x0011u, "IS"}, {0x0020u, 0x0012u, "IS"}, {0x0020u, 0x0013u, "IS"},
        {0x0020u, 0x0020u, "CS"}, {0x0020u, 0x0032u, "DS"}, {0x0020u, 0x0037u, "DS"},
        {0x0020u, 0x0052u, "UI"}, {0x0020u, 0x0200u, "UI"}, {0x0020u, 0x1040u, "LO"},
        {0x0020u, 0x1041u, "DS"}, {0x0020u, 0x4000u, "LT"},
        {0x0020u, 0x9113u, "SQ"}, {0x0020u, 0x9116u, "SQ"},
        {0x0028u, 0x0002u, "US"}, {0x0028u, 0x0004u, "CS"}, {0x0028u, 0x0006u, "US"},
        {0x0028u, 0x0008u, "IS"}, {0x0028u, 0x0009u, "AT"}, {0x0028u, 0x0010u, "US"},
        {0x0028u, 0x0011u, "US"}, {0x0028u, 0x0030u, "DS"}, {0x0028u, 0x0100u, "US"},
        {0x0028u, 0x0101u, "US"}, {0x0028u, 0x0102u, "US"}, {0x0028u, 0x0103u, "US"},
        {0x0028u, 0x0106u, "US"}, {0x0028u, 0x0107u, "US"}, {0x0028u, 0x0301u, "CS"},
        {0x0028u, 0x1050u, "DS"}, {0x0028u, 0x1051u, "DS"}, {0x0028u, 0x1052u, "DS"},
        {0x0028u, 0x1053u, "DS"}, {0x0028u, 0x1054u, "LO"},
        {0x0028u, 0x1199u, "UI"}, {0x0028u, 0x1214u, "UI"},
        {0x0028u, 0x6100u, "SQ"}, {0x0028u, 0x9110u, "SQ"},
        {0x0032u, 0x1032u, "PN"}, {0x0032u, 0x1060u, "LO"},
        {0x0038u, 0x0010u, "LO"},
        {0x0040u, 0x0001u, "AE"}, {0x0040u, 0x0002u, "DA"}, {0x0040u, 0x0003u, "TM"},
        {0x0040u, 0x0006u, "PN"}, {0x0040u, 0x0007u, "LO"}, {0x0040u, 0x0009u, "SH"},
        {0x0040u, 0x0100u, "SQ"}, {0x0040u, 0x0241u, "AE"}, {0x0040u, 0x0242u, "SH"},
        {0x0040u, 0x0243u, "SH"}, {0x0040u, 0x0244u, "DA"}, {0x0040u, 0x0245u, "TM"},
        {0x0040u, 0x0250u, "DA"}, {0x0040u, 0x0251u, "TM"}, {0x0040u, 0x0252u, "CS"},
        {0x0040u, 0x0253u, "SH"}, {0x0040u, 0x0254u, "LO"}, {0x0040u, 0x0275u, "SQ"},
        {0x0040u, 0x1001u, "SH"}, {0x0040u, 0xA043u, "SQ"}, {0x0040u, 0xA160u, "UT"},
        {0x0040u, 0xA730u, "SQ"},
        {0x5200u, 0x9229u, "SQ"}, {0x5200u, 0x9230u, "SQ"},
        {0x7FE0u, 0x0010u, "OW"}
    };
    for (size_t i = 0; i < sizeof(kDict) / sizeof(kDict[0]); ++i) {
        if (kDict[i].g == g && kDict[i].e == e) return kDict[i].vr;
    }
    return "UN";
}

const char* salus_rt_pacs_backend_name(void) {
    return "standalone-dicom";
}

static uint32_t pacs_tag_key(uint16_t g, uint16_t e) {
    return ((uint32_t)g << 16) | (uint32_t)e;
}

static size_t pacs_tag_hash(uint32_t key) {
    uint32_t h = key * 2654435761u;
    return (size_t)(h ^ (h >> 16));
}

static int tag_index_rebuild(DicomDataset* ds, size_t new_cap) {
    if (!ds || new_cap == 0u || (new_cap & (new_cap - 1u)) != 0u) return -1;
    uint32_t* keys = (uint32_t*)calloc(new_cap, sizeof(uint32_t));
    size_t* slots = (size_t*)calloc(new_cap, sizeof(size_t));
    if (!keys || !slots) {
        free(keys);
        free(slots);
        return -1;
    }
    const size_t mask = new_cap - 1u;
    for (size_t i = 0u; i < ds->count; ++i) {
        const uint32_t k = pacs_tag_key(ds->tags[i].group, ds->tags[i].elem);
        size_t pos = pacs_tag_hash(k) & mask;
        while (slots[pos] != 0u) pos = (pos + 1u) & mask;
        keys[pos] = k;
        slots[pos] = i + 1u;
    }
    free(ds->idx_keys);
    free(ds->idx_slots);
    ds->idx_keys = keys;
    ds->idx_slots = slots;
    ds->idx_cap = new_cap;
    return 0;
}

static int tag_index_ensure_and_insert(DicomDataset* ds, uint16_t g, uint16_t e, size_t tag_idx) {
    if ((ds->count + 1u) * 2u > ds->idx_cap) {
        size_t ncap = ds->idx_cap == 0u ? 64u : ds->idx_cap * 2u;
        while (ncap < (ds->count + 1u) * 2u) ncap *= 2u;
        return tag_index_rebuild(ds, ncap);
    }
    const size_t mask = ds->idx_cap - 1u;
    const uint32_t k = pacs_tag_key(g, e);
    size_t pos = pacs_tag_hash(k) & mask;
    while (ds->idx_slots[pos] != 0u) {
        if (ds->idx_keys[pos] == k) {
            ds->idx_slots[pos] = tag_idx + 1u;
            return 0;
        }
        pos = (pos + 1u) & mask;
    }
    ds->idx_keys[pos] = k;
    ds->idx_slots[pos] = tag_idx + 1u;
    return 0;
}

static size_t find_tag_index_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    if (!ds || ds->count == 0u) return SIZE_MAX;
    if (!ds->idx_slots || ds->idx_cap == 0u) {
        for (size_t i = 0u; i < ds->count; ++i) {
            if (ds->tags[i].group == g && ds->tags[i].elem == e) return i;
        }
        return SIZE_MAX;
    }
    const size_t mask = ds->idx_cap - 1u;
    const uint32_t k = pacs_tag_key(g, e);
    size_t pos = pacs_tag_hash(k) & mask;
    while (ds->idx_slots[pos] != 0u) {
        if (ds->idx_keys[pos] == k) return ds->idx_slots[pos] - 1u;
        pos = (pos + 1u) & mask;
    }
    return SIZE_MAX;
}

static DicomTag* find_or_alloc_tag_slot(DicomDataset* ds, uint16_t g, uint16_t e,
                                        const char norm[9], const char* vr) {
    size_t existing = find_tag_index_locked(ds, g, e);
    if (existing != SIZE_MAX) {
        return &ds->tags[existing];
    }
    if (ds->count >= MAX_TAGS_PER_DS) return NULL;
    if (ds->count == ds->cap) {
        size_t ncap = ds->cap == 0u ? 32u : ds->cap * 2u;
        if (ncap > MAX_TAGS_PER_DS) ncap = MAX_TAGS_PER_DS;
        DicomTag* ntags = (DicomTag*)realloc(ds->tags, ncap * sizeof(DicomTag));
        if (!ntags) return NULL;
        ds->tags = ntags;
        ds->cap = ncap;
    }
    const size_t new_idx = ds->count;
    DicomTag* t = &ds->tags[new_idx];
    memset(t, 0, sizeof(*t));
    t->group = g;
    t->elem = e;
    memcpy(t->tag_hex, norm, 9);
    memcpy(t->vr, vr, 3);
    ds->count++;
    if (tag_index_ensure_and_insert(ds, g, e, new_idx) != 0) {
        ds->count--;
        return NULL;
    }
    return t;
}

static int32_t set_tag_bytes_locked(DicomDataset* ds, const char* tag_hex, const char* vr,
                                    const void* data, size_t vlen) {
    if (!ds || !tag_hex || !vr || (!data && vlen > 0u) || !is_valid_vr(vr) || strcmp(vr, "SQ") == 0) {
        return SALUS_PACS_ERR_INVALID;
    }
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    if (vlen > max_bytes_for_tag(g, e)) return SALUS_PACS_ERR_INVALID;
    if (!is_long_vr(vr) && vlen > 65534u) return SALUS_PACS_ERR_INVALID;

    char* dup = (char*)malloc(vlen + 1u);
    if (!dup) return SALUS_PACS_ERR_IO;
    if (vlen > 0u) memcpy(dup, data, vlen);
    dup[vlen] = '\0';

    size_t existing = find_tag_index_locked(ds, g, e);
    if (existing != SIZE_MAX) {
        if (ds->tags[existing].seq_items) {
            for (size_t k = 0; k < ds->tags[existing].seq_count; ++k) {
                free_dataset_tags_locked(&ds->tags[existing].seq_items[k]);
            }
            free(ds->tags[existing].seq_items);
            ds->tags[existing].seq_items = NULL;
            ds->tags[existing].seq_count = 0;
            ds->tags[existing].seq_cap = 0;
        }
        memcpy(ds->tags[existing].vr, vr, 3);
        free(ds->tags[existing].value);
        ds->tags[existing].value = dup;
        ds->tags[existing].len = vlen;
        return SALUS_PACS_OK;
    }
    if (ds->count >= MAX_TAGS_PER_DS) {
        free(dup);
        return SALUS_PACS_ERR_FULL;
    }
    DicomTag* t = find_or_alloc_tag_slot(ds, g, e, norm, vr);
    if (!t) {
        free(dup);
        return SALUS_PACS_ERR_IO;
    }
    t->value = dup;
    t->len = vlen;
    return SALUS_PACS_OK;
}

static int32_t set_tag_locked(DicomDataset* ds, const char* tag_hex, const char* vr, const char* value) {
    if (!value || !is_string_vr(vr)) return SALUS_PACS_ERR_INVALID;
    return set_tag_bytes_locked(ds, tag_hex, vr, value, strlen(value));
}

static int32_t add_sq_item_locked(DicomDataset* ds, const char* seq_tag_hex, DicomDataset** out_item) {
    if (!ds || !seq_tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(seq_tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    DicomTag* sq = NULL;
    size_t sq_idx = find_tag_index_locked(ds, g, e);
    if (sq_idx != SIZE_MAX) {
        sq = &ds->tags[sq_idx];
    }
    if (!sq) {
        if (ds->count >= MAX_TAGS_PER_DS) return SALUS_PACS_ERR_FULL;
        sq = find_or_alloc_tag_slot(ds, g, e, norm, "SQ");
        if (!sq) return SALUS_PACS_ERR_IO;
    } else if (!vr_eq(sq->vr, "SQ")) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (sq->seq_count >= MAX_SQ_ITEMS) return SALUS_PACS_ERR_FULL;
    if (sq->seq_count == sq->seq_cap) {
        size_t ncap = sq->seq_cap == 0u ? 4u : sq->seq_cap * 2u;
        if (ncap > MAX_SQ_ITEMS) ncap = MAX_SQ_ITEMS;
        DicomDataset* nitems = (DicomDataset*)realloc(sq->seq_items, ncap * sizeof(DicomDataset));
        if (!nitems) return SALUS_PACS_ERR_IO;
        sq->seq_items = nitems;
        sq->seq_cap = ncap;
    }
    DicomDataset* item = &sq->seq_items[sq->seq_count];
    memset(item, 0, sizeof(*item));
    item->in_use = 1;
    item->gen = 1;
    int32_t idx = (int32_t)sq->seq_count;
    sq->seq_count += 1u;
    if (out_item) *out_item = item;
    return idx;
}

static const DicomTag* find_tag_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    size_t idx = find_tag_index_locked(ds, g, e);
    return (idx != SIZE_MAX) ? &ds->tags[idx] : NULL;
}

static const char* find_tag_value_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    const DicomTag* t = find_tag_locked(ds, g, e);
    return t ? (t->value ? t->value : "") : NULL;
}

static const char* resolve_charset_locked(const DicomDataset* root_ds, const DicomDataset* item_ds) {
    if (item_ds) {
        const DicomTag* it_cs = find_tag_locked(item_ds, 0x0008u, 0x0005u);
        if (it_cs && it_cs->value && it_cs->value[0] != '\0') return it_cs->value;
    }
    const DicomTag* rt_cs = find_tag_locked(root_ds, 0x0008u, 0x0005u);
    if (rt_cs && rt_cs->value) return rt_cs->value;
    return "";
}

static int is_valid_utf8_no_nul(const unsigned char* s, size_t len) {
    return salus_ksx_valid_utf8_no_nul(s, len);
}

static int has_non_ascii_bytes(const char* s) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if (*p >= 0x80u) return 1;
    }
    return 0;
}

static int hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static uint16_t read_u16_le_mem(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t read_u32_le_mem(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static uint64_t read_u64_le_mem(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= ((uint64_t)b[i] << (i * 8));
    }
    return v;
}

static void write_u16_le_mem(void* p, uint16_t v) {
    uint8_t* b = (uint8_t*)p;
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void write_u32_le_mem(void* p, uint32_t v) {
    uint8_t* b = (uint8_t*)p;
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
    b[2] = (uint8_t)((v >> 16) & 0xFFu);
    b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void write_u64_le_mem(void* p, uint64_t v) {
    uint8_t* b = (uint8_t*)p;
    for (int i = 0; i < 8; ++i) {
        b[i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
    }
}

int32_t salus_rt_dicom_new(void) {
    pthread_mutex_lock(&g_pacs_mu);
    for (int i = 0; i < MAX_DATASETS; ++i) {
        if (!g_ds[i].in_use) {
            uint32_t next_gen = (g_ds[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0u || next_gen > 0x7FFFFFu) next_gen = 1u;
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

static int32_t decode_tag_string_locked(const DicomDataset* root_ds, const DicomDataset* cur_ds,
                                        const DicomTag* t, char** out_utf8, size_t* out_len) {
    if (!t || !is_string_vr(t->vr)) return SALUS_PACS_ERR_INVALID;
    if (t->group == 0x0008u && t->elem == 0x0005u) {
        return salus_dicom_decode_to_utf8("ISO_IR 6", (const uint8_t*)t->value, t->len, 0, out_utf8, out_len);
    }
    const char* cs = resolve_charset_locked(root_ds, cur_ds == root_ds ? NULL : cur_ds);
    return salus_dicom_decode_to_utf8(cs, (const uint8_t*)t->value, t->len, vr_eq(t->vr, "PN"), out_utf8, out_len);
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
        if (t && is_string_vr(t->vr)) {
            char* utf8 = NULL;
            size_t ulen = 0;
            if (decode_tag_string_locked(ds, ds, t, &utf8, &ulen) == SALUS_PACS_OK && utf8) {
                result = pacs_copy_thread_local_n(utf8, ulen);
                free(utf8);
            } else {
                free(utf8);
            }
        }
    }
    pthread_mutex_unlock(&g_pacs_mu);
    return result;
}

int32_t salus_rt_dicom_tag_state(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_TAG_ABSENT;
    }
    int32_t rc = SALUS_TAG_VALUE;
    if (vr_eq(t->vr, "SQ")) {
        rc = (t->seq_count == 0u) ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
    } else if (is_string_vr(t->vr)) {
        char* utf8 = NULL;
        size_t ulen = 0;
        int32_t dec_rc = decode_tag_string_locked(ds, ds, t, &utf8, &ulen);
        free(utf8);
        if (dec_rc != SALUS_PACS_OK) rc = dec_rc;
        else rc = (ulen == 0u) ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
    } else {
        rc = (t->len == 0u) ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
    }
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_get_tag_str_status(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_TAG_ABSENT;
    }
    if (!is_string_vr(t->vr)) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    char* utf8 = NULL;
    size_t ulen = 0;
    int32_t dec_rc = decode_tag_string_locked(ds, ds, t, &utf8, &ulen);
    free(utf8);
    pthread_mutex_unlock(&g_pacs_mu);
    if (dec_rc != SALUS_PACS_OK) return dec_rc;
    return (ulen == 0u) ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
}

const char* salus_rt_dicom_get_tag_vr(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return "";
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return "";
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    const DicomTag* t = ds ? find_tag_locked(ds, g, e) : NULL;
    const char* out = t ? pacs_copy_thread_local(t->vr) : "";
    pthread_mutex_unlock(&g_pacs_mu);
    return out;
}

int32_t salus_rt_dicom_get_tag_len(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    const DicomTag* t = ds ? find_tag_locked(ds, g, e) : NULL;
    int32_t rc = t ? (int32_t)t->len : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

/* ---------------- Binary & Numeric VRs ---------------- */

int32_t salus_rt_dicom_set_tag_u16(int32_t handle, const char* tag_hex, int32_t value) {
    if (value < 0 || value > 65535) return SALUS_PACS_ERR_INVALID;
    uint8_t b[2];
    write_u16_le_mem(b, (uint16_t)value);
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, "US", b, 2u) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_set_tag_u32(int32_t handle, const char* tag_hex, int64_t value) {
    if (value < 0 || value > 4294967295LL) return SALUS_PACS_ERR_INVALID;
    uint8_t b[4];
    write_u32_le_mem(b, (uint32_t)value);
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, "UL", b, 4u) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_set_tag_i16(int32_t handle, const char* tag_hex, int32_t value) {
    if (value < -32768 || value > 32767) return SALUS_PACS_ERR_INVALID;
    uint8_t b[2];
    write_u16_le_mem(b, (uint16_t)(int16_t)value);
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, "SS", b, 2u) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_set_tag_i32(int32_t handle, const char* tag_hex, int32_t value) {
    uint8_t b[4];
    write_u32_le_mem(b, (uint32_t)value);
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, "SL", b, 4u) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_set_tag_f32(int32_t handle, const char* tag_hex, double value) {
    if (!isfinite(value)) return SALUS_PACS_ERR_INVALID;
    float fv = (float)value;
    if (!isfinite(fv)) return SALUS_PACS_ERR_INVALID;
    uint32_t bits = 0;
    memcpy(&bits, &fv, 4u);
    uint8_t b[4];
    write_u32_le_mem(b, bits);
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, "FL", b, 4u) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_set_tag_f64(int32_t handle, const char* tag_hex, double value) {
    if (!isfinite(value)) return SALUS_PACS_ERR_INVALID;
    uint64_t bits = 0;
    memcpy(&bits, &value, 8u);
    uint8_t b[8];
    write_u64_le_mem(b, bits);
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, "FD", b, 8u) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_set_tag_at(int32_t handle, const char* tag_hex, const char* target_tag_hex) {
    uint16_t tg = 0, te = 0;
    char tnorm[9];
    if (parse_tag_hex(target_tag_hex, &tg, &te, tnorm) != 0) return SALUS_PACS_ERR_INVALID;
    uint8_t b[4];
    write_u16_le_mem(b, tg);
    write_u16_le_mem(b + 2, te);
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, "AT", b, 4u) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

static int valid_binary_len_for_vr(const char* vr, size_t nbytes) {
    if (vr_eq(vr, "US") || vr_eq(vr, "SS") || vr_eq(vr, "OW")) return (nbytes % 2u) == 0u;
    if (vr_eq(vr, "UL") || vr_eq(vr, "SL") || vr_eq(vr, "FL") || vr_eq(vr, "OF") ||
        vr_eq(vr, "OL") || vr_eq(vr, "AT")) {
        return (nbytes % 4u) == 0u;
    }
    if (vr_eq(vr, "FD") || vr_eq(vr, "OD") || vr_eq(vr, "OV") ||
        vr_eq(vr, "SV") || vr_eq(vr, "UV")) {
        return (nbytes % 8u) == 0u;
    }
    return is_binary_vr(vr) && !vr_eq(vr, "SQ");
}

int32_t salus_rt_dicom_set_tag_bytes_hex(int32_t handle, const char* tag_hex,
                                         const char* vr, const char* hex_bytes) {
    if (!tag_hex || !vr || !hex_bytes || !is_binary_vr(vr) || vr_eq(vr, "SQ")) {
        return SALUS_PACS_ERR_INVALID;
    }
    size_t hlen = strlen(hex_bytes);
    if ((hlen % 2u) != 0u) return SALUS_PACS_ERR_INVALID;
    size_t nbytes = hlen / 2u;
    if (!valid_binary_len_for_vr(vr, nbytes)) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    if (nbytes > max_bytes_for_tag(g, e)) return SALUS_PACS_ERR_INVALID;

    uint8_t* buf = (uint8_t*)malloc(nbytes + 1u);
    if (!buf) return SALUS_PACS_ERR_IO;
    for (size_t i = 0; i < nbytes; ++i) {
        int hi = hex_val((unsigned char)hex_bytes[i * 2u]);
        int lo = hex_val((unsigned char)hex_bytes[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            free(buf);
            return SALUS_PACS_ERR_INVALID;
        }
        buf[i] = (uint8_t)((hi << 4) | lo);
    }
    buf[nbytes] = 0;

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, vr, buf, nbytes) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    free(buf);
    return rc;
}

int32_t salus_rt_dicom_set_tag_bytes_from_file(int32_t handle, const char* tag_hex,
                                               const char* vr, const char* raw_path) {
    if (!tag_hex || !vr || !raw_path || !*raw_path || !is_binary_vr(vr) || vr_eq(vr, "SQ")) {
        return SALUS_PACS_ERR_INVALID;
    }
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;

    struct stat st;
    if (stat(raw_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        return SALUS_PACS_ERR_IO;
    }
    size_t fsize = (size_t)st.st_size;
    if (fsize > max_bytes_for_tag(g, e) || (!is_long_vr(vr) && fsize > 65534u)) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (!valid_binary_len_for_vr(vr, fsize)) return SALUS_PACS_ERR_INVALID;

    FILE* fp = fopen(raw_path, "rb");
    if (!fp) return SALUS_PACS_ERR_IO;
    uint8_t* buf = (uint8_t*)malloc(fsize + 1u);
    if (!buf) {
        fclose(fp);
        return SALUS_PACS_ERR_IO;
    }
    size_t got = 0;
    while (got < fsize) {
        size_t n = fread(buf + got, 1, fsize - got, fp);
        if (n == 0u) {
            free(buf);
            fclose(fp);
            return SALUS_PACS_ERR_IO;
        }
        got += n;
    }
    fclose(fp);
    buf[fsize] = 0;

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? set_tag_bytes_locked(ds, tag_hex, vr, buf, fsize) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    free(buf);
    return rc;
}

int32_t salus_rt_dicom_get_tag_u16(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    if (!vr_eq(t->vr, "US") || t->len < 2u || (t->len % 2u) != 0u) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    int32_t val = (int32_t)read_u16_le_mem(t->value);
    pthread_mutex_unlock(&g_pacs_mu);
    return val;
}

int32_t salus_rt_dicom_fetch_tag_i64(int32_t handle, const char* tag_hex) {
    SalusPacsTlsState* st = get_pacs_tls_state(1);
    if (!st) return SALUS_PACS_ERR_IO;
    st->last_i64 = 0;
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    int32_t rc = SALUS_PACS_ERR_INVALID;
    int64_t out = 0;
    if (t->value) {
        if (vr_eq(t->vr, "US") && t->len >= 2u && (t->len % 2u) == 0u) {
            out = (int64_t)read_u16_le_mem(t->value);
            rc = SALUS_PACS_OK;
        } else if (vr_eq(t->vr, "SS") && t->len >= 2u && (t->len % 2u) == 0u) {
            out = (int64_t)(int16_t)read_u16_le_mem(t->value);
            rc = SALUS_PACS_OK;
        } else if (vr_eq(t->vr, "UL") && t->len >= 4u && (t->len % 4u) == 0u) {
            out = (int64_t)read_u32_le_mem(t->value);
            rc = SALUS_PACS_OK;
        } else if (vr_eq(t->vr, "SL") && t->len >= 4u && (t->len % 4u) == 0u) {
            out = (int64_t)(int32_t)read_u32_le_mem(t->value);
            rc = SALUS_PACS_OK;
        }
    }
    pthread_mutex_unlock(&g_pacs_mu);
    if (rc == SALUS_PACS_OK) st->last_i64 = out;
    return rc;
}

int64_t salus_rt_dicom_last_i64(void) {
    SalusPacsTlsState* st = get_pacs_tls_state(0);
    return st ? st->last_i64 : 0;
}

int64_t salus_rt_dicom_get_tag_i64(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_i64(handle, tag_hex) != SALUS_PACS_OK) return 0;
    return salus_rt_dicom_last_i64();
}

int32_t salus_rt_dicom_fetch_tag_f64(int32_t handle, const char* tag_hex) {
    SalusPacsTlsState* st = get_pacs_tls_state(1);
    if (!st) return SALUS_PACS_ERR_IO;
    st->last_f64 = 0.0;
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    int32_t rc = SALUS_PACS_ERR_INVALID;
    double out = 0.0;
    if (t->value) {
        if (vr_eq(t->vr, "FL") && t->len >= 4u && (t->len % 4u) == 0u) {
            uint32_t bits = read_u32_le_mem(t->value);
            float f = 0.0f;
            memcpy(&f, &bits, 4u);
            if (isfinite(f)) {
                out = (double)f;
                rc = SALUS_PACS_OK;
            }
        } else if (vr_eq(t->vr, "FD") && t->len >= 8u && (t->len % 8u) == 0u) {
            uint64_t bits = read_u64_le_mem(t->value);
            double d = 0.0;
            memcpy(&d, &bits, 8u);
            if (isfinite(d)) {
                out = d;
                rc = SALUS_PACS_OK;
            }
        }
    }
    pthread_mutex_unlock(&g_pacs_mu);
    if (rc == SALUS_PACS_OK) st->last_f64 = out;
    return rc;
}

double salus_rt_dicom_last_f64(void) {
    SalusPacsTlsState* st = get_pacs_tls_state(0);
    return st ? st->last_f64 : 0.0;
}

double salus_rt_dicom_get_tag_f64(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_f64(handle, tag_hex) != SALUS_PACS_OK) return 0.0;
    return salus_rt_dicom_last_f64();
}

const char* salus_rt_dicom_last_str(void) {
    SalusPacsTlsState* st = get_pacs_tls_state(0);
    return (st && st->fetched_str) ? st->fetched_str : "";
}

int32_t salus_rt_dicom_fetch_tag_at(int32_t handle, const char* tag_hex) {
    (void)pacs_store_fetched_str_n(NULL, 0u);
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    if (!vr_eq(t->vr, "AT") || t->len < 4u || (t->len % 4u) != 0u || !t->value) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    uint16_t tg = read_u16_le_mem(t->value);
    uint16_t te = read_u16_le_mem(t->value + 2);
    pthread_mutex_unlock(&g_pacs_mu);
    char buf[9];
    snprintf(buf, sizeof(buf), "%04X%04X", (unsigned)tg, (unsigned)te);
    return pacs_store_fetched_str_n(buf, 8u);
}

const char* salus_rt_dicom_get_tag_at(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_at(handle, tag_hex) != SALUS_PACS_OK) return "";
    return salus_rt_dicom_last_str();
}

int32_t salus_rt_dicom_fetch_tag_bytes_hex(int32_t handle, const char* tag_hex) {
    (void)pacs_store_fetched_str_n(NULL, 0u);
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    if (vr_eq(t->vr, "SQ") || t->len > (1024u * 1024u)) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    if (t->len == 0u || !t->value) {
        pthread_mutex_unlock(&g_pacs_mu);
        return pacs_store_fetched_str_n(NULL, 0u);
    }
    char* hex = (char*)malloc(t->len * 2u + 1u);
    if (!hex) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < t->len; ++i) {
        uint8_t b = (uint8_t)t->value[i];
        hex[i * 2u] = kHex[(b >> 4) & 0x0Fu];
        hex[i * 2u + 1u] = kHex[b & 0x0Fu];
    }
    size_t out_len = t->len * 2u;
    hex[out_len] = '\0';
    pthread_mutex_unlock(&g_pacs_mu);
    int32_t rc = pacs_store_fetched_str_n(hex, out_len);
    free(hex);
    return rc;
}

const char* salus_rt_dicom_get_tag_bytes_hex(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_bytes_hex(handle, tag_hex) != SALUS_PACS_OK) return "";
    return salus_rt_dicom_last_str();
}

int32_t salus_rt_dicom_fetch_tag_sha256(int32_t handle, const char* tag_hex) {
    (void)pacs_store_fetched_str_n(NULL, 0u);
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    if (vr_eq(t->vr, "SQ")) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    uint8_t digest[32];
    char hex[65];
    salus_sha256_oneshot((const uint8_t*)(t->value ? t->value : ""), t->len, digest);
    pthread_mutex_unlock(&g_pacs_mu);
    salus_sha256_to_hex(digest, 32u, hex);
    return pacs_store_fetched_str_n(hex, 64u);
}

const char* salus_rt_dicom_get_tag_sha256(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_sha256(handle, tag_hex) != SALUS_PACS_OK) return "";
    return salus_rt_dicom_last_str();
}

/* ---------------- SQ Accessors ---------------- */

int32_t salus_rt_dicom_seq_count(int32_t handle, const char* seq_tag_hex) {
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(seq_tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* t = find_tag_locked(ds, g, e);
    if (!t) {
        pthread_mutex_unlock(&g_pacs_mu);
        return 0;
    }
    if (!vr_eq(t->vr, "SQ")) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    int32_t cnt = (int32_t)t->seq_count;
    pthread_mutex_unlock(&g_pacs_mu);
    return cnt;
}

int32_t salus_rt_dicom_seq_add_item(int32_t handle, const char* seq_tag_hex) {
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    int32_t rc = ds ? add_sq_item_locked(ds, seq_tag_hex, NULL) : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_seq_set_tag(int32_t handle, const char* seq_tag_hex, int32_t item_idx,
                                   const char* item_tag_hex, const char* vr, const char* value) {
    uint16_t sg = 0, se = 0;
    char snorm[9];
    if (parse_tag_hex(seq_tag_hex, &sg, &se, snorm) != 0 || item_idx < 0) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* sq = find_tag_locked(ds, sg, se);
    if (!sq || !vr_eq(sq->vr, "SQ") || (size_t)item_idx >= sq->seq_count) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    int32_t rc = set_tag_locked(&sq->seq_items[item_idx], item_tag_hex, vr, value);
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

const char* salus_rt_dicom_seq_get_tag(int32_t handle, const char* seq_tag_hex, int32_t item_idx,
                                       const char* item_tag_hex) {
    uint16_t sg = 0, se = 0, ig = 0, ie = 0;
    char snorm[9], inorm[9];
    if (parse_tag_hex(seq_tag_hex, &sg, &se, snorm) != 0 ||
        parse_tag_hex(item_tag_hex, &ig, &ie, inorm) != 0 || item_idx < 0) {
        return "";
    }
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    const char* res = "";
    if (ds) {
        const DicomTag* sq = find_tag_locked(ds, sg, se);
        if (sq && vr_eq(sq->vr, "SQ") && (size_t)item_idx < sq->seq_count) {
            DicomDataset* item = &sq->seq_items[item_idx];
            const DicomTag* it = find_tag_locked(item, ig, ie);
            if (it && is_string_vr(it->vr)) {
                char* utf8 = NULL;
                size_t ulen = 0;
                if (decode_tag_string_locked(ds, item, it, &utf8, &ulen) == SALUS_PACS_OK && utf8) {
                    res = pacs_copy_thread_local_n(utf8, ulen);
                }
                free(utf8);
            }
        }
    }
    pthread_mutex_unlock(&g_pacs_mu);
    return res;
}

/* ---------------- Part 10 / ByteBuf Binary Serialization ---------------- */

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
} ByteBuf;

static int buf_reserve(ByteBuf* b, size_t add) {
    if (add > MAX_DIMSE_BYTES || b->len > MAX_DIMSE_BYTES - add) return -1;
    size_t need = b->len + add;
    if (need <= b->cap) return 0;
    size_t ncap = b->cap == 0u ? 1024u : b->cap;
    while (ncap < need) {
        ncap = (ncap > (MAX_DIMSE_BYTES / 2u)) ? MAX_DIMSE_BYTES : (ncap * 2u);
    }
    uint8_t* p = (uint8_t*)realloc(b->data, ncap);
    if (!p) return -1;
    b->data = p;
    b->cap = ncap;
    return 0;
}

static int buf_append(ByteBuf* b, const void* src, size_t n) {
    if (n == 0u) return 0;
    if (buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int buf_append_le16(ByteBuf* b, uint16_t v) {
    uint8_t x[2];
    write_u16_le_mem(x, v);
    return buf_append(b, x, 2u);
}

static int buf_append_le32(ByteBuf* b, uint32_t v) {
    uint8_t x[4];
    write_u32_le_mem(x, v);
    return buf_append(b, x, 4u);
}

static int buf_append_be16(ByteBuf* b, uint16_t v) {
    uint8_t x[2] = {(uint8_t)((v >> 8) & 0xFFu), (uint8_t)(v & 0xFFu)};
    return buf_append(b, x, 2u);
}

static int buf_append_be32(ByteBuf* b, uint32_t v) {
    uint8_t x[4] = {
        (uint8_t)((v >> 24) & 0xFFu),
        (uint8_t)((v >> 16) & 0xFFu),
        (uint8_t)((v >> 8) & 0xFFu),
        (uint8_t)(v & 0xFFu)
    };
    return buf_append(b, x, 4u);
}

static int cmp_tag_ptr(const void* a, const void* b) {
    const DicomTag* ta = *(const DicomTag* const*)a;
    const DicomTag* tb = *(const DicomTag* const*)b;
    if (ta->group != tb->group) return (ta->group < tb->group) ? -1 : 1;
    if (ta->elem != tb->elem) return (ta->elem < tb->elem) ? -1 : 1;
    return 0;
}

typedef struct {
    FILE* fp;
    ByteBuf* buf;
} OutSink;

static int sink_write(OutSink* s, const void* data, size_t len) {
    if (len == 0u) return 0;
    if (s->fp) return fwrite(data, 1, len, s->fp) == len ? 0 : -1;
    return buf_append(s->buf, data, len);
}

static int sink_le16(OutSink* s, uint16_t v) {
    uint8_t b[2];
    write_u16_le_mem(b, v);
    return sink_write(s, b, 2u);
}

static int sink_le32(OutSink* s, uint32_t v) {
    uint8_t b[4];
    write_u32_le_mem(b, v);
    return sink_write(s, b, 4u);
}

static int encode_dataset_body(const DicomDataset* ds, int explicit_vr, int skip_group2,
                               int depth, OutSink* sink);

static int encode_element(const DicomTag* t, int explicit_vr, int depth, OutSink* sink) {
    if (depth > MAX_SQ_DEPTH) return -1;
    if (sink_le16(sink, t->group) != 0 || sink_le16(sink, t->elem) != 0) return -1;

    if (vr_eq(t->vr, "SQ")) {
        if (explicit_vr) {
            uint8_t hdr[4] = {'S', 'Q', 0x00u, 0x00u};
            if (sink_write(sink, hdr, 4u) != 0 || sink_le32(sink, 0xFFFFFFFFu) != 0) return -1;
        } else {
            if (sink_le32(sink, 0xFFFFFFFFu) != 0) return -1;
        }
        for (size_t k = 0; k < t->seq_count; ++k) {
            ByteBuf item_buf = {NULL, 0u, 0u};
            OutSink item_sink = {NULL, &item_buf};
            if (encode_dataset_body(&t->seq_items[k], explicit_vr, 0, depth + 1, &item_sink) != 0) {
                free(item_buf.data);
                return -1;
            }
            if (sink_le16(sink, 0xFFFEu) != 0 || sink_le16(sink, 0xE000u) != 0 ||
                sink_le32(sink, (uint32_t)item_buf.len) != 0 ||
                sink_write(sink, item_buf.data, item_buf.len) != 0) {
                free(item_buf.data);
                return -1;
            }
            free(item_buf.data);
        }
        if (sink_le16(sink, 0xFFFEu) != 0 || sink_le16(sink, 0xE0DDu) != 0 ||
            sink_le32(sink, 0u) != 0) {
            return -1;
        }
        return 0;
    }

    size_t padded = (t->len % 2u == 1u) ? t->len + 1u : t->len;
    if (explicit_vr) {
        if (sink_write(sink, t->vr, 2u) != 0) return -1;
        if (is_long_vr(t->vr)) {
            uint8_t z[2] = {0u, 0u};
            if (sink_write(sink, z, 2u) != 0 || sink_le32(sink, (uint32_t)padded) != 0) return -1;
        } else {
            if (padded > 65534u || sink_le16(sink, (uint16_t)padded) != 0) return -1;
        }
    } else {
        if (sink_le32(sink, (uint32_t)padded) != 0) return -1;
    }
    if (t->len > 0u && sink_write(sink, t->value, t->len) != 0) return -1;
    if (padded > t->len) {
        uint8_t pad = (vr_eq(t->vr, "UI") || is_binary_vr(t->vr)) ? 0x00u : 0x20u;
        if (sink_write(sink, &pad, 1u) != 0) return -1;
    }
    return 0;
}

static int encode_dataset_body(const DicomDataset* ds, int explicit_vr, int skip_group2,
                               int depth, OutSink* sink) {
    if (!ds || ds->count == 0u) return 0;
    const DicomTag** sorted = (const DicomTag**)malloc(ds->count * sizeof(DicomTag*));
    if (!sorted) return -1;
    size_t n_data = 0u;
    for (size_t i = 0; i < ds->count; ++i) {
        if (skip_group2 && ds->tags[i].group == 0x0002u) continue;
        sorted[n_data++] = &ds->tags[i];
    }
    if (n_data > 1u) {
        qsort(sorted, n_data, sizeof(DicomTag*), cmp_tag_ptr);
    }
    int rc = 0;
    for (size_t i = 0; i < n_data; ++i) {
        if (encode_element(sorted[i], explicit_vr, depth, sink) != 0) {
            rc = -1;
            break;
        }
    }
    free(sorted);
    return rc;
}

static size_t encoded_meta_element_size(const char* vr, size_t raw_len) {
    size_t padded = (raw_len % 2u == 1u) ? raw_len + 1u : raw_len;
    return (is_long_vr(vr) ? 12u : 8u) + padded;
}

static int write_explicit_meta_element(FILE* fp, uint16_t g, uint16_t e, const char* vr,
                                       const void* data, size_t raw_len) {
    OutSink s = {fp, NULL};
    DicomTag t;
    memset(&t, 0, sizeof(t));
    t.group = g;
    t.elem = e;
    memcpy(t.vr, vr, 3);
    t.value = (char*)data;
    t.len = raw_len;
    return encode_element(&t, 1, 0, &s);
}

static int copy_uid_key(uint8_t out_key[32]) {
    const char* env_key = getenv("SALUS_DEID_HMAC_KEY");
    if (env_key && env_key[0] != '\0') {
        salus_sha256_ctx st;
        salus_sha256_init(&st);
        const char dom[] = "salus-deid-key-v1";
        salus_sha256_update(&st, (const uint8_t*)dom, sizeof(dom) - 1u);
        salus_sha256_update(&st, (const uint8_t*)env_key, strlen(env_key));
        salus_sha256_final(&st, out_key);
        return 0;
    }
    pthread_mutex_lock(&g_uid_mu);
    if (!g_uid_key_ready) {
        int fd = open("/dev/urandom", O_RDONLY);
        if (fd < 0) {
            pthread_mutex_unlock(&g_uid_mu);
            return -1;
        }
        size_t got = 0;
        while (got < sizeof(g_uid_key)) {
            ssize_t n = read(fd, g_uid_key + got, sizeof(g_uid_key) - got);
            if (n <= 0) {
                close(fd);
                pthread_mutex_unlock(&g_uid_mu);
                return -1;
            }
            got += (size_t)n;
        }
        close(fd);
        g_uid_key_ready = 1;
    }
    memcpy(out_key, g_uid_key, 32u);
    pthread_mutex_unlock(&g_uid_mu);
    return 0;
}

static void format_hmac_patient_id(const uint8_t key[32], const char* input, char out[32]) {
    uint8_t mac[32];
    const char dom[] = "salus-patient-id";
    salus_hmac_sha256_domain(key, 32u, (const uint8_t*)dom, sizeof(dom) - 1u,
                             (const uint8_t*)input, strlen(input), mac);
    snprintf(out, 32u, "PAT-%02x%02x%02x%02x%02x%02x%02x%02x",
             (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2], (unsigned)mac[3],
             (unsigned)mac[4], (unsigned)mac[5], (unsigned)mac[6], (unsigned)mac[7]);
    salus_sha256_wipe(mac, sizeof(mac));
}

static void format_hmac_uid(const uint8_t key[32], const char* domain, const char* input,
                            char out[64]) {
    uint8_t mac[32];
    salus_hmac_sha256_domain(key, 32u, (const uint8_t*)domain, strlen(domain),
                             (const uint8_t*)input, strlen(input), mac);
    uint64_t hi = 0, lo = 0;
    for (int i = 0; i < 8; ++i) {
        hi = (hi << 8) | (uint64_t)mac[i];
        lo = (lo << 8) | (uint64_t)mac[8 + i];
    }
    salus_sha256_wipe(mac, sizeof(mac));
    snprintf(out, 64u, "2.25.%llu%010llu",
             (unsigned long long)(hi % 1000000000000000ULL),
             (unsigned long long)(lo % 10000000000ULL));
}

static int fsync_parent_dir(const char* path) {
    if (!path) return -1;
    const char* slash = strrchr(path, '/');
    char dir_buf[1024];
    char* heap_dir = NULL;
    const char* dir_path = ".";
    if (slash) {
        size_t dlen = (slash == path) ? 1u : (size_t)(slash - path);
        if (dlen < sizeof(dir_buf)) {
            memcpy(dir_buf, path, dlen);
            dir_buf[dlen] = '\0';
            dir_path = dir_buf;
        } else {
            heap_dir = (char*)malloc(dlen + 1u);
            if (!heap_dir) return -1;
            memcpy(heap_dir, path, dlen);
            heap_dir[dlen] = '\0';
            dir_path = heap_dir;
        }
    }
    int dir_fd = open(dir_path, O_RDONLY | O_DIRECTORY);
    free(heap_dir);
    if (dir_fd < 0) return -1;
    int rc;
    do {
        rc = fsync(dir_fd);
    } while (rc != 0 && errno == EINTR);
    int saved = errno;
    close(dir_fd);
    errno = saved;
    return (rc == 0) ? 0 : -1;
}

static int sha256_file_bytes(const char* path, uint8_t out_hash[32]) {
    if (!path || !out_hash) return -1;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    salus_sha256_ctx ctx;
    salus_sha256_init(&ctx);
    uint8_t buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            salus_sha256_update(&ctx, buf, (size_t)n);
        } else if (n == 0) {
            break;
        } else {
            if (errno == EINTR) continue;
            close(fd);
            salus_sha256_wipe(&ctx, sizeof(ctx));
            return -1;
        }
    }
    close(fd);
    salus_sha256_final(&ctx, out_hash);
    salus_sha256_wipe(&ctx, sizeof(ctx));
    return 0;
}

static int32_t write_part10_to_temp_locked(const DicomDataset* ds, const char* path,
                                           const char* ts_uid, char** out_tmp_path) {
    if (!ds || !path || path[0] == '\0' || !ts_uid || !out_tmp_path) return SALUS_PACS_ERR_INVALID;
    *out_tmp_path = NULL;
    int explicit_vr = 1;
    if (strcmp(ts_uid, kDicomTsExplicitLe) == 0) explicit_vr = 1;
    else if (strcmp(ts_uid, kDicomTsImplicitLe) == 0) explicit_vr = 0;
    else return SALUS_PACS_ERR_INVALID;

    const char* slash = strrchr(path, '/');
    size_t dir_len = slash ? (size_t)(slash - path + 1) : 0u;
    size_t tmp_cap = dir_len + 32u;
    char* tmp_path = (char*)malloc(tmp_cap);
    if (!tmp_path) return SALUS_PACS_ERR_IO;
    if (dir_len > 0u) {
        memcpy(tmp_path, path, dir_len);
        snprintf(tmp_path + dir_len, tmp_cap - dir_len, ".salus-dcm-XXXXXX");
    } else {
        snprintf(tmp_path, tmp_cap, ".salus-dcm-XXXXXX");
    }
    int fd = mkstemp(tmp_path);
    if (fd < 0) {
        free(tmp_path);
        return SALUS_PACS_ERR_IO;
    }
    (void)fchmod(fd, 0600);
    FILE* fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        unlink(tmp_path);
        free(tmp_path);
        return SALUS_PACS_ERR_IO;
    }

    int io_err = 0;
    uint8_t preamble[128];
    memset(preamble, 0, sizeof(preamble));
    if (fwrite(preamble, 1, sizeof(preamble), fp) != sizeof(preamble) ||
        fwrite("DICM", 1, 4, fp) != 4) {
        io_err = 1;
    }

    const uint8_t meta_ver[2] = {0x00u, 0x01u};
    const char* sop_class = find_tag_value_locked(ds, 0x0008u, 0x0016u);
    if (!sop_class || sop_class[0] == '\0') sop_class = kDicomCtStorageSop;
    const char* sop_inst = find_tag_value_locked(ds, 0x0008u, 0x0018u);
    char gen_sop[64];
    if (!sop_inst || sop_inst[0] == '\0') {
        uint8_t uid_key[32];
        if (copy_uid_key(uid_key) != 0) {
            io_err = 1;
            sop_inst = "2.25.1";
        } else {
            char seed_buf[64];
            snprintf(seed_buf, sizeof(seed_buf), "%p:%u", (const void*)ds, (unsigned int)ds->gen);
            format_hmac_uid(uid_key, "sop-default", seed_buf, gen_sop);
            salus_sha256_wipe(uid_key, sizeof(uid_key));
            sop_inst = gen_sop;
        }
    }

    uint32_t meta_group_len = (uint32_t)(
        encoded_meta_element_size("OB", sizeof(meta_ver)) +
        encoded_meta_element_size("UI", strlen(sop_class)) +
        encoded_meta_element_size("UI", strlen(sop_inst)) +
        encoded_meta_element_size("UI", strlen(ts_uid)) +
        encoded_meta_element_size("UI", strlen(kSalusImplUid))
    );
    uint8_t mgl_bytes[4];
    write_u32_le_mem(mgl_bytes, meta_group_len);
    if (!io_err) {
        if (write_explicit_meta_element(fp, 0x0002u, 0x0000u, "UL", mgl_bytes, 4u) != 0 ||
            write_explicit_meta_element(fp, 0x0002u, 0x0001u, "OB", meta_ver, sizeof(meta_ver)) != 0 ||
            write_explicit_meta_element(fp, 0x0002u, 0x0002u, "UI", sop_class, strlen(sop_class)) != 0 ||
            write_explicit_meta_element(fp, 0x0002u, 0x0003u, "UI", sop_inst, strlen(sop_inst)) != 0 ||
            write_explicit_meta_element(fp, 0x0002u, 0x0010u, "UI", ts_uid, strlen(ts_uid)) != 0 ||
            write_explicit_meta_element(fp, 0x0002u, 0x0012u, "UI", kSalusImplUid, strlen(kSalusImplUid)) != 0) {
            io_err = 1;
        }
    }

    if (!io_err) {
        OutSink body_sink = {fp, NULL};
        if (encode_dataset_body(ds, explicit_vr, 1, 0, &body_sink) != 0) {
            io_err = 1;
        }
    }

    if (fflush(fp) != 0) io_err = 1;
    if (!io_err && fsync(fileno(fp)) != 0) io_err = 1;
    if (fclose(fp) != 0) io_err = 1;
    if (io_err) {
        unlink(tmp_path);
        free(tmp_path);
        return SALUS_PACS_ERR_IO;
    }
    *out_tmp_path = tmp_path;
    return SALUS_PACS_OK;
}

static int32_t write_part10_locked(const DicomDataset* ds, const char* path, const char* ts_uid) {
    char* tmp_path = NULL;
    int32_t rc = write_part10_to_temp_locked(ds, path, ts_uid, &tmp_path);
    if (rc != SALUS_PACS_OK) return rc;
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        free(tmp_path);
        return SALUS_PACS_ERR_IO;
    }
    if (fsync_parent_dir(path) != 0) {
        free(tmp_path);
        return SALUS_PACS_ERR_IO;
    }
    free(tmp_path);
    return SALUS_PACS_OK;
}

static int32_t write_part10_non_overwriting_locked(const DicomDataset* ds, const char* path,
                                                   const char* ts_uid, int* out_conflict) {
    if (out_conflict) *out_conflict = 0;
    char* tmp_path = NULL;
    int32_t rc = write_part10_to_temp_locked(ds, path, ts_uid, &tmp_path);
    if (rc != SALUS_PACS_OK) return rc;
    if (link(tmp_path, path) == 0) {
        int ul_err = (unlink(tmp_path) != 0 && errno != ENOENT);
        free(tmp_path);
        if (ul_err || fsync_parent_dir(path) != 0) return SALUS_PACS_ERR_IO;
        return SALUS_PACS_OK;
    }
    if (errno == EEXIST) {
        uint8_t new_hash[32], cur_hash[32];
        int hashed = (sha256_file_bytes(tmp_path, new_hash) == 0 &&
                      sha256_file_bytes(path, cur_hash) == 0);
        int same = hashed && (memcmp(new_hash, cur_hash, 32u) == 0);
        int ul_err = (unlink(tmp_path) != 0 && errno != ENOENT);
        free(tmp_path);
        if (ul_err) return SALUS_PACS_ERR_IO;
        if (same) {
            if (fsync_parent_dir(path) != 0) return SALUS_PACS_ERR_IO;
            return SALUS_PACS_OK;
        }
        if (out_conflict) *out_conflict = hashed ? 1 : 0;
        return SALUS_PACS_ERR_IO;
    }
    unlink(tmp_path);
    free(tmp_path);
    return SALUS_PACS_ERR_IO;
}

int32_t salus_rt_dicom_write_part10_ts(int32_t handle, const char* path, const char* transfer_syntax_uid) {
    if (!path || path[0] == '\0' || !transfer_syntax_uid) return SALUS_PACS_ERR_INVALID;
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    int32_t rc = write_part10_locked(ds, path, transfer_syntax_uid);
    pthread_mutex_unlock(&g_pacs_mu);
    return rc;
}

int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path) {
    return salus_rt_dicom_write_part10_ts(handle, path, kDicomTsExplicitLe);
}

/* ---------------- Part 10 / Span Parser (Explicit LE + Implicit LE + SQ) ---------------- */

typedef struct {
    const uint8_t* p;
    size_t len;
    size_t pos;
} SpanReader;

static int span_read(SpanReader* r, void* dst, size_t n) {
    if (n > r->len - r->pos) return -1;
    if (n > 0u) memcpy(dst, r->p + r->pos, n);
    r->pos += n;
    return 0;
}

static int span_le16(SpanReader* r, uint16_t* out) {
    uint8_t b[2];
    if (span_read(r, b, 2u) != 0) return -1;
    *out = read_u16_le_mem(b);
    return 0;
}

static int span_le32(SpanReader* r, uint32_t* out) {
    uint8_t b[4];
    if (span_read(r, b, 4u) != 0) return -1;
    *out = read_u32_le_mem(b);
    return 0;
}

static int parse_dataset_span(SpanReader* r, int explicit_vr, int depth, int stop_at_item_delim,
                              int strict_sorted, DicomDataset* ds, int* out_dup_uid,
                              int* out_dup_tag);

static int parse_sq_span(SpanReader* r, uint32_t sq_len, int explicit_vr, int depth,
                         int strict_sorted, DicomDataset* ds, const char sq_hex[9],
                         int* out_dup_uid, int* out_dup_tag) {
    if (depth >= MAX_SQ_DEPTH) return SALUS_PACS_ERR_BAD_DICM;
    DicomTag* sq = NULL;
    uint16_t sg = 0, se = 0;
    char snorm[9];
    if (parse_tag_hex(sq_hex, &sg, &se, snorm) != 0) return SALUS_PACS_ERR_BAD_DICM;
    if (ds->count >= MAX_TAGS_PER_DS) return SALUS_PACS_ERR_FULL;
    sq = find_or_alloc_tag_slot(ds, sg, se, snorm, "SQ");
    if (!sq) return SALUS_PACS_ERR_IO;

    const int defined_len = (sq_len != 0xFFFFFFFFu);
    if (defined_len && (size_t)sq_len > r->len - r->pos) return SALUS_PACS_ERR_BAD_DICM;

    SpanReader local_r = {r->p + r->pos, defined_len ? (size_t)sq_len : (r->len - r->pos), 0u};
    SpanReader* cur = defined_len ? &local_r : r;
    if (defined_len) r->pos += (size_t)sq_len;

    while (cur->pos < cur->len) {
        uint16_t ig = 0, ie = 0;
        uint32_t ilen = 0;
        if (span_le16(cur, &ig) != 0 || span_le16(cur, &ie) != 0 || span_le32(cur, &ilen) != 0) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (ig == 0xFFFEu && ie == 0xE0DDu) {
            if (ilen != 0u) return SALUS_PACS_ERR_BAD_DICM;
            return defined_len ? SALUS_PACS_ERR_BAD_DICM : SALUS_PACS_OK;
        }
        if (ig != 0xFFFEu || ie != 0xE000u) return SALUS_PACS_ERR_BAD_DICM;

        DicomDataset* item = NULL;
        int32_t idx = add_sq_item_locked(ds, sq_hex, &item);
        if (idx < 0 || !item) return idx < 0 ? idx : SALUS_PACS_ERR_IO;

        if (ilen == 0xFFFFFFFFu) {
            int32_t irc = parse_dataset_span(cur, explicit_vr, depth + 1, 1, strict_sorted,
                                             item, out_dup_uid, out_dup_tag);
            if (irc != SALUS_PACS_OK) return irc;
        } else {
            if ((size_t)ilen > cur->len - cur->pos) return SALUS_PACS_ERR_BAD_DICM;
            SpanReader sub = {cur->p + cur->pos, (size_t)ilen, 0u};
            cur->pos += (size_t)ilen;
            int32_t irc = parse_dataset_span(&sub, explicit_vr, depth + 1, 0, strict_sorted,
                                             item, out_dup_uid, out_dup_tag);
            if (irc != SALUS_PACS_OK || sub.pos != sub.len) return (irc != SALUS_PACS_OK) ? irc : SALUS_PACS_ERR_BAD_DICM;
        }
    }
    if (!defined_len) return SALUS_PACS_ERR_BAD_DICM;
    return (cur->pos == cur->len) ? SALUS_PACS_OK : SALUS_PACS_ERR_BAD_DICM;
}

static int parse_command_set_span(SpanReader* r, DicomDataset* out_cmd, int* out_cmd_bad) {
    size_t elem_idx = 0u;
    while (r->pos < r->len) {
        uint16_t g = 0, e = 0;
        if (span_le16(r, &g) != 0 || span_le16(r, &e) != 0) return SALUS_PACS_ERR_BAD_DICM;
        if (g == 0xFFFEu) {
            uint32_t dlen = 0;
            if (elem_idx == 0u || !out_cmd_bad || span_le32(r, &dlen) != 0 || dlen != 0u) {
                return SALUS_PACS_ERR_BAD_DICM;
            }
            *out_cmd_bad = 1;
            ++elem_idx;
            continue;
        }
        uint32_t vlen = 0;
        if (span_le32(r, &vlen) != 0) return SALUS_PACS_ERR_BAD_DICM;
        const char* iv = lookup_implicit_vr(g, e, vlen);
        char vr[3] = {0, 0, 0};
        memcpy(vr, iv, 3);
        char tag_hex[9];
        snprintf(tag_hex, sizeof(tag_hex), "%04X%04X", (unsigned)g, (unsigned)e);

        if (g != 0x0000u) {
            if (elem_idx == 0u || !out_cmd_bad) return SALUS_PACS_ERR_BAD_DICM;
            *out_cmd_bad = 1;
            if (vr_eq(vr, "SQ")) {
                DicomDataset tmp_ds;
                memset(&tmp_ds, 0, sizeof(tmp_ds));
                int32_t sq_rc = parse_sq_span(r, vlen, 0, 0, 0, &tmp_ds, tag_hex, NULL, NULL);
                free_dataset_tags_locked(&tmp_ds);
                if (sq_rc != SALUS_PACS_OK) return sq_rc;
                ++elem_idx;
                continue;
            }
            if (vlen == 0xFFFFFFFFu || vlen > max_bytes_for_tag(g, e) || vlen > r->len - r->pos) {
                return SALUS_PACS_ERR_BAD_DICM;
            }
            r->pos += (size_t)vlen;
            ++elem_idx;
            continue;
        }

        if (vr_eq(vr, "SQ") || vlen == 0xFFFFFFFFu ||
            vlen > max_bytes_for_tag(g, e) || vlen > r->len - r->pos) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if ((e == 0x0100u || e == 0x0110u || e == 0x0800u) && vlen != 2u) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        const uint8_t* raw_ptr = r->p + r->pos;
        r->pos += (size_t)vlen;
        if (elem_idx == 0u) {
            if (e != 0x0000u || vlen != 4u ||
                read_u32_le_mem(raw_ptr) != (uint32_t)(r->len - r->pos)) {
                return SALUS_PACS_ERR_BAD_DICM;
            }
        }
        if (find_tag_locked(out_cmd, g, e) != NULL) {
            if (!out_cmd_bad) return SALUS_PACS_ERR_BAD_DICM;
            *out_cmd_bad = 1;
            ++elem_idx;
            continue;
        }
        if (out_cmd_bad &&
            ((e == 0x0000u && vlen != 4u) ||
             ((e == 0x0120u || e == 0x0700u || e == 0x0900u) && vlen != 2u))) {
            *out_cmd_bad = 1;
        }
        size_t store_len = (size_t)vlen;
        if (!is_binary_vr(vr)) {
            while (store_len > 0u &&
                   (raw_ptr[store_len - 1u] == ' ' || raw_ptr[store_len - 1u] == '\0')) {
                --store_len;
            }
        }
        int32_t rc = set_tag_bytes_locked(out_cmd, tag_hex, vr, raw_ptr, store_len);
        if (rc != SALUS_PACS_OK) return rc;
        ++elem_idx;
    }
    return elem_idx > 0u ? SALUS_PACS_OK : SALUS_PACS_ERR_BAD_DICM;
}

static int parse_dataset_span(SpanReader* r, int explicit_vr, int depth, int stop_at_item_delim,
                              int strict_sorted, DicomDataset* ds, int* out_dup_uid,
                              int* out_dup_tag) {
    if (depth > MAX_SQ_DEPTH) return SALUS_PACS_ERR_BAD_DICM;
    int have_prev = 0;
    uint16_t prev_g = 0, prev_e = 0;

    while (r->pos < r->len) {
        uint16_t g = 0, e = 0;
        if (span_le16(r, &g) != 0 || span_le16(r, &e) != 0) return SALUS_PACS_ERR_BAD_DICM;
        if (stop_at_item_delim && g == 0xFFFEu && e == 0xE00Du) {
            uint32_t dlen = 0;
            if (span_le32(r, &dlen) != 0 || dlen != 0u) return SALUS_PACS_ERR_BAD_DICM;
            return SALUS_PACS_OK;
        }
        if (g == 0xFFFEu) {
            if (depth == 0 && !stop_at_item_delim && out_dup_tag) {
                *out_dup_tag = 1;
            }
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (strict_sorted && have_prev && (g < prev_g || (g == prev_g && e <= prev_e))) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        have_prev = 1;
        prev_g = g;
        prev_e = e;

        char vr[3] = {0, 0, 0};
        uint32_t vlen = 0;
        if (explicit_vr) {
            if (span_read(r, vr, 2u) != 0 || !is_valid_vr(vr)) return SALUS_PACS_ERR_BAD_DICM;
            if (is_long_vr(vr)) {
                uint16_t res = 0;
                if (span_le16(r, &res) != 0 || span_le32(r, &vlen) != 0) return SALUS_PACS_ERR_BAD_DICM;
            } else {
                uint16_t vlen16 = 0;
                if (span_le16(r, &vlen16) != 0) return SALUS_PACS_ERR_BAD_DICM;
                vlen = vlen16;
            }
        } else {
            if (span_le32(r, &vlen) != 0) return SALUS_PACS_ERR_BAD_DICM;
            const char* iv = lookup_implicit_vr(g, e, vlen);
            memcpy(vr, iv, 3);
        }

        char tag_hex[9];
        snprintf(tag_hex, sizeof(tag_hex), "%04X%04X", (unsigned)g, (unsigned)e);
        if (!strict_sorted && find_tag_locked(ds, g, e) != NULL) {
            if (depth == 0 && out_dup_uid && g == 0x0008u && (e == 0x0016u || e == 0x0018u)) {
                *out_dup_uid = 1;
            } else if (out_dup_tag) {
                *out_dup_tag = 1;
            }
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (vr_eq(vr, "SQ")) {
            int32_t sq_rc = parse_sq_span(r, vlen, explicit_vr, depth, strict_sorted, ds, tag_hex,
                                          out_dup_uid, out_dup_tag);
            if (sq_rc != SALUS_PACS_OK) return sq_rc;
            continue;
        }
        if (vlen == 0xFFFFFFFFu || vlen > max_bytes_for_tag(g, e) || vlen > r->len - r->pos) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        const uint8_t* raw_ptr = r->p + r->pos;
        r->pos += (size_t)vlen;
        size_t store_len = (size_t)vlen;
        if (!is_binary_vr(vr)) {
            while (store_len > 0u && (raw_ptr[store_len - 1u] == ' ' || raw_ptr[store_len - 1u] == '\0')) {
                --store_len;
            }
        }
        int32_t rc = set_tag_bytes_locked(ds, tag_hex, vr, raw_ptr, store_len);
        if (rc != SALUS_PACS_OK) return rc;
    }
    return stop_at_item_delim ? SALUS_PACS_ERR_BAD_DICM : SALUS_PACS_OK;
}

static int32_t parse_part10_bytes(const uint8_t* raw, size_t raw_len, int strict_sorted) {
    if (!raw || raw_len < 132u || memcmp(raw + 128, "DICM", 4) != 0) {
        return SALUS_PACS_ERR_BAD_DICM;
    }
    SpanReader r = {raw, raw_len, 132u};
    int seen_valid_ts = 0;
    int explicit_body = 1;
    int have_prev_meta = 0;
    uint16_t prev_meta_e = 0;

    while (r.pos < r.len) {
        if (r.len - r.pos < 2u) return SALUS_PACS_ERR_BAD_DICM;
        uint16_t g = read_u16_le_mem(r.p + r.pos);
        if (g != 0x0002u) break;
        r.pos += 2u;
        uint16_t e = 0;
        char vr[3] = {0, 0, 0};
        if (span_le16(&r, &e) != 0 || span_read(&r, vr, 2u) != 0 || !is_valid_vr(vr)) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (have_prev_meta && e <= prev_meta_e) return SALUS_PACS_ERR_BAD_DICM;
        have_prev_meta = 1;
        prev_meta_e = e;

        uint32_t vlen = 0;
        if (is_long_vr(vr)) {
            uint16_t reserved = 0;
            if (span_le16(&r, &reserved) != 0 || span_le32(&r, &vlen) != 0) return SALUS_PACS_ERR_BAD_DICM;
        } else {
            uint16_t vlen16 = 0;
            if (span_le16(&r, &vlen16) != 0) return SALUS_PACS_ERR_BAD_DICM;
            vlen = vlen16;
        }
        if (vlen == 0xFFFFFFFFu || vlen > MAX_TAG_VAL_BYTES || vlen > r.len - r.pos) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (e == 0x0010u) {
            size_t tlen = (size_t)vlen;
            const uint8_t* val = r.p + r.pos;
            while (tlen > 0u && (val[tlen - 1u] == ' ' || val[tlen - 1u] == '\0')) --tlen;
            if (tlen == strlen(kDicomTsExplicitLe) &&
                memcmp(val, kDicomTsExplicitLe, tlen) == 0) {
                explicit_body = 1;
                seen_valid_ts = 1;
            } else if (tlen == strlen(kDicomTsImplicitLe) &&
                       memcmp(val, kDicomTsImplicitLe, tlen) == 0) {
                explicit_body = 0;
                seen_valid_ts = 1;
            } else {
                return SALUS_PACS_ERR_BAD_DICM;
            }
        }
        r.pos += (size_t)vlen;
    }

    if (!seen_valid_ts) return SALUS_PACS_ERR_BAD_DICM;

    int32_t h = salus_rt_dicom_new();
    if (h < 1) return h;

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(h);
    int32_t rc = ds ? parse_dataset_span(&r, explicit_body, 0, 0, strict_sorted, ds, NULL, NULL)
                    : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_pacs_mu);
    if (rc != SALUS_PACS_OK) {
        (void)salus_rt_dicom_free(h);
        return rc;
    }
    return h;
}

int32_t salus_rt_dicom_read_part10(const char* path) {
    if (!path || path[0] == '\0') return SALUS_PACS_ERR_INVALID;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        return SALUS_PACS_ERR_IO;
    }
    size_t fsize = (size_t)st.st_size;
    if (fsize < 132u) return SALUS_PACS_ERR_BAD_DICM;
    if (fsize > (MAX_PIXEL_VAL_BYTES + 4u * 1024u * 1024u)) return SALUS_PACS_ERR_BAD_DICM;

    FILE* fp = fopen(path, "rb");
    if (!fp) return SALUS_PACS_ERR_IO;
    uint8_t* raw = (uint8_t*)malloc(fsize);
    if (!raw) {
        fclose(fp);
        return SALUS_PACS_ERR_IO;
    }
    size_t got = 0;
    while (got < fsize) {
        size_t n = fread(raw + got, 1, fsize - got, fp);
        if (n == 0u) {
            free(raw);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        got += n;
    }
    fclose(fp);
    int32_t rc = parse_part10_bytes(raw, fsize, 1);
    free(raw);
    return rc;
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

static int is_safe_technical_tag(const DicomTag* t, int in_sq) {
    if (!t) return 0;
    const uint16_t g = t->group;
    const uint16_t e = t->elem;
    const char* vr = t->vr;
    if (vr_eq(vr, "UN") || vr_eq(vr, "SQ")) return 0;
    if ((g & 1u) != 0u) return 0;
    if ((g & 0xFF00u) == 0x5000u || (g & 0xFF00u) == 0x6000u) return 0;
    if (g == 0x7FE0u && e == 0x0010u) {
        return vr_eq(vr, "OB") || vr_eq(vr, "OW");
    }
    const char* req_vr = NULL;
    const char* alt_vr = NULL;
    size_t max_len = 64u;
    if (g == 0x0008u) {
        if (e == 0x0005u || e == 0x0008u || e == 0x0060u || e == 0x0064u) {
            req_vr = "CS";
            max_len = (e == 0x0008u || e == 0x0005u) ? 64u : 16u;
        } else if (e == 0x0016u || (in_sq && e == 0x1150u)) {
            req_vr = "UI";
            max_len = 64u;
        }
    } else if (g == 0x0012u) {
        if (e == 0x0062u) { req_vr = "CS"; max_len = 16u; }
        else if (e == 0x0063u) { req_vr = "LO"; max_len = 64u; }
    } else if (g == 0x0018u) {
        if (e == 0x0015u) { req_vr = "CS"; max_len = 16u; }
        else if (e == 0x0050u || e == 0x0060u || e == 0x0088u) { req_vr = "DS"; max_len = 32u; }
    } else if (g == 0x0020u) {
        if (e == 0x0011u || e == 0x0013u) { req_vr = "IS"; max_len = 16u; }
        else if (e == 0x0032u || e == 0x0037u || e == 0x1041u) { req_vr = "DS"; max_len = 128u; }
    } else if (g == 0x0028u) {
        if (e == 0x0002u || e == 0x0006u || e == 0x0010u || e == 0x0011u ||
            e == 0x0100u || e == 0x0101u || e == 0x0102u || e == 0x0103u) {
            if (vr_eq(vr, "US") && t->len == 2u) return 1;
            if (vr_eq(vr, "IS") && t->len <= 12u && !has_ctl_or_nul(t->value, t->len)) return 1;
            return 0;
        } else if (e == 0x0004u || e == 0x0301u) {
            req_vr = "CS"; max_len = 16u;
        } else if (e == 0x0008u) {
            req_vr = "IS"; max_len = 12u;
        } else if (e == 0x0030u || e == 0x1050u || e == 0x1051u || e == 0x1052u || e == 0x1053u) {
            req_vr = "DS"; max_len = 32u;
        } else if (e == 0x1054u) {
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
    size_t a = 0u;
    while (a < len && (raw[a] == ' ' || raw[a] == '\t' || raw[a] == '\r' || raw[a] == '\n')) ++a;
    size_t b = len;
    while (b > a && (raw[b - 1u] == ' ' || raw[b - 1u] == '\t' || raw[b - 1u] == '\r' || raw[b - 1u] == '\n' || raw[b - 1u] == '\0')) --b;
    return (b - a == 2u) && (raw[a] == 'N' || raw[a] == 'n') && (raw[a + 1u] == 'O' || raw[a + 1u] == 'o');
}

static const char* uid_remap_domain(uint16_t g, uint16_t e, int in_sq) {
    if (g == 0x0020u && e == 0x000Du) return "salus-study-uid";
    if (g == 0x0020u && e == 0x000Eu) return "salus-series-uid";
    if (g == 0x0008u && e == 0x0018u) return "salus-sop-uid";
    if (in_sq && g == 0x0008u && e == 0x1155u) return "salus-sop-uid";
    if (g == 0x0020u && e == 0x0052u) return "salus-for-uid";
    if (g == 0x0008u && e == 0x0014u) return "salus-creator-uid";
    if (g == 0x0020u && e == 0x0200u) return "salus-sync-for-uid";
    if (g == 0x0008u && e == 0x3010u) return "salus-irrad-uid";
    if (g == 0x0028u && e == 0x1199u) return "salus-pal-uid";
    if (g == 0x0028u && e == 0x1214u) return "salus-lpal-uid";
    return NULL;
}

static int is_safe_technical_sq_tag(uint16_t g, uint16_t e) {
    if (g == 0x0008u && (e == 0x1115u || e == 0x1140u || e == 0x2112u)) return 1;
    if (g == 0x0020u && (e == 0x9113u || e == 0x9116u)) return 1;
    if (g == 0x0028u && (e == 0x6100u || e == 0x9110u)) return 1;
    if (g == 0x5200u && (e == 0x9229u || e == 0x9230u)) return 1;
    return 0;
}

static int32_t scrub_dataset_ps315(const DicomDataset* src, DicomDataset* dst, int in_sq, int depth,
                                     const uint8_t uid_key[32]) {
    if (depth > MAX_SQ_DEPTH) return SALUS_PACS_ERR_INVALID;
    int32_t rc = SALUS_PACS_OK;
    for (size_t i = 0; i < src->count && rc == SALUS_PACS_OK; ++i) {
        const DicomTag* t = &src->tags[i];
        if (!in_sq && t->group == 0x0010u && t->elem == 0x0010u) {
            rc = set_tag_locked(dst, t->tag_hex, "PN", "ANONYMIZED");
        } else if (!in_sq && t->group == 0x0010u && t->elem == 0x0020u) {
            if (t->value && t->value[0] != '\0') {
                char anon_pat[32];
                format_hmac_patient_id(uid_key, t->value, anon_pat);
                rc = set_tag_locked(dst, t->tag_hex, "LO", anon_pat);
            } else {
                rc = set_tag_locked(dst, t->tag_hex, "LO", "ANON-ID");
            }
        } else if (uid_remap_domain(t->group, t->elem, in_sq) != NULL && vr_eq(t->vr, "UI")) {
            if (t->value && t->value[0] != '\0') {
                char new_uid[64];
                format_hmac_uid(uid_key, uid_remap_domain(t->group, t->elem, in_sq), t->value, new_uid);
                rc = set_tag_locked(dst, t->tag_hex, t->vr, new_uid);
            }
        } else if (vr_eq(t->vr, "SQ")) {
            if (is_safe_technical_sq_tag(t->group, t->elem)) {
                for (size_t k = 0; k < t->seq_count && rc == SALUS_PACS_OK; ++k) {
                    DicomDataset* new_item = NULL;
                    int32_t idx = add_sq_item_locked(dst, t->tag_hex, &new_item);
                    if (idx < 0 || !new_item) {
                        rc = (idx < 0) ? idx : SALUS_PACS_ERR_IO;
                        break;
                    }
                    rc = scrub_dataset_ps315(&t->seq_items[k], new_item, 1, depth + 1, uid_key);
                }
            }
        } else if (is_safe_technical_tag(t, in_sq)) {
            rc = set_tag_bytes_locked(dst, t->tag_hex, t->vr, t->value, t->len);
        }
    }
    return rc;
}

int32_t salus_rt_dicom_deidentify_ps315(int32_t handle) {
    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* burned = find_tag_locked(ds, 0x0028u, 0x0301u);
    if (!burned || !vr_eq(burned->vr, "CS") || !is_strict_no_cs(burned->value, burned->len)) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    uint8_t uid_key[32];
    if (copy_uid_key(uid_key) != 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    DicomDataset staged;
    memset(&staged, 0, sizeof(staged));
    int32_t rc = scrub_dataset_ps315(ds, &staged, 0, 0, uid_key);
    salus_sha256_wipe(uid_key, sizeof(uid_key));
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(&staged, "00120062", "CS", "YES");
    if (rc == SALUS_PACS_OK) rc = set_tag_locked(&staged, "00120063", "LO", "PS3.15-Basic-Profile");
    if (rc != SALUS_PACS_OK) {
        free_dataset_tags_locked(&staged);
        pthread_mutex_unlock(&g_pacs_mu);
        return rc;
    }

    free_dataset_tags_locked(ds);
    ds->tags = staged.tags;
    ds->count = staged.count;
    ds->cap = staged.cap;
    ds->idx_keys = staged.idx_keys;
    ds->idx_slots = staged.idx_slots;
    ds->idx_cap = staged.idx_cap;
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

static int extract_hl7_field(const char* seg, int field_idx, int first_component_only, int stop_at_rep,
                             char field_sep, char comp_sep, char rep_sep, char esc_char, char sub_sep,
                             char* out, size_t out_cap) {
    out[0] = '\0';
    int cur = 0;
    const char* p = seg;
    while (*p && *p != '\r' && *p != '\n') {
        if (cur == field_idx) {
            size_t out_len = 0u;
            while (*p && *p != field_sep && *p != '\r' && *p != '\n') {
                if (stop_at_rep && *p == rep_sep) break;
                if (first_component_only && (*p == comp_sep || *p == rep_sep)) break;
                if (out_len + 1u >= out_cap) {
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

    char comps[5][256];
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
        size_t step = 1u;
        if (*p == esc_char && p[1] && p[2] == esc_char) {
            if (p[1] == 'F') decoded = field_sep;
            else if (p[1] == 'S') decoded = comp_sep;
            else if (p[1] == 'R') decoded = rep_sep;
            else if (p[1] == 'E') decoded = esc_char;
            else if (p[1] == 'T') decoded = sub_sep;
            if (decoded != 0) step = 3u;
        }
        char ch = (decoded != 0) ? decoded : *p;
        if (comp_idx < 5) {
            if (ch == '^' || ch == '=') return -1;
            if (comp_lens[comp_idx] + 1u >= sizeof(comps[comp_idx])) return -1;
            comps[comp_idx][comp_lens[comp_idx]++] = ch;
            comps[comp_idx][comp_lens[comp_idx]] = '\0';
        }
        p += step;
    }

    const int order[5] = {0, 1, 2, 4, 3};
    int last = 5;
    while (last > 0 && comp_lens[order[last - 1]] == 0u) --last;
    size_t out_len = 0u;
    for (int idx = 0; idx < last; ++idx) {
        if (idx > 0) {
            if (out_len + 1u >= out_cap) return -1;
            out[out_len++] = '^';
        }
        size_t clen = comp_lens[order[idx]];
        if (out_len + clen >= out_cap) return -1;
        if (clen > 0u) memcpy(out + out_len, comps[order[idx]], clen);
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
    size_t a = 0u;
    while (a < len && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = len;
    while (b > a && (s[b - 1u] == ' ' || s[b - 1u] == '\t' || s[b - 1u] == '\r' || s[b - 1u] == '\n')) --b;
    if (a > 0u && b > a) memmove(s, s + a, b - a);
    s[b - a] = '\0';
}

static int is_msh2_sep_char(unsigned char c, unsigned char fsep) {
    if (c < 33u || c > 126u || c == fsep) return 0;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return 0;
    return 1;
}

static int is_active_orc1(const char* ctrl) {
    static const char* const kAllowed[] = {"NW", "XO", "SC", "RE", "RO", "RL", "RU", "PA", "CH"};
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

static int32_t hl7_orm_to_mwl_impl(const char* hl7_orm, int32_t dst_dicom_handle, int transcode_bytes) {
    if (!hl7_orm || strncmp(hl7_orm, "MSH", 3) != 0 || strlen(hl7_orm) < 9u) {
        return SALUS_PACS_ERR_INVALID;
    }
    const char* msh = hl7_orm;
    char field_sep = msh[3];
    if (field_sep != '|') return SALUS_PACS_ERR_INVALID;
    for (int i = 4; i < 8; ++i) {
        if (!is_msh2_sep_char((unsigned char)msh[i], (unsigned char)field_sep)) return SALUS_PACS_ERR_INVALID;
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
            dicom_charset = transcode_bytes ? "ISO_IR 192" : "ISO 2022 IR 149";
            require_ascii = !transcode_bytes;
        } else if (strcmp(msh18, "8859/1") == 0 || strcmp(msh18, "ISO-8859-1") == 0) {
            dicom_charset = transcode_bytes ? "ISO_IR 192" : "ISO_IR 100";
            require_ascii = !transcode_bytes;
        } else {
            return SALUS_PACS_ERR_CHARSET;
        }
    }

    char orc_prefix[5] = {'O', 'R', 'C', field_sep, '\0'};
    const char* scan = hl7_orm;
    while (1) {
        const char* orc = find_hl7_segment_from(scan, orc_prefix);
        if (!orc) break;
        char order_ctrl[16], order_status[16];
        if (extract_hl7_field(orc, 1, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                              order_ctrl, sizeof(order_ctrl)) != 0) {
            return SALUS_PACS_ERR_INVALID;
        }
        trim_ws(order_ctrl);
        if (!is_active_orc1(order_ctrl)) return SALUS_PACS_ERR_INVALID;
        if (extract_hl7_field(orc, 5, 1, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep,
                              order_status, sizeof(order_status)) != 0) {
            return SALUS_PACS_ERR_INVALID;
        }
        trim_ws(order_status);
        if (!is_active_orc5(order_status)) return SALUS_PACS_ERR_INVALID;
        scan = next_hl7_line(orc);
    }

    char pid_prefix[5] = {'P', 'I', 'D', field_sep, '\0'};
    char obr_prefix[5] = {'O', 'B', 'R', field_sep, '\0'};
    const char* pid = find_hl7_segment_from(hl7_orm, pid_prefix);
    const char* obr = find_hl7_segment_from(hl7_orm, obr_prefix);
    if (!pid || !obr) return SALUS_PACS_ERR_INVALID;
    if (find_hl7_segment_from(next_hl7_line(pid), pid_prefix) != NULL ||
        find_hl7_segment_from(next_hl7_line(obr), obr_prefix) != NULL) {
        return SALUS_PACS_ERR_INVALID;
    }

    char pat_id[128], pat_name[256], accession[64], modality[32], proc_desc[128];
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

    char* d_pat_id = NULL;
    char* d_pat_name = NULL;
    char* d_acc = NULL;
    char* d_proc = NULL;
    const char* s_pat_id = pat_id;
    const char* s_pat_name = pat_name;
    const char* s_acc = accession;
    const char* s_proc = proc_desc;

    if (transcode_bytes) {
        size_t l1 = 0, l2 = 0, l3 = 0, l4 = 0;
        int32_t c1 = salus_decode_hl7_charset_to_utf8(msh18, (const uint8_t*)pat_id, strlen(pat_id), &d_pat_id, &l1);
        int32_t c2 = (c1 == SALUS_PACS_OK) ? salus_decode_hl7_charset_to_utf8(msh18, (const uint8_t*)pat_name, strlen(pat_name), &d_pat_name, &l2) : c1;
        int32_t c3 = (c2 == SALUS_PACS_OK) ? salus_decode_hl7_charset_to_utf8(msh18, (const uint8_t*)accession, strlen(accession), &d_acc, &l3) : c2;
        int32_t c4 = (c3 == SALUS_PACS_OK) ? salus_decode_hl7_charset_to_utf8(msh18, (const uint8_t*)proc_desc, strlen(proc_desc), &d_proc, &l4) : c3;
        if (c4 != SALUS_PACS_OK) {
            free(d_pat_id); free(d_pat_name); free(d_acc); free(d_proc);
            return c4;
        }
        s_pat_id = d_pat_id;
        s_pat_name = d_pat_name;
        s_acc = d_acc;
        s_proc = d_proc;
    }

    int32_t err = SALUS_PACS_OK;
    if (strlen(s_pat_id) > 64u || strlen(s_pat_name) > 64u ||
        strlen(s_acc) > 16u || strlen(s_proc) > 64u) {
        err = SALUS_PACS_ERR_INVALID;
    } else if (has_invalid_dicom_str_chars(s_pat_id) || has_invalid_dicom_str_chars(s_pat_name) ||
               has_invalid_dicom_str_chars(s_acc) || has_invalid_dicom_str_chars(s_proc)) {
        err = SALUS_PACS_ERR_INVALID;
    } else if (require_ascii) {
        if (has_non_ascii_bytes(s_pat_id) || has_non_ascii_bytes(s_pat_name) ||
            has_non_ascii_bytes(s_acc) || has_non_ascii_bytes(s_proc)) {
            err = SALUS_PACS_ERR_CHARSET;
        }
    } else {
        if (!is_valid_utf8_no_nul((const unsigned char*)s_pat_id, strlen(s_pat_id)) ||
            !is_valid_utf8_no_nul((const unsigned char*)s_pat_name, strlen(s_pat_name)) ||
            !is_valid_utf8_no_nul((const unsigned char*)s_acc, strlen(s_acc)) ||
            !is_valid_utf8_no_nul((const unsigned char*)s_proc, strlen(s_proc))) {
            err = SALUS_PACS_ERR_CHARSET;
        }
    }
    if (err == SALUS_PACS_OK && modality[0] != '\0' && !is_valid_cs_str(modality)) {
        err = SALUS_PACS_ERR_INVALID;
    }
    if (err != SALUS_PACS_OK) {
        free(d_pat_id); free(d_pat_name); free(d_acc); free(d_proc);
        return err;
    }

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(dst_dicom_handle);
    int32_t rc = SALUS_PACS_OK;
    if (!ds) {
        rc = SALUS_PACS_ERR_NOT_FOUND;
    } else {
        if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00080005", "CS", dicom_charset);
        if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00100020", "LO", s_pat_id);
        if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00100010", "PN", s_pat_name);
        if (rc == SALUS_PACS_OK) rc = set_tag_locked(ds, "00080050", "SH", s_acc);
        if (rc == SALUS_PACS_OK && modality[0] != '\0') rc = set_tag_locked(ds, "00080060", "CS", modality);
        if (rc == SALUS_PACS_OK && s_proc[0] != '\0') rc = set_tag_locked(ds, "00400007", "LO", s_proc);
    }
    pthread_mutex_unlock(&g_pacs_mu);
    free(d_pat_id); free(d_pat_name); free(d_acc); free(d_proc);
    return rc;
}

int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle) {
    return hl7_orm_to_mwl_impl(hl7_orm, dst_dicom_handle, 0);
}

int32_t salus_rt_bridge_hl7_orm_hex_to_mwl(const char* hl7_orm_hex, int32_t dst_dicom_handle) {
    if (!hl7_orm_hex) return SALUS_PACS_ERR_INVALID;
    size_t hlen = strlen(hl7_orm_hex);
    if (hlen < 18u || (hlen % 2u) != 0u || hlen > (1024u * 1024u)) return SALUS_PACS_ERR_INVALID;
    size_t n = hlen / 2u;
    char* raw = (char*)malloc(n + 1u);
    if (!raw) return SALUS_PACS_ERR_IO;
    for (size_t i = 0; i < n; ++i) {
        int hi = hex_val((unsigned char)hl7_orm_hex[i * 2u]);
        int lo = hex_val((unsigned char)hl7_orm_hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            free(raw);
            return SALUS_PACS_ERR_INVALID;
        }
        uint8_t byte = (uint8_t)((hi << 4) | lo);
        if (byte == 0x00u) {
            free(raw);
            return SALUS_PACS_ERR_INVALID;
        }
        raw[i] = (char)byte;
    }
    raw[n] = '\0';
    int32_t rc = hl7_orm_to_mwl_impl(raw, dst_dicom_handle, 1);
    free(raw);
    return rc;
}

/* ---------------- DIMSE / Upper Layer (PS3.8 / PS3.7) TCP & TLS 1.3 ---------------- */

static pthread_once_t g_pacs_sigpipe_once = PTHREAD_ONCE_INIT;
static void pacs_ignore_sigpipe_once(void) {
#if defined(SIGPIPE)
    (void)signal(SIGPIPE, SIG_IGN);
#endif
}

typedef struct {
    int fd;
    int wake_fd;
#if !defined(SALUS_PACS_NO_TLS)
    SSL_CTX* ctx;
    SSL* ssl;
#endif
} DimseTransport;

typedef struct {
    int in_use;
    int closing;
    uint32_t gen;
    char ae_title[17];
    char store_dir[1024];
    int has_store;
    int tls_enabled;
    int listen_fd;
    int wake_pipe[2];
    int32_t port;
    int stop_requested;
    int active_conns;
    int32_t received_count;
#if !defined(SALUS_PACS_NO_TLS)
    SSL_CTX* tls_ctx;
#endif
    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t conn_cv;
} DimseServerSlot;

typedef struct {
    DimseServerSlot* srv;
    int cfd;
} ScpConnArg;

static DimseServerSlot g_srv[MAX_SERVERS];
static pthread_mutex_t g_srv_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_srv_atexit_once = PTHREAD_ONCE_INIT;

static void pacs_stop_all_servers_atexit(void);
static void register_srv_atexit_once(void) {
    (void)atexit(pacs_stop_all_servers_atexit);
}

static int32_t encode_srv_handle(int idx, uint32_t gen) {
    return (int32_t)(((gen & 0x7FFFFFu) << 8) | (uint32_t)(idx + 1));
}

static DimseServerSlot* get_srv_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_SERVERS || gen == 0u) return NULL;
    return (g_srv[idx].in_use && !g_srv[idx].closing && g_srv[idx].gen == gen) ? &g_srv[idx] : NULL;
}

static int scp_stop_requested(DimseServerSlot* srv) {
    pthread_mutex_lock(&srv->mu);
    int stop = srv->stop_requested;
    pthread_mutex_unlock(&srv->mu);
    return stop;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static int wait_fd_rw_stop(int fd, int want_write, int64_t deadline_ms, int wake_fd) {
    for (;;) {
        int64_t rem = deadline_ms - now_ms();
        if (rem <= 0) return -1;
        int timeout_i = (rem > 60000LL) ? 60000 : (int)rem;
        struct pollfd pfds[2];
        nfds_t nfds = 1;
        pfds[0].fd = fd;
        pfds[0].events = want_write ? POLLOUT : POLLIN;
        pfds[0].revents = 0;
        if (wake_fd >= 0) {
            pfds[1].fd = wake_fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2;
        }
        int rc = poll(pfds, nfds, timeout_i);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (rc == 0) return -1;
        if (wake_fd >= 0 && (pfds[1].revents & POLLIN)) return -1;
        if (pfds[0].revents & (POLLERR | POLLNVAL)) return -1;
        return 0;
    }
}

static int wait_fd_rw(int fd, int want_write, int64_t deadline_ms) {
    return wait_fd_rw_stop(fd, want_write, deadline_ms, -1);
}

static int set_nonblocking_and_nosigpipe(int fd) {
    (void)pthread_once(&g_pacs_sigpipe_once, pacs_ignore_sigpipe_once);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return -1;
#ifdef SO_NOSIGPIPE
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    int nodelay = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    return 0;
}

static int transport_write_all(DimseTransport* t, const uint8_t* data, size_t len, int64_t deadline_ms) {
    size_t sent = 0u;
    while (sent < len) {
        if (now_ms() >= deadline_ms) return -1;
#if !defined(SALUS_PACS_NO_TLS)
        if (t->ssl) {
            ERR_clear_error();
            int n = SSL_write(t->ssl, data + sent, (int)(len - sent));
            if (n > 0) {
                sent += (size_t)n;
                continue;
            }
            int err = SSL_get_error(t->ssl, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw_stop(t->fd, err == SSL_ERROR_WANT_WRITE, deadline_ms, t->wake_fd) != 0) return -1;
                continue;
            }
            return -1;
        }
#endif
        int sflags = 0;
#ifdef MSG_NOSIGNAL
        sflags = MSG_NOSIGNAL;
#endif
        ssize_t n = send(t->fd, data + sent, len - sent, sflags);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EINTR)) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (wait_fd_rw_stop(t->fd, 1, deadline_ms, t->wake_fd) != 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int transport_read_exact(DimseTransport* t, uint8_t* dst, size_t len, int64_t deadline_ms) {
    size_t got = 0u;
    while (got < len) {
        if (now_ms() >= deadline_ms) return -1;
#if !defined(SALUS_PACS_NO_TLS)
        if (t->ssl) {
            ERR_clear_error();
            int n = SSL_read(t->ssl, dst + got, (int)(len - got));
            if (n > 0) {
                got += (size_t)n;
                continue;
            }
            int err = SSL_get_error(t->ssl, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw_stop(t->fd, err == SSL_ERROR_WANT_WRITE, deadline_ms, t->wake_fd) != 0) return -1;
                continue;
            }
            return -1;
        }
#endif
        ssize_t n = recv(t->fd, dst + got, len - got, 0);
        if (n > 0) {
            got += (size_t)n;
            continue;
        }
        if (n == 0) return -1;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (wait_fd_rw_stop(t->fd, 0, deadline_ms, t->wake_fd) != 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static void transport_close(DimseTransport* t) {
#if !defined(SALUS_PACS_NO_TLS)
    if (t->ssl) {
        (void)SSL_shutdown(t->ssl);
        SSL_free(t->ssl);
        t->ssl = NULL;
    }
    if (t->ctx) {
        SSL_CTX_free(t->ctx);
        t->ctx = NULL;
    }
#endif
    if (t->fd >= 0) {
        close(t->fd);
        t->fd = -1;
    }
}

static uint16_t read_u16_be_mem(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static uint32_t read_u32_be_mem(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static int read_pdu(DimseTransport* t, uint8_t* out_type, ByteBuf* out_body, int64_t deadline_ms) {
    uint8_t hdr[6];
    if (transport_read_exact(t, hdr, 6u, deadline_ms) != 0) return -1;
    uint32_t plen = read_u32_be_mem(hdr + 2);
    uint32_t max_allowed = (hdr[0] == 0x04u) ? (uint32_t)DEFAULT_MAX_PDU_SIZE : 65536u;
    if (plen > max_allowed) {
        *out_type = hdr[0];
        return -2;
    }
    out_body->len = 0u;
    if (plen > 0u) {
        if (buf_reserve(out_body, plen) != 0) return -1;
        if (transport_read_exact(t, out_body->data, plen, deadline_ms) != 0) return -1;
        out_body->len = plen;
    }
    *out_type = hdr[0];
    return 0;
}

static int send_simple_pdu(DimseTransport* t, uint8_t ptype, const uint8_t body[4], int64_t deadline_ms) {
    uint8_t pdu[10] = {ptype, 0u, 0u, 0u, 0u, 4u, body[0], body[1], body[2], body[3]};
    return transport_write_all(t, pdu, 10u, deadline_ms);
}

static int is_valid_ae(const char* ae) {
    if (!ae || ae[0] == '\0') return 0;
    size_t n = strlen(ae);
    if (n > 16u) return 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)ae[i];
        if (c < 0x20u || c == '\\' || c >= 0x7Fu) return 0;
    }
    return 1;
}

static int normalize_uid_bytes_copy(const char* src, size_t src_len, char* dst, size_t cap) {
    if (!dst || cap == 0u) return -1;
    dst[0] = '\0';
    if (!src || src_len == 0u) return 0;
    size_t len = src_len;
    while (len > 0u && (src[len - 1u] == ' ' || src[len - 1u] == '\0')) --len;
    if (len == 0u) return 0;
    if (len >= cap || memchr(src, '\0', len) != NULL) return -1;
    memcpy(dst, src, len);
    dst[len] = '\0';
    return 1;
}

static int is_valid_uid_str(const char* uid) {
    if (!uid || uid[0] == '\0') return 0;
    size_t n = strlen(uid);
    if (n > 64u || uid[0] == '.' || uid[n - 1u] == '.') return 0;
    size_t comp_len = 0u;
    char comp_first = '\0';
    for (size_t i = 0; i < n; ++i) {
        char c = uid[i];
        if (c == '.') {
            if (comp_len == 0u) return 0;
            comp_len = 0u;
            comp_first = '\0';
        } else if (c >= '0' && c <= '9') {
            if (comp_len == 0u) {
                comp_first = c;
            } else if (comp_first == '0') {
                return 0;
            }
            ++comp_len;
        } else {
            return 0;
        }
    }
    return comp_len > 0u ? 1 : 0;
}

static int is_supported_storage_sop(const char* uid) {
    if (!uid || uid[0] == '\0') return 0;
    static const char* const kStorageUids[] = {
        "1.2.840.10008.5.1.4.1.1.1",     /* CR */
        "1.2.840.10008.5.1.4.1.1.1.1",   /* DX */
        "1.2.840.10008.5.1.4.1.1.2",     /* CT */
        "1.2.840.10008.5.1.4.1.1.2.1",   /* Enhanced CT */
        "1.2.840.10008.5.1.4.1.1.4",     /* MR */
        "1.2.840.10008.5.1.4.1.1.4.1",   /* Enhanced MR */
        "1.2.840.10008.5.1.4.1.1.6.1",   /* US */
        "1.2.840.10008.5.1.4.1.1.7",     /* Secondary Capture */
        "1.2.840.10008.5.1.4.1.1.7.1",
        "1.2.840.10008.5.1.4.1.1.7.2",
        "1.2.840.10008.5.1.4.1.1.7.3",
        "1.2.840.10008.5.1.4.1.1.7.4"
    };
    for (size_t i = 0; i < sizeof(kStorageUids) / sizeof(kStorageUids[0]); ++i) {
        if (strcmp(uid, kStorageUids[i]) == 0) return 1;
    }
    return 0;
}

static void encode_padded_ae(uint8_t dst[16], const char* ae) {
    memset(dst, ' ', 16u);
    size_t n = strlen(ae);
    if (n > 16u) n = 16u;
    memcpy(dst, ae, n);
}

static int decode_trimmed_ae(const uint8_t src[16], char out[17]) {
    for (size_t i = 0u; i < 16u; ++i) {
        if (src[i] < 0x20u || src[i] == '\\' || src[i] > 0x7Eu) {
            out[0] = '\0';
            return -1;
        }
    }
    memcpy(out, src, 16u);
    out[16] = '\0';
    size_t n = 16u;
    while (n > 0u && out[n - 1u] == ' ') out[--n] = '\0';
    return (n > 0u) ? 0 : -1;
}

static int build_assoc_rq(const char* calling_ae, const char* called_ae,
                          const char* abstract_uid, ByteBuf* out) {
    ByteBuf var = {NULL, 0u, 0u};
    /* Application context */
    size_t acl = strlen(kDicomAppContextUid);
    if (buf_reserve(&var, 4u + acl) != 0) { free(var.data); return -1; }
    uint8_t ihdr[2] = {0x10u, 0x00u};
    if (buf_append(&var, ihdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)acl) != 0 ||
        buf_append(&var, kDicomAppContextUid, acl) != 0) {
        free(var.data); return -1;
    }
    /* Presentation context 1: Explicit VR LE + Implicit VR LE */
    size_t alen = strlen(abstract_uid);
    size_t elen = strlen(kDicomTsExplicitLe);
    size_t ilen = strlen(kDicomTsImplicitLe);
    uint16_t pclen = (uint16_t)(4u + 4u + alen + 4u + elen + 4u + ilen);
    uint8_t pchdr[6] = {0x20u, 0x00u, (uint8_t)((pclen >> 8) & 0xFFu), (uint8_t)(pclen & 0xFFu), 1u, 0u};
    uint8_t pc_tail[2] = {0u, 0u};
    uint8_t abs_hdr[2] = {0x30u, 0x00u};
    uint8_t ts_hdr[2] = {0x40u, 0x00u};
    if (buf_append(&var, pchdr, 6u) != 0 || buf_append(&var, pc_tail, 2u) != 0 ||
        buf_append(&var, abs_hdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)alen) != 0 ||
        buf_append(&var, abstract_uid, alen) != 0 ||
        buf_append(&var, ts_hdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)elen) != 0 ||
        buf_append(&var, kDicomTsExplicitLe, elen) != 0 ||
        buf_append(&var, ts_hdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)ilen) != 0 ||
        buf_append(&var, kDicomTsImplicitLe, ilen) != 0) {
        free(var.data); return -1;
    }
    /* User info: Max PDU + Implementation Class UID + Implementation Version */
    size_t uidlen = strlen(kSalusImplUid);
    size_t vlen = strlen(kSalusImplVer);
    uint16_t uilen = (uint16_t)(8u + 4u + uidlen + 4u + vlen);
    uint8_t uihdr[2] = {0x50u, 0x00u};
    uint8_t mlhdr[4] = {0x51u, 0x00u, 0x00u, 0x04u};
    uint8_t ichdr[2] = {0x52u, 0x00u};
    uint8_t ivhdr[2] = {0x55u, 0x00u};
    if (buf_append(&var, uihdr, 2u) != 0 || buf_append_be16(&var, uilen) != 0 ||
        buf_append(&var, mlhdr, 4u) != 0 || buf_append_be32(&var, DEFAULT_MAX_PDU_SIZE) != 0 ||
        buf_append(&var, ichdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)uidlen) != 0 ||
        buf_append(&var, kSalusImplUid, uidlen) != 0 ||
        buf_append(&var, ivhdr, 2u) != 0 || buf_append_be16(&var, (uint16_t)vlen) != 0 ||
        buf_append(&var, kSalusImplVer, vlen) != 0) {
        free(var.data); return -1;
    }

    uint32_t total_len = (uint32_t)(68u + var.len);
    uint8_t top[6] = {0x01u, 0x00u, 0u, 0u, 0u, 0u};
    top[2] = (uint8_t)((total_len >> 24) & 0xFFu);
    top[3] = (uint8_t)((total_len >> 16) & 0xFFu);
    top[4] = (uint8_t)((total_len >> 8) & 0xFFu);
    top[5] = (uint8_t)(total_len & 0xFFu);
    uint8_t proto[4] = {0x00u, 0x01u, 0x00u, 0x00u};
    uint8_t called_pad[16], calling_pad[16], zeros[32];
    encode_padded_ae(called_pad, called_ae);
    encode_padded_ae(calling_pad, calling_ae);
    memset(zeros, 0, sizeof(zeros));

    int rc = 0;
    if (buf_append(out, top, 6u) != 0 || buf_append(out, proto, 4u) != 0 ||
        buf_append(out, called_pad, 16u) != 0 || buf_append(out, calling_pad, 16u) != 0 ||
        buf_append(out, zeros, 32u) != 0 || buf_append(out, var.data, var.len) != 0) {
        rc = -1;
    }
    free(var.data);
    return rc;
}

static int parse_assoc_ac(const uint8_t* body, size_t body_len, uint8_t expected_pc,
                          char out_ts[65], uint32_t* out_max_pdu) {
    out_ts[0] = '\0';
    *out_max_pdu = DEFAULT_MAX_PDU_SIZE;
    if (body_len < 68u || read_u16_be_mem(body) != 0x0001u) return -1;
    size_t pos = 68u;
    int accepted = 0;
    size_t app_ctx_count = 0u;
    size_t total_pc_count = 0u;
    size_t expected_pc_count = 0u;
    size_t max_pdu_count = 0u;
    while (pos + 4u <= body_len) {
        uint8_t itype = body[pos];
        uint16_t ilen = read_u16_be_mem(body + pos + 2u);
        pos += 4u;
        if (ilen > body_len - pos) return -1;
        const uint8_t* item = body + pos;
        if (itype == 0x10u) {
            char app_uid[80];
            ++app_ctx_count;
            if (app_ctx_count != 1u || ilen == 0u || ilen > 64u ||
                normalize_uid_bytes_copy((const char*)item, (size_t)ilen, app_uid, sizeof(app_uid)) <= 0 ||
                !is_valid_uid_str(app_uid) || strcmp(app_uid, kDicomAppContextUid) != 0) {
                return -1;
            }
        } else if (itype == 0x21u) {
            if (ilen < 4u) return -1;
            ++total_pc_count;
            uint8_t pc_id = item[0];
            uint8_t result = item[2];
            if (pc_id != expected_pc) return -1;
            ++expected_pc_count;
            size_t spos = 4u;
            size_t ts_count = 0u;
            int ts_valid = 1;
            char item_ts[65];
            item_ts[0] = '\0';
            while (spos + 4u <= (size_t)ilen) {
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) return -1;
                if (pc_id == expected_pc && result == 0u && stype == 0x40u) {
                    ++ts_count;
                    if (ts_count != 1u || slen == 0u || slen > 64u ||
                        normalize_uid_bytes_copy((const char*)(item + spos), (size_t)slen,
                                                 item_ts, sizeof(item_ts)) <= 0 ||
                        !is_valid_uid_str(item_ts)) {
                        ts_valid = 0;
                    }
                }
                spos += slen;
            }
            if (spos != (size_t)ilen) return -1;
            if (pc_id == expected_pc && result == 0u) {
                if (ts_count != 1u || !ts_valid ||
                    (strcmp(item_ts, kDicomTsExplicitLe) != 0 &&
                     strcmp(item_ts, kDicomTsImplicitLe) != 0)) {
                    return -1;
                }
                const char* accepted_ts =
                    (strcmp(item_ts, kDicomTsExplicitLe) == 0) ? kDicomTsExplicitLe : kDicomTsImplicitLe;
                snprintf(out_ts, 65u, "%s", accepted_ts);
                accepted = 1;
            }
        } else if (itype == 0x50u) {
            size_t spos = 0u;
            while (spos + 4u <= (size_t)ilen) {
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) return -1;
                if (stype == 0x51u) {
                    ++max_pdu_count;
                    if (max_pdu_count != 1u || slen != 4u) return -1;
                    uint32_t m = read_u32_be_mem(item + spos);
                    if (m > 0u && m < 16u) return -1;
                    if (m >= 16u && m <= MAX_DIMSE_BYTES) *out_max_pdu = m;
                }
                spos += slen;
            }
            if (spos != (size_t)ilen) return -1;
        }
        pos += ilen;
    }
    return (pos == body_len && app_ctx_count == 1u && total_pc_count == 1u &&
            expected_pc_count == 1u && accepted &&
            (strcmp(out_ts, kDicomTsExplicitLe) == 0 || strcmp(out_ts, kDicomTsImplicitLe) == 0))
           ? 0 : -1;
}

static int encode_cmd_elem(ByteBuf* b, uint16_t e, const char* vr, const void* val, size_t vlen) {
    size_t padded = (vlen % 2u == 1u) ? vlen + 1u : vlen;
    if (buf_append_le16(b, 0x0000u) != 0 || buf_append_le16(b, e) != 0 ||
        buf_append_le32(b, (uint32_t)padded) != 0) {
        return -1;
    }
    if (vlen > 0u && buf_append(b, val, vlen) != 0) return -1;
    if (padded > vlen) {
        uint8_t pad = vr_eq(vr, "UI") ? 0x00u : 0x20u;
        if (buf_append(b, &pad, 1u) != 0) return -1;
    }
    return 0;
}

static int finish_command_set(const ByteBuf* tail, ByteBuf* out) {
    uint8_t glen[4];
    write_u32_le_mem(glen, (uint32_t)tail->len);
    if (encode_cmd_elem(out, 0x0000u, "UL", glen, 4u) != 0 ||
        buf_append(out, tail->data, tail->len) != 0) {
        return -1;
    }
    return 0;
}

static int send_pdata_fragments(DimseTransport* t, uint8_t pc_id, int is_cmd,
                                const uint8_t* data, size_t len, uint32_t max_pdu, int64_t deadline_ms) {
    if (max_pdu < 16u) return -1;
    size_t chunk_cap = (size_t)(max_pdu - 12u);
    chunk_cap &= ~(size_t)1u;
    if (chunk_cap > 65536u) chunk_cap = 65536u;
    if (chunk_cap < 2u) return -1;
    size_t offset = 0u;
    ByteBuf pdu = {NULL, 0u, 0u};
    do {
        size_t n = len - offset;
        if (n > chunk_cap) n = chunk_cap;
        int is_last = (offset + n == len);
        uint8_t ctrl = (uint8_t)((is_cmd ? 0x01u : 0x00u) | (is_last ? 0x02u : 0x00u));
        pdu.len = 0u;
        uint32_t pdv_len = (uint32_t)(2u + n);
        uint32_t pdu_len = (uint32_t)(4u + pdv_len);
        uint8_t hdr[6] = {0x04u, 0x00u, 0u, 0u, 0u, 0u};
        hdr[2] = (uint8_t)((pdu_len >> 24) & 0xFFu);
        hdr[3] = (uint8_t)((pdu_len >> 16) & 0xFFu);
        hdr[4] = (uint8_t)((pdu_len >> 8) & 0xFFu);
        hdr[5] = (uint8_t)(pdu_len & 0xFFu);
        uint8_t pc_ctrl[2] = {pc_id, ctrl};
        if (buf_append(&pdu, hdr, 6u) != 0 || buf_append_be32(&pdu, pdv_len) != 0 ||
            buf_append(&pdu, pc_ctrl, 2u) != 0 ||
            (n > 0u && buf_append(&pdu, data + offset, n) != 0)) {
            free(pdu.data);
            return -1;
        }
        if (transport_write_all(t, pdu.data, pdu.len, deadline_ms) != 0) {
            free(pdu.data);
            return -1;
        }
        offset += n;
    } while (offset < len);
    free(pdu.data);
    return 0;
}

static int cmd_has_bad_scalar_width(const DicomDataset* cmd) {
    static const uint16_t kUsElems[6] = {
        0x0100u, 0x0110u, 0x0120u, 0x0700u, 0x0800u, 0x0900u
    };
    const DicomTag* glen = find_tag_locked(cmd, 0x0000u, 0x0000u);
    if (glen && glen->len != 4u) return 1;
    for (size_t i = 0u; i < 6u; ++i) {
        const DicomTag* t = find_tag_locked(cmd, 0x0000u, kUsElems[i]);
        if (t && t->len != 2u) return 1;
    }
    return 0;
}

static int receive_dimse_message(DimseTransport* t, const uint8_t* allowed_pc, uint8_t* out_pc_id,
                                 DicomDataset* out_cmd, ByteBuf* out_ds_bytes,
                                 int* out_has_ds, int* out_cmd_invalid,
                                 int allow_release_rq, int64_t deadline_ms) {
    ByteBuf pdu = {NULL, 0u, 0u};
    ByteBuf cmd_buf = {NULL, 0u, 0u};
    memset(out_cmd, 0, sizeof(*out_cmd));
    out_ds_bytes->len = 0u;
    *out_has_ds = 0;
    *out_pc_id = 0u;
    if (out_cmd_invalid) *out_cmd_invalid = 0;
    int have_pc = 0;
    int cmd_done = 0;
    int need_ds = 0;
    int rc = -1;

    while (1) {
        uint8_t ptype = 0u;
        int rprc = read_pdu(t, &ptype, &pdu, deadline_ms);
        if (rprc != 0) {
            rc = (rprc == -2) ? -3 : -1;
            goto fail_cleanup;
        }
        if (ptype == 0x05u) { /* A-RELEASE-RQ */
            if (!allow_release_rq || have_pc || pdu.len != 4u ||
                pdu.data[0] != 0u || pdu.data[1] != 0u ||
                pdu.data[2] != 0u || pdu.data[3] != 0u) {
                rc = -2;
                goto fail_cleanup;
            }
            uint8_t z[4] = {0u, 0u, 0u, 0u};
            (void)send_simple_pdu(t, 0x06u, z, deadline_ms);
            rc = 1; /* peer requested release */
            goto fail_cleanup;
        }
        if (ptype == 0x07u) { /* A-ABORT */
            rc = -1;
            goto fail_cleanup;
        }
        if (ptype != 0x04u || pdu.len == 0u) {
            rc = -2;
            goto fail_cleanup;
        }
        size_t pos = 0u;
        while (pos + 6u <= pdu.len) {
            uint32_t pdv_len = read_u32_be_mem(pdu.data + pos);
            pos += 4u;
            if (pdv_len < 2u || pdv_len > pdu.len - pos) {
                rc = -2;
                goto fail_cleanup;
            }
            uint8_t pc_id = pdu.data[pos];
            uint8_t ctrl = pdu.data[pos + 1u];
            int is_cmd = (ctrl & 0x01u) != 0u;
            int is_last = (ctrl & 0x02u) != 0u;
            const uint8_t* frag = pdu.data + pos + 2u;
            size_t flen = (size_t)pdv_len - 2u;
            pos += pdv_len;

            if (pc_id == 0u || (pc_id & 1u) == 0u || (allowed_pc && !allowed_pc[pc_id])) {
                rc = -2;
                goto fail_cleanup;
            }
            if (!have_pc) {
                *out_pc_id = pc_id;
                have_pc = 1;
            } else if (*out_pc_id != pc_id) {
                rc = -2;
                goto fail_cleanup;
            }

            if (is_cmd) {
                if (cmd_done || flen > 65536u || cmd_buf.len > 65536u - flen ||
                    buf_append(&cmd_buf, frag, flen) != 0) {
                    rc = -2;
                    goto fail_cleanup;
                }
                if (is_last) {
                    SpanReader cr = {cmd_buf.data, cmd_buf.len, 0u};
                    int cmd_bad = 0;
                    int32_t crc = parse_command_set_span(&cr, out_cmd, out_cmd_invalid ? &cmd_bad : NULL);
                    if (crc != SALUS_PACS_OK) {
                        rc = -2;
                        goto fail_cleanup;
                    }
                    if (cmd_bad) {
                        if (out_cmd_invalid) {
                            *out_cmd_invalid = 1;
                        } else {
                            rc = -2;
                            goto fail_cleanup;
                        }
                    }
                    const DicomTag* cf_tag = find_tag_locked(out_cmd, 0x0000u, 0x0100u);
                    const DicomTag* dst = find_tag_locked(out_cmd, 0x0000u, 0x0800u);
                    if (!cf_tag || cf_tag->len != 2u || !dst || dst->len != 2u) {
                        rc = -2;
                        goto fail_cleanup;
                    }
                    if (cmd_has_bad_scalar_width(out_cmd)) {
                        if (out_cmd_invalid) {
                            *out_cmd_invalid = 1;
                        } else {
                            rc = -2;
                            goto fail_cleanup;
                        }
                    }
                    uint16_t ds_type = read_u16_le_mem(dst->value);
                    cmd_done = 1;
                    need_ds = (ds_type != 0x0101u);
                    if (!need_ds) {
                        if (pos != pdu.len) {
                            rc = -2;
                            goto fail_cleanup;
                        }
                        free(pdu.data);
                        free(cmd_buf.data);
                        return 0;
                    }
                }
            } else {
                if (!allow_release_rq || !cmd_done || !need_ds ||
                    flen > MAX_DIMSE_BYTES ||
                    out_ds_bytes->len > MAX_DIMSE_BYTES - flen ||
                    buf_append(out_ds_bytes, frag, flen) != 0) {
                    rc = -2;
                    goto fail_cleanup;
                }
                if (is_last) {
                    if (pos != pdu.len) {
                        rc = -2;
                        goto fail_cleanup;
                    }
                    *out_has_ds = 1;
                    free(pdu.data);
                    free(cmd_buf.data);
                    return 0;
                }
            }
        }
        if (pos != pdu.len) {
            rc = -2;
            goto fail_cleanup;
        }
    }

fail_cleanup:
    free_dataset_tags_locked(out_cmd);
    free(pdu.data);
    free(cmd_buf.data);
    return rc;
}

static uint16_t cmd_get_u16(const DicomDataset* cmd, uint16_t elem, uint16_t def) {
    const DicomTag* t = find_tag_locked(cmd, 0x0000u, elem);
    if (!t || !t->value || t->len != 2u) return def;
    return read_u16_le_mem(t->value);
}

static const char* cmd_get_str(const DicomDataset* cmd, uint16_t elem) {
    const DicomTag* t = find_tag_locked(cmd, 0x0000u, elem);
    if (!t || !t->value) return "";
    return t->value;
}

typedef struct {
    uint8_t pc_id;
    int explicit_vr;
    char abstract_syntax[65];
} ScpContextInfo;

static void scp_handle_connection(DimseServerSlot* srv, int cfd) {
    if (set_nonblocking_and_nosigpipe(cfd) != 0) {
        close(cfd);
        return;
    }
    DimseTransport t;
    memset(&t, 0, sizeof(t));
    t.fd = cfd;
    t.wake_fd = srv->wake_pipe[0];
    int64_t deadline = now_ms() + 15000LL;

#if !defined(SALUS_PACS_NO_TLS)
    if (srv->tls_enabled) {
        SSL* ssl = SSL_new(srv->tls_ctx);
        if (!ssl || SSL_set_fd(ssl, cfd) != 1) {
            if (ssl) SSL_free(ssl);
            transport_close(&t);
            return;
        }
        t.ssl = ssl;
        while (1) {
            if (now_ms() >= deadline) {
                transport_close(&t);
                return;
            }
            ERR_clear_error();
            int rc = SSL_accept(ssl);
            if (rc == 1) break;
            int err = SSL_get_error(ssl, rc);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw_stop(cfd, err == SSL_ERROR_WANT_WRITE, deadline, t.wake_fd) != 0) {
                    transport_close(&t);
                    return;
                }
                continue;
            }
            transport_close(&t);
            return;
        }
    }
#endif

    ByteBuf rq_body = {NULL, 0u, 0u};
    uint8_t ptype = 0u;
    int rq_rx = read_pdu(&t, &ptype, &rq_body, deadline);
    if (rq_rx != 0 || ptype != 0x01u || rq_body.len < 68u) {
        if (rq_rx == -2 || (rq_rx == 0 && (ptype != 0x01u || rq_body.len < 68u))) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(&t, 0x07u, ab, deadline);
        }
        free(rq_body.data);
        transport_close(&t);
        return;
    }

    char called_ae[17], calling_ae[17];
    int rq_malformed = (read_u16_be_mem(rq_body.data) != 0x0001u) ? 1 : 0;
    if (decode_trimmed_ae(rq_body.data + 4u, called_ae) != 0 ||
        decode_trimmed_ae(rq_body.data + 20u, calling_ae) != 0) {
        rq_malformed = 1;
    }

    ScpContextInfo* pc_map = (ScpContextInfo*)calloc(256u, sizeof(ScpContextInfo));
    if (!pc_map) {
        uint8_t ab[4] = {0u, 0u, 2u, 0u};
        (void)send_simple_pdu(&t, 0x07u, ab, deadline);
        free(rq_body.data);
        transport_close(&t);
        return;
    }
    uint8_t seen_pc[256];
    uint8_t allowed_pc[256];
    memset(seen_pc, 0, sizeof(seen_pc));
    memset(allowed_pc, 0, sizeof(allowed_pc));
    uint32_t peer_max_pdu = DEFAULT_MAX_PDU_SIZE;

    ByteBuf ac_var = {NULL, 0u, 0u};
    size_t acl = strlen(kDicomAppContextUid);
    uint8_t ahdr[2] = {0x10u, 0x00u};
    (void)buf_append(&ac_var, ahdr, 2u);
    (void)buf_append_be16(&ac_var, (uint16_t)acl);
    (void)buf_append(&ac_var, kDicomAppContextUid, acl);

    size_t pos = 68u;
    int any_accepted = 0;
    int dup_pc_seen = 0;
    size_t app_ctx_count = 0u;
    size_t max_pdu_count = 0u;
    char app_uid[80];
    app_uid[0] = '\0';
    while (!rq_malformed && pos < rq_body.len) {
        if (rq_body.len - pos < 4u) {
            rq_malformed = 1;
            break;
        }
        uint8_t itype = rq_body.data[pos];
        uint16_t ilen = read_u16_be_mem(rq_body.data + pos + 2u);
        pos += 4u;
        if (ilen > rq_body.len - pos) {
            rq_malformed = 1;
            break;
        }
        const uint8_t* item = rq_body.data + pos;
        if (itype == 0x10u) {
            ++app_ctx_count;
            if (app_ctx_count != 1u || ilen == 0u || ilen > 64u ||
                normalize_uid_bytes_copy((const char*)item, (size_t)ilen, app_uid, sizeof(app_uid)) <= 0 ||
                !is_valid_uid_str(app_uid)) {
                rq_malformed = 1;
                break;
            }
        } else if (itype == 0x20u) {
            if (ilen < 4u) {
                rq_malformed = 1;
                break;
            }
            uint8_t pc_id = item[0];
            char abs_uid[65] = {0};
            int has_exp = 0, has_imp = 0;
            size_t abs_count = 0u;
            size_t ts_count = 0u;
            size_t spos = 4u;
            while (spos < (size_t)ilen) {
                if ((size_t)ilen - spos < 4u) {
                    rq_malformed = 1;
                    break;
                }
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) {
                    rq_malformed = 1;
                    break;
                }
                if (stype == 0x30u) {
                    ++abs_count;
                    if (abs_count != 1u || slen == 0u || slen > 64u ||
                        normalize_uid_bytes_copy((const char*)(item + spos), (size_t)slen,
                                                 abs_uid, sizeof(abs_uid)) <= 0 ||
                        !is_valid_uid_str(abs_uid)) {
                        rq_malformed = 1;
                        break;
                    }
                } else if (stype == 0x40u) {
                    char ts_tmp[65];
                    ++ts_count;
                    if (slen == 0u || slen > 64u ||
                        normalize_uid_bytes_copy((const char*)(item + spos), (size_t)slen,
                                                 ts_tmp, sizeof(ts_tmp)) <= 0 ||
                        !is_valid_uid_str(ts_tmp)) {
                        rq_malformed = 1;
                        break;
                    }
                    if (strcmp(ts_tmp, kDicomTsExplicitLe) == 0) has_exp = 1;
                    else if (strcmp(ts_tmp, kDicomTsImplicitLe) == 0) has_imp = 1;
                }
                spos += slen;
            }
            if (rq_malformed || spos != (size_t)ilen || abs_count != 1u || ts_count == 0u) {
                rq_malformed = 1;
                break;
            }
            int sop_ok = (strcmp(abs_uid, kDicomVerificationSop) == 0) ||
                         (srv->has_store && is_supported_storage_sop(abs_uid));
            if (seen_pc[pc_id] != 0u) dup_pc_seen = 1;
            int valid_pc_id = (pc_id != 0u) && ((pc_id & 1u) == 1u) && (seen_pc[pc_id] == 0u);
            seen_pc[pc_id] = 1u;
            uint8_t res_code = 0u;
            const char* chosen_ts = kDicomTsExplicitLe;
            if (!valid_pc_id) {
                res_code = 1u;
            } else if (!sop_ok) {
                res_code = 3u;
            } else if (has_exp) {
                chosen_ts = kDicomTsExplicitLe;
                pc_map[pc_id].pc_id = pc_id;
                pc_map[pc_id].explicit_vr = 1;
                snprintf(pc_map[pc_id].abstract_syntax, sizeof(pc_map[pc_id].abstract_syntax), "%s", abs_uid);
                allowed_pc[pc_id] = 1u;
                any_accepted = 1;
            } else if (has_imp) {
                chosen_ts = kDicomTsImplicitLe;
                pc_map[pc_id].pc_id = pc_id;
                pc_map[pc_id].explicit_vr = 0;
                snprintf(pc_map[pc_id].abstract_syntax, sizeof(pc_map[pc_id].abstract_syntax), "%s", abs_uid);
                allowed_pc[pc_id] = 1u;
                any_accepted = 1;
            } else {
                res_code = 4u;
            }
            size_t tlen = strlen(chosen_ts);
            uint16_t pclen = (uint16_t)(4u + 4u + tlen);
            uint8_t pchdr[2] = {0x21u, 0x00u};
            uint8_t pcbody[4] = {pc_id, 0u, res_code, 0u};
            uint8_t tshdr[2] = {0x40u, 0x00u};
            (void)buf_append(&ac_var, pchdr, 2u);
            (void)buf_append_be16(&ac_var, pclen);
            (void)buf_append(&ac_var, pcbody, 4u);
            (void)buf_append(&ac_var, tshdr, 2u);
            (void)buf_append_be16(&ac_var, (uint16_t)tlen);
            (void)buf_append(&ac_var, chosen_ts, tlen);
        } else if (itype == 0x50u) {
            size_t spos = 0u;
            while (spos < (size_t)ilen) {
                if ((size_t)ilen - spos < 4u) {
                    rq_malformed = 1;
                    break;
                }
                uint8_t stype = item[spos];
                uint16_t slen = read_u16_be_mem(item + spos + 2u);
                spos += 4u;
                if (slen > (size_t)ilen - spos) {
                    rq_malformed = 1;
                    break;
                }
                if (stype == 0x51u) {
                    ++max_pdu_count;
                    if (max_pdu_count != 1u || slen != 4u) {
                        rq_malformed = 1;
                        break;
                    }
                    uint32_t m = read_u32_be_mem(item + spos);
                    if (m > 0u && m < 16u) {
                        rq_malformed = 1;
                        break;
                    }
                    if (m >= 16u && m <= MAX_DIMSE_BYTES) peer_max_pdu = m;
                }
                spos += slen;
            }
            if (rq_malformed || spos != (size_t)ilen) {
                rq_malformed = 1;
                break;
            }
        }
        pos += ilen;
    }
    free(rq_body.data);

    if (rq_malformed || pos != rq_body.len || app_ctx_count != 1u) {
        uint8_t ab[4] = {0u, 0u, 2u, 6u};
        (void)send_simple_pdu(&t, 0x07u, ab, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    if (strcmp(app_uid, kDicomAppContextUid) != 0) {
        uint8_t rj[4] = {0u, 1u, 1u, 2u};
        (void)send_simple_pdu(&t, 0x03u, rj, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    if (strcmp(called_ae, srv->ae_title) != 0) {
        uint8_t rj[4] = {0u, 1u, 1u, 7u};
        (void)send_simple_pdu(&t, 0x03u, rj, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    if (dup_pc_seen || !any_accepted) {
        uint8_t rj[4] = {0u, 1u, 1u, 1u};
        (void)send_simple_pdu(&t, 0x03u, rj, deadline);
        free(ac_var.data);
        free(pc_map);
        transport_close(&t);
        return;
    }

    size_t uidlen = strlen(kSalusImplUid);
    size_t vlen = strlen(kSalusImplVer);
    uint16_t uilen = (uint16_t)(8u + 4u + uidlen + 4u + vlen);
    uint8_t uihdr[2] = {0x50u, 0x00u}, mlhdr[4] = {0x51u, 0x00u, 0x00u, 0x04u};
    uint8_t ichdr[2] = {0x52u, 0x00u}, ivhdr[2] = {0x55u, 0x00u};
    (void)buf_append(&ac_var, uihdr, 2u);
    (void)buf_append_be16(&ac_var, uilen);
    (void)buf_append(&ac_var, mlhdr, 4u);
    (void)buf_append_be32(&ac_var, DEFAULT_MAX_PDU_SIZE);
    (void)buf_append(&ac_var, ichdr, 2u);
    (void)buf_append_be16(&ac_var, (uint16_t)uidlen);
    (void)buf_append(&ac_var, kSalusImplUid, uidlen);
    (void)buf_append(&ac_var, ivhdr, 2u);
    (void)buf_append_be16(&ac_var, (uint16_t)vlen);
    (void)buf_append(&ac_var, kSalusImplVer, vlen);

    ByteBuf ac_pdu = {NULL, 0u, 0u};
    uint32_t ac_len = (uint32_t)(68u + ac_var.len);
    uint8_t actop[6] = {0x02u, 0x00u, 0u, 0u, 0u, 0u};
    actop[2] = (uint8_t)((ac_len >> 24) & 0xFFu);
    actop[3] = (uint8_t)((ac_len >> 16) & 0xFFu);
    actop[4] = (uint8_t)((ac_len >> 8) & 0xFFu);
    actop[5] = (uint8_t)(ac_len & 0xFFu);
    uint8_t proto[4] = {0x00u, 0x01u, 0x00u, 0x00u};
    uint8_t called_pad[16], calling_pad[16], zeros[32];
    encode_padded_ae(called_pad, called_ae);
    encode_padded_ae(calling_pad, calling_ae);
    memset(zeros, 0, sizeof(zeros));
    if (buf_append(&ac_pdu, actop, 6u) != 0 || buf_append(&ac_pdu, proto, 4u) != 0 ||
        buf_append(&ac_pdu, called_pad, 16u) != 0 || buf_append(&ac_pdu, calling_pad, 16u) != 0 ||
        buf_append(&ac_pdu, zeros, 32u) != 0 || buf_append(&ac_pdu, ac_var.data, ac_var.len) != 0 ||
        transport_write_all(&t, ac_pdu.data, ac_pdu.len, deadline) != 0) {
        free(ac_var.data);
        free(ac_pdu.data);
        free(pc_map);
        transport_close(&t);
        return;
    }
    free(ac_var.data);
    free(ac_pdu.data);

    uint32_t send_pdu_limit = peer_max_pdu < DEFAULT_MAX_PDU_SIZE ? peer_max_pdu : DEFAULT_MAX_PDU_SIZE;

    while (!scp_stop_requested(srv)) {
        uint8_t rx_pc = 0u;
        DicomDataset cmd;
        ByteBuf ds_bytes = {NULL, 0u, 0u};
        int has_ds = 0;
        int cmd_invalid = 0;
        memset(&cmd, 0, sizeof(cmd));
        int rx = receive_dimse_message(&t, allowed_pc, &rx_pc, &cmd, &ds_bytes, &has_ds, &cmd_invalid, 1, now_ms() + 15000LL);
        if (rx != 0) {
            if (rx == -3) {
                uint8_t ab[4] = {0u, 0u, 2u, 6u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            } else if (rx == -2) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            }
            free(ds_bytes.data);
            break;
        }
        if (rx_pc == 0u || pc_map[rx_pc].pc_id != rx_pc) {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            free_dataset_tags_locked(&cmd);
            free(ds_bytes.data);
            break;
        }
        uint16_t cf = cmd_get_u16(&cmd, 0x0100u, 0u);
        const DicomTag* mid_tag = find_tag_locked(&cmd, 0x0000u, 0x0110u);
        const int has_valid_mid = (mid_tag && mid_tag->value && mid_tag->len == 2u);
        uint16_t msg_id = has_valid_mid ? read_u16_le_mem(mid_tag->value) : 0u;
        const char* sop_cls = cmd_get_str(&cmd, 0x0002u);

        if (cf == 0x0030u && !has_ds) { /* C-ECHO-RQ */
            if (!has_valid_mid) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
                free_dataset_tags_locked(&cmd);
                free(ds_bytes.data);
                break;
            }
            const DicomTag* cls_cmd_tag = find_tag_locked(&cmd, 0x0000u, 0x0002u);
            char norm_cls[80];
            int norm_cls_ok = normalize_uid_bytes_copy(
                cls_cmd_tag ? cls_cmd_tag->value : NULL,
                cls_cmd_tag ? cls_cmd_tag->len : 0u,
                norm_cls, sizeof(norm_cls));
            const char* resp_cls = (norm_cls_ok > 0) ? norm_cls : sop_cls;
            uint16_t echo_st = 0xC000u;
            if (!cmd_invalid && norm_cls_ok > 0 && is_valid_uid_str(norm_cls)) {
                if (strcmp(pc_map[rx_pc].abstract_syntax, kDicomVerificationSop) != 0 ||
                    strcmp(norm_cls, kDicomVerificationSop) != 0) {
                    echo_st = 0x0122u;
                } else {
                    echo_st = 0x0000u;
                }
            }
            ByteBuf tail = {NULL, 0u, 0u}, rsp = {NULL, 0u, 0u};
            uint8_t cf_b[2], mid_b[2], dst_b[2], st_b[2];
            write_u16_le_mem(cf_b, 0x8030u);
            write_u16_le_mem(mid_b, msg_id);
            write_u16_le_mem(dst_b, 0x0101u);
            write_u16_le_mem(st_b, echo_st);
            (void)encode_cmd_elem(&tail, 0x0002u, "UI", resp_cls, strlen(resp_cls));
            (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0120u, "US", mid_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0900u, "US", st_b, 2u);
            (void)finish_command_set(&tail, &rsp);
            (void)send_pdata_fragments(&t, rx_pc, 1, rsp.data, rsp.len, send_pdu_limit, now_ms() + 10000LL);
            free(tail.data);
            free(rsp.data);
        } else if (cf == 0x0001u && srv->has_store && has_ds && pc_map[rx_pc].pc_id == rx_pc) {
            if (!has_valid_mid) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
                free_dataset_tags_locked(&cmd);
                free(ds_bytes.data);
                break;
            }
            const DicomTag* cls_cmd_tag = find_tag_locked(&cmd, 0x0000u, 0x0002u);
            const DicomTag* inst_cmd_tag = find_tag_locked(&cmd, 0x0000u, 0x1000u);
            const DicomTag* prio_tag = find_tag_locked(&cmd, 0x0000u, 0x0700u);
            const int has_valid_prio =
                (prio_tag && prio_tag->value && prio_tag->len == 2u &&
                 read_u16_le_mem(prio_tag->value) <= 2u);
            char norm_cls[80], norm_inst[80];
            int norm_cls_ok = normalize_uid_bytes_copy(
                cls_cmd_tag ? cls_cmd_tag->value : NULL,
                cls_cmd_tag ? cls_cmd_tag->len : 0u,
                norm_cls, sizeof(norm_cls));
            int norm_inst_ok = normalize_uid_bytes_copy(
                inst_cmd_tag ? inst_cmd_tag->value : NULL,
                inst_cmd_tag ? inst_cmd_tag->len : 0u,
                norm_inst, sizeof(norm_inst));
            const char* raw_inst = (inst_cmd_tag && inst_cmd_tag->value) ? inst_cmd_tag->value : "";
            const char* resp_cls = (norm_cls_ok > 0) ? norm_cls : sop_cls;
            const char* resp_inst = (norm_inst_ok > 0) ? norm_inst : raw_inst;
            uint16_t status_code = 0xC000u;
            int aborted_store = 0;
            if (!cmd_invalid && has_valid_prio &&
                ds_bytes.len > 0u && norm_cls_ok > 0 && norm_inst_ok > 0 &&
                is_valid_uid_str(norm_cls) && is_valid_uid_str(norm_inst)) {
                if (strcmp(norm_cls, pc_map[rx_pc].abstract_syntax) != 0 ||
                    !is_supported_storage_sop(norm_cls)) {
                    status_code = 0x0122u;
                } else {
                    DicomDataset rx_ds;
                    memset(&rx_ds, 0, sizeof(rx_ds));
                    SpanReader dr = {ds_bytes.data, ds_bytes.len, 0u};
                    int dup_uid = 0;
                    int dup_tag = 0;
                    int32_t drc = parse_dataset_span(&dr, pc_map[rx_pc].explicit_vr, 0, 0, 0,
                                                     &rx_ds, &dup_uid, &dup_tag);
                    if (drc != SALUS_PACS_OK) {
                        if (dup_uid) {
                            status_code = 0xA900u;
                        } else if (dup_tag) {
                            status_code = 0xC000u;
                        } else if (drc == SALUS_PACS_ERR_IO || drc == SALUS_PACS_ERR_FULL) {
                            status_code = 0xA700u;
                        } else {
                            aborted_store = 1;
                        }
                    } else {
                        const char* ts_uid = pc_map[rx_pc].explicit_vr ? kDicomTsExplicitLe : kDicomTsImplicitLe;
                        const DicomTag* ds_cls_tag = find_tag_locked(&rx_ds, 0x0008u, 0x0016u);
                        const DicomTag* ds_inst_tag = find_tag_locked(&rx_ds, 0x0008u, 0x0018u);
                        const int cls_bad_vr = (ds_cls_tag && !vr_eq(ds_cls_tag->vr, "UI"));
                        const int inst_bad_vr = (ds_inst_tag && !vr_eq(ds_inst_tag->vr, "UI"));
                        char ds_cls[80], ds_inst[80];
                        int ds_cls_rc = cls_bad_vr ? -1 : normalize_uid_bytes_copy(
                            ds_cls_tag ? ds_cls_tag->value : NULL,
                            ds_cls_tag ? ds_cls_tag->len : 0u,
                            ds_cls, sizeof(ds_cls));
                        int ds_inst_rc = inst_bad_vr ? -1 : normalize_uid_bytes_copy(
                            ds_inst_tag ? ds_inst_tag->value : NULL,
                            ds_inst_tag ? ds_inst_tag->len : 0u,
                            ds_inst, sizeof(ds_inst));
                        int uid_mismatch =
                            (ds_cls_rc < 0 || (ds_cls_rc > 0 && strcmp(ds_cls, norm_cls) != 0)) ||
                            (ds_inst_rc < 0 || (ds_inst_rc > 0 && strcmp(ds_inst, norm_inst) != 0));
                        if (uid_mismatch) {
                            status_code = 0xA900u;
                        } else {
                            int32_t ins_rc = SALUS_PACS_OK;
                            if (ds_cls_rc == 0) ins_rc = set_tag_locked(&rx_ds, "00080016", "UI", norm_cls);
                            if (ins_rc == SALUS_PACS_OK && ds_inst_rc == 0) {
                                ins_rc = set_tag_locked(&rx_ds, "00080018", "UI", norm_inst);
                            }
                            if (ins_rc != SALUS_PACS_OK) {
                                status_code = 0xA700u;
                            } else {
                                char* out_path = (char*)malloc(strlen(srv->store_dir) + strlen(norm_inst) + 8u);
                                if (!out_path) {
                                    status_code = 0xA700u;
                                } else {
                                    int conflict = 0;
                                    snprintf(out_path, strlen(srv->store_dir) + strlen(norm_inst) + 8u,
                                             "%s/%s.dcm", srv->store_dir, norm_inst);
                                    if (write_part10_non_overwriting_locked(&rx_ds, out_path, ts_uid, &conflict) == SALUS_PACS_OK) {
                                        pthread_mutex_lock(&srv->mu);
                                        srv->received_count += 1;
                                        pthread_mutex_unlock(&srv->mu);
                                        status_code = 0x0000u;
                                    } else if (conflict) {
                                        status_code = 0xC001u;
                                    } else {
                                        status_code = 0xA700u;
                                    }
                                    free(out_path);
                                }
                            }
                        }
                    }
                    free_dataset_tags_locked(&rx_ds);
                }
            }
            if (aborted_store) {
                uint8_t ab[4] = {0u, 0u, 2u, 2u};
                (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
                free_dataset_tags_locked(&cmd);
                free(ds_bytes.data);
                break;
            }
            ByteBuf tail = {NULL, 0u, 0u}, rsp = {NULL, 0u, 0u};
            uint8_t cf_b[2], mid_b[2], dst_b[2], st_b[2];
            write_u16_le_mem(cf_b, 0x8001u);
            write_u16_le_mem(mid_b, msg_id);
            write_u16_le_mem(dst_b, 0x0101u);
            write_u16_le_mem(st_b, status_code);
            (void)encode_cmd_elem(&tail, 0x0002u, "UI", resp_cls, strlen(resp_cls));
            (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0120u, "US", mid_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
            (void)encode_cmd_elem(&tail, 0x0900u, "US", st_b, 2u);
            if (resp_inst[0] != '\0') {
                (void)encode_cmd_elem(&tail, 0x1000u, "UI", resp_inst, strlen(resp_inst));
            }
            (void)finish_command_set(&tail, &rsp);
            (void)send_pdata_fragments(&t, rx_pc, 1, rsp.data, rsp.len, send_pdu_limit, now_ms() + 10000LL);
            free(tail.data);
            free(rsp.data);
        } else {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
            free_dataset_tags_locked(&cmd);
            free(ds_bytes.data);
            break;
        }
        free_dataset_tags_locked(&cmd);
        free(ds_bytes.data);
    }
    free(pc_map);
    transport_close(&t);
}

static int parse_bind_host(const char* raw_host, char* bare_buf, size_t bare_cap) {
    if (!raw_host || raw_host[0] == '\0' || !bare_buf || bare_cap < 4u) return 0;
    size_t n = strlen(raw_host);
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)raw_host[i];
        if (c <= 0x20u || c == 0x7Fu) return 0;
    }
    const char* start = raw_host;
    size_t len = n;
    int bracketed = 0;
    if (raw_host[0] == '[') {
        if (n <= 2u || raw_host[n - 1u] != ']') return 0;
        start = raw_host + 1;
        len = n - 2u;
        bracketed = 1;
    } else if (strchr(raw_host, '[') != NULL || strchr(raw_host, ']') != NULL) {
        return 0;
    }
    if (len == 0u || len >= bare_cap) return 0;
    memcpy(bare_buf, start, len);
    bare_buf[len] = '\0';
    if (strchr(bare_buf, '[') != NULL || strchr(bare_buf, ']') != NULL) return 0;

    char ip_only[512];
    const char* pct = strchr(bare_buf, '%');
    size_t ip_len = pct ? (size_t)(pct - bare_buf) : len;
    if (pct && pct[1] == '\0') return 0;
    if (ip_len == 0u || ip_len >= sizeof(ip_only)) return 0;
    memcpy(ip_only, bare_buf, ip_len);
    ip_only[ip_len] = '\0';

    struct in_addr ipv4;
    struct in6_addr ipv6;
    if (!bracketed && !pct && inet_pton(AF_INET, ip_only, &ipv4) == 1) return 1;
    if (inet_pton(AF_INET6, ip_only, &ipv6) == 1) return 1;
    if (bracketed || pct || strchr(bare_buf, ':') != NULL) return 0;
    return 1;
}

static void* scp_conn_worker(void* arg) {
    ScpConnArg* ca = (ScpConnArg*)arg;
    DimseServerSlot* srv = ca->srv;
    int cfd = ca->cfd;
    free(ca);
    scp_handle_connection(srv, cfd);
    pthread_mutex_lock(&srv->mu);
    srv->active_conns -= 1;
    pthread_cond_broadcast(&srv->conn_cv);
    pthread_mutex_unlock(&srv->mu);
    return NULL;
}

static void* scp_accept_loop(void* arg) {
    DimseServerSlot* srv = (DimseServerSlot*)arg;
    while (!scp_stop_requested(srv)) {
        struct pollfd pfds[2];
        pfds[0].fd = srv->listen_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = srv->wake_pipe[0];
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        int rc = poll(pfds, 2, 200);
        if (rc <= 0) continue;
        if (pfds[1].revents & POLLIN) break;
        if (pfds[0].revents & POLLIN) {
            int cfd = accept(srv->listen_fd, NULL, NULL);
            if (cfd < 0) continue;

            pthread_mutex_lock(&srv->mu);
            if (srv->stop_requested || srv->active_conns >= SALUS_PACS_MAX_SCP_CONCURRENCY) {
                pthread_mutex_unlock(&srv->mu);
                close(cfd);
                continue;
            }
            srv->active_conns += 1;
            pthread_mutex_unlock(&srv->mu);

            ScpConnArg* ca = (ScpConnArg*)malloc(sizeof(ScpConnArg));
            pthread_attr_t attr;
            if (!ca || pthread_attr_init(&attr) != 0) {
                free(ca);
                pthread_mutex_lock(&srv->mu);
                srv->active_conns -= 1;
                pthread_cond_broadcast(&srv->conn_cv);
                pthread_mutex_unlock(&srv->mu);
                close(cfd);
                continue;
            }
            (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            ca->srv = srv;
            ca->cfd = cfd;
            pthread_t worker_th;
            int prc = pthread_create(&worker_th, &attr, scp_conn_worker, ca);
            (void)pthread_attr_destroy(&attr);
            if (prc != 0) {
                free(ca);
                pthread_mutex_lock(&srv->mu);
                srv->active_conns -= 1;
                pthread_cond_broadcast(&srv->conn_cv);
                pthread_mutex_unlock(&srv->mu);
                close(cfd);
            }
        }
    }
    return NULL;
}

static int32_t start_scp_common(const char* bind_host, const char* ae_title, int32_t port, const char* store_dir,
                                int use_tls, const char* cert_pem, const char* key_pem, const char* ca_pem) {
    char bare_host[512];
    if (!parse_bind_host(bind_host, bare_host, sizeof(bare_host)) ||
        !is_valid_ae(ae_title) || port < 0 || port > 65535) {
        return SALUS_PACS_ERR_INVALID;
    }
    int has_store = (store_dir && store_dir[0] != '\0');
    if (has_store) {
        struct stat st;
        if (strlen(store_dir) >= 1024u || stat(store_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
            return SALUS_PACS_ERR_INVALID;
        }
    }
    if (use_tls) {
#if defined(SALUS_PACS_NO_TLS)
        (void)cert_pem; (void)key_pem; (void)ca_pem;
        return SALUS_PACS_ERR_IO;
#else
        if (!cert_pem || !*cert_pem || !key_pem || !*key_pem) return SALUS_PACS_ERR_INVALID;
#endif
    }

#if !defined(SALUS_PACS_NO_TLS)
    SSL_CTX* tls_ctx = NULL;
    if (use_tls) {
        tls_ctx = SSL_CTX_new(TLS_server_method());
        if (!tls_ctx) return SALUS_PACS_ERR_IO;
        if (SSL_CTX_set_min_proto_version(tls_ctx, TLS1_3_VERSION) != 1 ||
            SSL_CTX_use_certificate_chain_file(tls_ctx, cert_pem) != 1 ||
            SSL_CTX_use_PrivateKey_file(tls_ctx, key_pem, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(tls_ctx) != 1) {
            SSL_CTX_free(tls_ctx);
            return SALUS_PACS_ERR_INVALID;
        }
        if (ca_pem && *ca_pem) {
            if (SSL_CTX_load_verify_locations(tls_ctx, ca_pem, NULL) != 1) {
                SSL_CTX_free(tls_ctx);
                return SALUS_PACS_ERR_INVALID;
            }
            SSL_CTX_set_verify(tls_ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
        }
    }
#endif

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;
    if (getaddrinfo(bare_host, port_str, &hints, &res) != 0 || !res) {
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }

    int lfd = -1;
    for (struct addrinfo* rp = res; rp != NULL; rp = rp->ai_next) {
        int sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd < 0) continue;
        int yes = 1;
        (void)setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(sfd, rp->ai_addr, rp->ai_addrlen) == 0 && listen(sfd, 32) == 0) {
            lfd = sfd;
            break;
        }
        close(sfd);
    }
    freeaddrinfo(res);
    if (lfd < 0) {
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }

    struct sockaddr_storage bound_addr;
    socklen_t alen = sizeof(bound_addr);
    if (getsockname(lfd, (struct sockaddr*)&bound_addr, &alen) != 0) {
        close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }
    int32_t bound_port = 0;
    if (bound_addr.ss_family == AF_INET) {
        bound_port = (int32_t)ntohs(((const struct sockaddr_in*)&bound_addr)->sin_port);
    } else if (bound_addr.ss_family == AF_INET6) {
        bound_port = (int32_t)ntohs(((const struct sockaddr_in6*)&bound_addr)->sin6_port);
    } else {
        close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }
    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) {
        close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }

    pthread_mutex_lock(&g_srv_mu);
    int found = -1;
    for (int i = 0; i < MAX_SERVERS; ++i) {
        if (!g_srv[i].in_use) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        pthread_mutex_unlock(&g_srv_mu);
        close(fds[0]); close(fds[1]); close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_FULL;
    }
    DimseServerSlot* s = &g_srv[found];
    uint32_t next_gen = (s->gen & 0x7FFFFFu) + 1u;
    if (next_gen == 0u || next_gen > 0x7FFFFFu) next_gen = 1u;
    memset(s, 0, sizeof(*s));
    s->in_use = 1;
    s->gen = next_gen;
    snprintf(s->ae_title, sizeof(s->ae_title), "%s", ae_title);
    if (has_store) snprintf(s->store_dir, sizeof(s->store_dir), "%s", store_dir);
    s->has_store = has_store;
    s->tls_enabled = use_tls;
    s->listen_fd = lfd;
    s->wake_pipe[0] = fds[0];
    s->wake_pipe[1] = fds[1];
    s->port = bound_port;
    s->stop_requested = 0;
    s->active_conns = 0;
    s->received_count = 0;
#if !defined(SALUS_PACS_NO_TLS)
    s->tls_ctx = tls_ctx;
#endif
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->conn_cv, NULL);
    int32_t handle = encode_srv_handle(found, next_gen);
    if (pthread_create(&s->thread, NULL, scp_accept_loop, s) != 0) {
        pthread_cond_destroy(&s->conn_cv);
        pthread_mutex_destroy(&s->mu);
        s->in_use = 0;
        pthread_mutex_unlock(&g_srv_mu);
        close(fds[0]); close(fds[1]); close(lfd);
#if !defined(SALUS_PACS_NO_TLS)
        if (tls_ctx) SSL_CTX_free(tls_ctx);
#endif
        return SALUS_PACS_ERR_IO;
    }
    pthread_mutex_unlock(&g_srv_mu);
    (void)pthread_once(&g_srv_atexit_once, register_srv_atexit_once);
    return handle;
}

int32_t salus_rt_dimse_echo_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port) {
    return start_scp_common(bind_host, ae_title, port, "", 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_echo_scp_start(const char* ae_title, int32_t port) {
    return start_scp_common("127.0.0.1", ae_title, port, "", 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_store_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port,
                                            const char* store_dir) {
    return start_scp_common(bind_host, ae_title, port, store_dir, 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_store_scp_start(const char* ae_title, int32_t port, const char* store_dir) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, 0, NULL, NULL, NULL);
}

int32_t salus_rt_dimse_store_scp_start_tls_bind(const char* bind_host, const char* ae_title, int32_t port,
                                                const char* store_dir,
                                                const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common(bind_host, ae_title, port, store_dir, 1, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_store_scp_start_tls(const char* ae_title, int32_t port, const char* store_dir,
                                           const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, 1, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_scp_port(int32_t server_handle) {
    pthread_mutex_lock(&g_srv_mu);
    DimseServerSlot* s = get_srv_locked(server_handle);
    int32_t p = s ? s->port : SALUS_PACS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_srv_mu);
    return p;
}

int32_t salus_rt_dimse_scp_received_count(int32_t server_handle) {
    pthread_mutex_lock(&g_srv_mu);
    DimseServerSlot* s = get_srv_locked(server_handle);
    if (!s) {
        pthread_mutex_unlock(&g_srv_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    pthread_mutex_lock(&s->mu);
    int32_t c = s->received_count;
    pthread_mutex_unlock(&s->mu);
    pthread_mutex_unlock(&g_srv_mu);
    return c;
}

int32_t salus_rt_dimse_scp_stop(int32_t server_handle) {
    pthread_mutex_lock(&g_srv_mu);
    DimseServerSlot* s = get_srv_locked(server_handle);
    if (!s) {
        pthread_mutex_unlock(&g_srv_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    uint32_t prev_gen = s->gen;
    pthread_mutex_lock(&s->mu);
    s->stop_requested = 1;
    pthread_mutex_unlock(&s->mu);
    const char wake = 'x';
    if (write(s->wake_pipe[1], &wake, 1) < 0) {}
    pthread_t th = s->thread;
    /* Mark closing immediately to prevent ABA reuse while joining without releasing slot early */
    s->closing = 1;
    pthread_mutex_unlock(&g_srv_mu);

    (void)pthread_join(th, NULL);

    pthread_mutex_lock(&s->mu);
    while (s->active_conns > 0) {
        pthread_cond_wait(&s->conn_cv, &s->mu);
    }
    pthread_mutex_unlock(&s->mu);

    pthread_mutex_lock(&g_srv_mu);
    close(s->listen_fd);
    close(s->wake_pipe[0]);
    close(s->wake_pipe[1]);
#if !defined(SALUS_PACS_NO_TLS)
    if (s->tls_ctx) SSL_CTX_free(s->tls_ctx);
#endif
    pthread_cond_destroy(&s->conn_cv);
    pthread_mutex_destroy(&s->mu);
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_srv_mu);
    return SALUS_PACS_OK;
}

int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle) {
    return salus_rt_dimse_scp_stop(server_handle);
}

static void pacs_stop_all_servers_atexit(void) {
    for (int i = 0; i < MAX_SERVERS; ++i) {
        int32_t handle = 0;
        pthread_mutex_lock(&g_srv_mu);
        if (g_srv[i].in_use && !g_srv[i].closing && g_srv[i].gen > 0u) {
            handle = encode_srv_handle(i, g_srv[i].gen);
        }
        pthread_mutex_unlock(&g_srv_mu);
        if (handle > 0) {
            (void)salus_rt_dimse_scp_stop(handle);
        }
    }
}

static int scu_connect_assoc(const char* host, int32_t port,
                             const char* calling_ae, const char* called_ae,
                             const char* abstract_uid,
                             int use_tls, const char* ca_pem,
                             const char* client_cert_pem, const char* client_key_pem,
                             int64_t deadline,
                             DimseTransport* out_t, char out_ts[65], uint32_t* out_max_pdu) {
    if (!host || !*host || !is_valid_ae(calling_ae) || !is_valid_ae(called_ae) ||
        port <= 0 || port > 65535) {
        return SALUS_PACS_ERR_INVALID;
    }
    char bare_host[512];
    if (!parse_bind_host(host, bare_host, sizeof(bare_host))) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (use_tls) {
#if defined(SALUS_PACS_NO_TLS)
        (void)ca_pem; (void)client_cert_pem; (void)client_key_pem;
        return SALUS_PACS_ERR_IO;
#else
        if (!ca_pem || !*ca_pem) return SALUS_PACS_ERR_INVALID;
        int has_cert = (client_cert_pem && *client_cert_pem);
        int has_key = (client_key_pem && *client_key_pem);
        if (has_cert != has_key) return SALUS_PACS_ERR_INVALID;
#endif
    }

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", port);
    if (getaddrinfo(bare_host, port_s, &hints, &res) != 0 || !res) {
        return SALUS_PACS_ERR_IO;
    }

    int fd = -1;
    for (struct addrinfo* rp = res; rp != NULL; rp = rp->ai_next) {
        int sfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd < 0) continue;
        if (set_nonblocking_and_nosigpipe(sfd) != 0) {
            close(sfd);
            continue;
        }
        int crc = connect(sfd, rp->ai_addr, rp->ai_addrlen);
        if (crc == 0) {
            fd = sfd;
            break;
        }
        if (errno == EINPROGRESS) {
            if (wait_fd_rw(sfd, 1, deadline) == 0) {
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (getsockopt(sfd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) {
                    fd = sfd;
                    break;
                }
            }
        }
        close(sfd);
    }
    freeaddrinfo(res);
    if (fd < 0) return SALUS_PACS_ERR_IO;

    memset(out_t, 0, sizeof(*out_t));
    out_t->fd = fd;
    out_t->wake_fd = -1;

#if !defined(SALUS_PACS_NO_TLS)
    if (use_tls) {
        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) {
            transport_close(out_t);
            return SALUS_PACS_ERR_IO;
        }
        if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1 ||
            SSL_CTX_load_verify_locations(ctx, ca_pem, NULL) != 1) {
            SSL_CTX_free(ctx);
            transport_close(out_t);
            return SALUS_PACS_ERR_INVALID;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        if (client_cert_pem && *client_cert_pem) {
            if (SSL_CTX_use_certificate_chain_file(ctx, client_cert_pem) != 1 ||
                SSL_CTX_use_PrivateKey_file(ctx, client_key_pem, SSL_FILETYPE_PEM) != 1 ||
                SSL_CTX_check_private_key(ctx) != 1) {
                SSL_CTX_free(ctx);
                transport_close(out_t);
                return SALUS_PACS_ERR_INVALID;
            }
        }
        SSL* ssl = SSL_new(ctx);
        if (!ssl || SSL_set_fd(ssl, fd) != 1) {
            if (ssl) SSL_free(ssl);
            SSL_CTX_free(ctx);
            transport_close(out_t);
            return SALUS_PACS_ERR_IO;
        }
        unsigned char ipbuf[16];
        int is_ip = (inet_pton(AF_INET, bare_host, ipbuf) == 1 || inet_pton(AF_INET6, bare_host, ipbuf) == 1);
        if (!is_ip) (void)SSL_set_tlsext_host_name(ssl, bare_host);
        int id_ok = is_ip ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), bare_host)
                          : X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), bare_host, 0);
        if (id_ok != 1) {
            SSL_free(ssl);
            SSL_CTX_free(ctx);
            transport_close(out_t);
            return SALUS_PACS_ERR_INVALID;
        }
        out_t->ctx = ctx;
        out_t->ssl = ssl;
        while (1) {
            if (now_ms() >= deadline) {
                transport_close(out_t);
                return SALUS_PACS_ERR_IO;
            }
            ERR_clear_error();
            int rc = SSL_connect(ssl);
            if (rc == 1) break;
            int err = SSL_get_error(ssl, rc);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (wait_fd_rw(fd, err == SSL_ERROR_WANT_WRITE, deadline) != 0) {
                    transport_close(out_t);
                    return SALUS_PACS_ERR_IO;
                }
                continue;
            }
            transport_close(out_t);
            return SALUS_PACS_ERR_IO;
        }
    }
#endif

    ByteBuf rq = {NULL, 0u, 0u}, ac = {NULL, 0u, 0u};
    if (build_assoc_rq(calling_ae, called_ae, abstract_uid, &rq) != 0 ||
        transport_write_all(out_t, rq.data, rq.len, deadline) != 0) {
        free(rq.data);
        transport_close(out_t);
        return SALUS_PACS_ERR_IO;
    }
    free(rq.data);
    uint8_t ptype = 0u;
    int ac_rx = read_pdu(out_t, &ptype, &ac, deadline);
    if (ac_rx != 0 || ptype != 0x02u ||
        parse_assoc_ac(ac.data, ac.len, 1u, out_ts, out_max_pdu) != 0) {
        if (ac_rx == -2) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(out_t, 0x07u, ab, deadline);
        }
        free(ac.data);
        transport_close(out_t);
        return SALUS_PACS_ERR_IO;
    }
    free(ac.data);
    return SALUS_PACS_OK;
}

static void scu_release_and_close(DimseTransport* t, int64_t deadline_ms) {
    uint8_t z[4] = {0u, 0u, 0u, 0u};
    if (send_simple_pdu(t, 0x05u, z, deadline_ms) == 0) {
        ByteBuf rp = {NULL, 0u, 0u};
        uint8_t ptype = 0u;
        (void)read_pdu(t, &ptype, &rp, deadline_ms);
        free(rp.data);
    }
    transport_close(t);
}

static int validate_scu_response_cmd(const DicomDataset* rsp_cmd, uint16_t expected_cf,
                                     uint16_t expected_msg_id, const char* expected_sop_cls,
                                     const char* expected_sop_inst) {
    const DicomTag* cf_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0100u);
    const DicomTag* dst_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0800u);
    const DicomTag* mid_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0120u);
    const DicomTag* st_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0900u);
    if (!cf_tag || cf_tag->len != 2u || !dst_tag || dst_tag->len != 2u ||
        !mid_tag || mid_tag->len != 2u || !st_tag || st_tag->len != 2u) {
        return -1;
    }
    uint16_t rsp_cf = read_u16_le_mem(cf_tag->value);
    uint16_t rsp_mid = read_u16_le_mem(mid_tag->value);
    uint16_t rsp_st = read_u16_le_mem(st_tag->value);
    if (rsp_cf != expected_cf || rsp_mid != expected_msg_id || rsp_st != 0x0000u) return -1;

    const DicomTag* cls_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x0002u);
    if (cls_tag) {
        char norm_cls[80];
        if (normalize_uid_bytes_copy(cls_tag->value, cls_tag->len, norm_cls, sizeof(norm_cls)) <= 0 ||
            strcmp(norm_cls, expected_sop_cls) != 0) {
            return -1;
        }
    }
    if (expected_sop_inst) {
        const DicomTag* inst_tag = find_tag_locked(rsp_cmd, 0x0000u, 0x1000u);
        if (inst_tag) {
            char norm_inst[80];
            if (normalize_uid_bytes_copy(inst_tag->value, inst_tag->len, norm_inst, sizeof(norm_inst)) <= 0 ||
                strcmp(norm_inst, expected_sop_inst) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int32_t scu_c_echo_impl(const char* host, int32_t port,
                               const char* calling_ae, const char* called_ae,
                               int use_tls, const char* ca_pem,
                               const char* client_cert_pem, const char* client_key_pem,
                               int32_t timeout_ms) {
    if (timeout_ms <= 0) return SALUS_PACS_ERR_INVALID;
    int64_t deadline = now_ms() + (int64_t)timeout_ms;
    DimseTransport t;
    char ts_uid[65];
    uint32_t max_pdu = DEFAULT_MAX_PDU_SIZE;
    int32_t crc = scu_connect_assoc(host, port, calling_ae, called_ae, kDicomVerificationSop,
                                    use_tls, ca_pem, client_cert_pem, client_key_pem,
                                    deadline, &t, ts_uid, &max_pdu);
    if (crc != SALUS_PACS_OK) return crc;

    ByteBuf tail = {NULL, 0u, 0u}, cmd_rq = {NULL, 0u, 0u}, ds_rx = {NULL, 0u, 0u};
    uint8_t cf_b[2], mid_b[2], dst_b[2];
    write_u16_le_mem(cf_b, 0x0030u);
    write_u16_le_mem(mid_b, 1u);
    write_u16_le_mem(dst_b, 0x0101u);
    (void)encode_cmd_elem(&tail, 0x0002u, "UI", kDicomVerificationSop, strlen(kDicomVerificationSop));
    (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0110u, "US", mid_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
    (void)finish_command_set(&tail, &cmd_rq);
    free(tail.data);

    if (send_pdata_fragments(&t, 1u, 1, cmd_rq.data, cmd_rq.len, max_pdu, deadline) != 0) {
        free(cmd_rq.data);
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }
    free(cmd_rq.data);

    uint8_t allowed_pc[256];
    memset(allowed_pc, 0, sizeof(allowed_pc));
    allowed_pc[1u] = 1u;
    uint8_t rx_pc = 0u;
    DicomDataset rsp_cmd;
    int has_ds = 0;
    int cmd_invalid = 0;
    memset(&rsp_cmd, 0, sizeof(rsp_cmd));
    int rx = receive_dimse_message(&t, allowed_pc, &rx_pc, &rsp_cmd, &ds_rx, &has_ds, &cmd_invalid, 0, deadline);
    if (rx != 0 || cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u) {
        if (rx == -3) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        } else if (rx == -2 || (rx == 0 && (cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u))) {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        }
        free_dataset_tags_locked(&rsp_cmd);
        free(ds_rx.data);
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }
    free(ds_rx.data);
    int ok = (validate_scu_response_cmd(&rsp_cmd, 0x8030u, 1u, kDicomVerificationSop, NULL) == 0);
    free_dataset_tags_locked(&rsp_cmd);
    scu_release_and_close(&t, deadline);
    return ok ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
}

static int clone_dataset_locked(const DicomDataset* src, DicomDataset* dst) {
    memset(dst, 0, sizeof(*dst));
    dst->in_use = 1;
    dst->gen = src->gen;
    if (src->count == 0u) return 0;
    dst->tags = (DicomTag*)calloc(src->count, sizeof(DicomTag));
    if (!dst->tags) return -1;
    dst->cap = src->count;
    for (size_t i = 0u; i < src->count; ++i) {
        const DicomTag* st = &src->tags[i];
        DicomTag* dt = &dst->tags[dst->count];
        dt->group = st->group;
        dt->elem = st->elem;
        memcpy(dt->tag_hex, st->tag_hex, sizeof(dt->tag_hex));
        memcpy(dt->vr, st->vr, sizeof(dt->vr));
        dt->len = st->len;
        if (st->value) {
            dt->value = (char*)malloc(st->len + 1u);
            if (!dt->value) {
                free_dataset_tags_locked(dst);
                return -1;
            }
            if (st->len > 0u) memcpy(dt->value, st->value, st->len);
            dt->value[st->len] = '\0';
        }
        dst->count++;
        if (st->seq_count > 0u) {
            dt->seq_items = (DicomDataset*)calloc(st->seq_count, sizeof(DicomDataset));
            if (!dt->seq_items) {
                free_dataset_tags_locked(dst);
                return -1;
            }
            dt->seq_cap = st->seq_count;
            for (size_t k = 0u; k < st->seq_count; ++k) {
                DicomDataset tmp_item;
                if (clone_dataset_locked(&st->seq_items[k], &tmp_item) != 0) {
                    free_dataset_tags_locked(dst);
                    return -1;
                }
                dt->seq_items[dt->seq_count++] = tmp_item;
            }
        }
    }
    size_t ncap = 64u;
    while (ncap < dst->count * 2u) ncap *= 2u;
    if (tag_index_rebuild(dst, ncap) != 0) {
        free_dataset_tags_locked(dst);
        return -1;
    }
    return 0;
}

static int32_t scu_c_store_impl(const char* host, int32_t port,
                                const char* calling_ae, const char* called_ae,
                                int32_t dataset_handle,
                                int use_tls, const char* ca_pem,
                                const char* client_cert_pem, const char* client_key_pem,
                                int32_t timeout_ms) {
    if (timeout_ms <= 0) return SALUS_PACS_ERR_INVALID;
    int64_t deadline = now_ms() + (int64_t)timeout_ms;
    char sop_class[65], sop_inst[65];
    DicomDataset snap;
    memset(&snap, 0, sizeof(snap));

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(dataset_handle);
    if (!ds) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    const DicomTag* sc_tag = find_tag_locked(ds, 0x0008u, 0x0016u);
    const DicomTag* si_tag = find_tag_locked(ds, 0x0008u, 0x0018u);
    int sc_rc = sc_tag
        ? normalize_uid_bytes_copy(sc_tag->value, sc_tag->len, sop_class, sizeof(sop_class))
        : 0;
    if (sc_rc < 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    if (sc_rc == 0) snprintf(sop_class, sizeof(sop_class), "%s", kDicomCtStorageSop);

    int si_rc = si_tag
        ? normalize_uid_bytes_copy(si_tag->value, si_tag->len, sop_inst, sizeof(sop_inst))
        : 0;
    if (si_rc < 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    if (si_rc == 0) {
        uint8_t uid_key[32];
        if (copy_uid_key(uid_key) != 0) {
            pthread_mutex_unlock(&g_pacs_mu);
            return SALUS_PACS_ERR_IO;
        }
        char seed_buf[64];
        snprintf(seed_buf, sizeof(seed_buf), "%p:%u", (const void*)ds, (unsigned)ds->gen);
        format_hmac_uid(uid_key, "cstore-default", seed_buf, sop_inst);
        salus_sha256_wipe(uid_key, sizeof(uid_key));
    }
    if (!is_valid_uid_str(sop_class) || !is_valid_uid_str(sop_inst)) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_INVALID;
    }
    if (clone_dataset_locked(ds, &snap) != 0) {
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    if ((sc_rc == 0 && set_tag_locked(&snap, "00080016", "UI", sop_class) != SALUS_PACS_OK) ||
        (si_rc == 0 && set_tag_locked(&snap, "00080018", "UI", sop_inst) != SALUS_PACS_OK)) {
        free_dataset_tags_locked(&snap);
        pthread_mutex_unlock(&g_pacs_mu);
        return SALUS_PACS_ERR_IO;
    }
    pthread_mutex_unlock(&g_pacs_mu);

    DimseTransport t;
    char ts_uid[65];
    uint32_t max_pdu = DEFAULT_MAX_PDU_SIZE;
    int32_t crc = scu_connect_assoc(host, port, calling_ae, called_ae, sop_class,
                                    use_tls, ca_pem, client_cert_pem, client_key_pem,
                                    deadline, &t, ts_uid, &max_pdu);
    if (crc != SALUS_PACS_OK) {
        free_dataset_tags_locked(&snap);
        return crc;
    }

    int use_explicit = (strcmp(ts_uid, kDicomTsExplicitLe) == 0);

    ByteBuf ds_encoded = {NULL, 0u, 0u};
    OutSink s_enc = {NULL, &ds_encoded};
    if (encode_dataset_body(&snap, use_explicit, 1, 0, &s_enc) != 0) {
        free(ds_encoded.data);
        free_dataset_tags_locked(&snap);
        scu_release_and_close(&t, deadline);
        return SALUS_PACS_ERR_IO;
    }
    free_dataset_tags_locked(&snap);

    ByteBuf tail = {NULL, 0u, 0u}, cmd_rq = {NULL, 0u, 0u}, ds_rx = {NULL, 0u, 0u};
    uint8_t cf_b[2], mid_b[2], pri_b[2], dst_b[2];
    write_u16_le_mem(cf_b, 0x0001u);
    write_u16_le_mem(mid_b, 1u);
    write_u16_le_mem(pri_b, 0u);
    write_u16_le_mem(dst_b, 0x0001u);
    (void)encode_cmd_elem(&tail, 0x0002u, "UI", sop_class, strlen(sop_class));
    (void)encode_cmd_elem(&tail, 0x0100u, "US", cf_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0110u, "US", mid_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0700u, "US", pri_b, 2u);
    (void)encode_cmd_elem(&tail, 0x0800u, "US", dst_b, 2u);
    (void)encode_cmd_elem(&tail, 0x1000u, "UI", sop_inst, strlen(sop_inst));
    (void)finish_command_set(&tail, &cmd_rq);
    free(tail.data);

    int tx_err = send_pdata_fragments(&t, 1u, 1, cmd_rq.data, cmd_rq.len, max_pdu, deadline) != 0 ||
                 send_pdata_fragments(&t, 1u, 0, ds_encoded.data, ds_encoded.len, max_pdu, deadline) != 0;
    free(cmd_rq.data);
    free(ds_encoded.data);
    if (tx_err) {
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }

    uint8_t allowed_pc[256];
    memset(allowed_pc, 0, sizeof(allowed_pc));
    allowed_pc[1u] = 1u;
    uint8_t rx_pc = 0u;
    DicomDataset rsp_cmd;
    int has_ds = 0;
    int cmd_invalid = 0;
    memset(&rsp_cmd, 0, sizeof(rsp_cmd));
    int rx = receive_dimse_message(&t, allowed_pc, &rx_pc, &rsp_cmd, &ds_rx, &has_ds, &cmd_invalid, 0, deadline);
    if (rx != 0 || cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u) {
        if (rx == -3) {
            uint8_t ab[4] = {0u, 0u, 2u, 6u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        } else if (rx == -2 || (rx == 0 && (cmd_invalid || rx_pc != 1u || has_ds || ds_rx.len != 0u))) {
            uint8_t ab[4] = {0u, 0u, 2u, 2u};
            (void)send_simple_pdu(&t, 0x07u, ab, now_ms() + 5000LL);
        }
        free_dataset_tags_locked(&rsp_cmd);
        free(ds_rx.data);
        transport_close(&t);
        return SALUS_PACS_ERR_IO;
    }
    free(ds_rx.data);
    int ok = (validate_scu_response_cmd(&rsp_cmd, 0x8001u, 1u, sop_class, sop_inst) == 0);
    free_dataset_tags_locked(&rsp_cmd);
    scu_release_and_close(&t, deadline);
    return ok ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
}

int32_t salus_rt_dimse_c_echo(const char* host, int32_t port,
                              const char* calling_ae, const char* called_ae,
                              int32_t timeout_ms) {
    return scu_c_echo_impl(host, port, calling_ae, called_ae, 0, NULL, NULL, NULL, timeout_ms);
}

int32_t salus_rt_dimse_c_echo_tls(const char* host, int32_t port,
                                  const char* calling_ae, const char* called_ae,
                                  const char* ca_pem, const char* client_cert_pem,
                                  const char* client_key_pem, int32_t timeout_ms) {
    return scu_c_echo_impl(host, port, calling_ae, called_ae, 1, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
}

int32_t salus_rt_dimse_c_store(const char* host, int32_t port,
                               const char* calling_ae, const char* called_ae,
                               int32_t dataset_handle, int32_t timeout_ms) {
    return scu_c_store_impl(host, port, calling_ae, called_ae, dataset_handle, 0, NULL, NULL, NULL, timeout_ms);
}

int32_t salus_rt_dimse_c_store_tls(const char* host, int32_t port,
                                   const char* calling_ae, const char* called_ae,
                                   int32_t dataset_handle,
                                   const char* ca_pem, const char* client_cert_pem,
                                   const char* client_key_pem, int32_t timeout_ms) {
    return scu_c_store_impl(host, port, calling_ae, called_ae, dataset_handle, 1, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
}

#if defined(SALUS_ENABLE_PACS_FUZZ_HOOKS)
int32_t salus_rt_pacs_fuzz_ul_assoc_ac(const uint8_t* data, size_t len) {
    if (!data && len > 0u) return SALUS_PACS_ERR_INVALID;
    static const uint8_t empty = 0u;
    const uint8_t* ptr = data ? data : &empty;
    char ts_uid[65];
    uint32_t max_pdu = 0u;
    return (parse_assoc_ac(ptr, len, 1u, ts_uid, &max_pdu) == 0) ? SALUS_PACS_OK : SALUS_PACS_ERR_BAD_DICM;
}

int32_t salus_rt_pacs_fuzz_dataset_span(const uint8_t* data, size_t len, int32_t explicit_vr) {
    if (!data && len > 0u) return SALUS_PACS_ERR_INVALID;
    static const uint8_t empty = 0u;
    const uint8_t* ptr = data ? data : &empty;
    DicomDataset ds;
    memset(&ds, 0, sizeof(ds));
    SpanReader sr = {ptr, len, 0u};
    int32_t rc = parse_dataset_span(&sr, explicit_vr != 0, 0, 0, 0, &ds, NULL, NULL);
    free_dataset_tags_locked(&ds);
    return rc;
}
#endif
