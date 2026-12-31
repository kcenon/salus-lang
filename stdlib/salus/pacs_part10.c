#include "pacs_shim_internal.h"

SALUS_PACS_INTERNAL DicomDataset g_ds[MAX_DATASETS];
SALUS_PACS_INTERNAL pthread_mutex_t g_pacs_mu = PTHREAD_MUTEX_INITIALIZER;
SALUS_PACS_INTERNAL pthread_mutex_t g_uid_mu = PTHREAD_MUTEX_INITIALIZER;
SALUS_PACS_INTERNAL int g_uid_key_ready = 0;
SALUS_PACS_INTERNAL uint8_t g_uid_key[32];
SALUS_PACS_INTERNAL pthread_key_t g_pacs_tls_key;
SALUS_PACS_INTERNAL pthread_once_t g_pacs_tls_once = PTHREAD_ONCE_INIT;
SALUS_PACS_INTERNAL int g_pacs_tls_ready = 0;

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

SALUS_PACS_INTERNAL SalusPacsTlsState* get_pacs_tls_state(int create) {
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

SALUS_PACS_INTERNAL int32_t pacs_store_fetched_str_n(const char* src, size_t len) {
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

static int32_t encode_pacs_handle(int idx, uint32_t gen) {
    return (int32_t)(((gen & 0x7FFFFFu) << 8) | (uint32_t)(idx + 1));
}

SALUS_PACS_INTERNAL DicomDataset* get_ds_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= MAX_DATASETS || gen == 0) return NULL;
    return (g_ds[idx].in_use && g_ds[idx].gen == gen) ? &g_ds[idx] : NULL;
}

SALUS_PACS_INTERNAL void free_dataset_tags_locked(DicomDataset* ds) {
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

SALUS_PACS_INTERNAL int is_string_vr(const char* vr) {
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

SALUS_PACS_INTERNAL int vr_eq(const char* a, const char* b) {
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

SALUS_PACS_INTERNAL int tag_index_rebuild(DicomDataset* ds, size_t new_cap) {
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

SALUS_PACS_INTERNAL int32_t set_tag_bytes_locked(DicomDataset* ds, const char* tag_hex, const char* vr,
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

SALUS_PACS_INTERNAL int32_t set_tag_locked(DicomDataset* ds, const char* tag_hex, const char* vr, const char* value) {
    if (!value || !is_string_vr(vr)) return SALUS_PACS_ERR_INVALID;
    return set_tag_bytes_locked(ds, tag_hex, vr, value, strlen(value));
}

SALUS_PACS_INTERNAL int32_t add_sq_item_locked(DicomDataset* ds, const char* seq_tag_hex, DicomDataset** out_item) {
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

SALUS_PACS_INTERNAL const DicomTag* find_tag_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    size_t idx = find_tag_index_locked(ds, g, e);
    return (idx != SIZE_MAX) ? &ds->tags[idx] : NULL;
}

static const char* find_tag_value_locked(const DicomDataset* ds, uint16_t g, uint16_t e) {
    const DicomTag* t = find_tag_locked(ds, g, e);
    return t ? (t->value ? t->value : "") : NULL;
}

SALUS_PACS_INTERNAL int has_non_ascii_bytes(const char* s) {
    if (!s) return 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        if (*p >= 0x80u) return 1;
    }
    return 0;
}

SALUS_PACS_INTERNAL int hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

SALUS_PACS_INTERNAL uint16_t read_u16_le_mem(const void* p) {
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

SALUS_PACS_INTERNAL void write_u16_le_mem(void* p, uint16_t v) {
    uint8_t* b = (uint8_t*)p;
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

SALUS_PACS_INTERNAL void write_u32_le_mem(void* p, uint32_t v) {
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

SALUS_PACS_INTERNAL int buf_reserve(ByteBuf* b, size_t add) {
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

SALUS_PACS_INTERNAL int buf_append(ByteBuf* b, const void* src, size_t n) {
    if (n == 0u) return 0;
    if (buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

SALUS_PACS_INTERNAL int buf_append_le16(ByteBuf* b, uint16_t v) {
    uint8_t x[2];
    write_u16_le_mem(x, v);
    return buf_append(b, x, 2u);
}

SALUS_PACS_INTERNAL int buf_append_le32(ByteBuf* b, uint32_t v) {
    uint8_t x[4];
    write_u32_le_mem(x, v);
    return buf_append(b, x, 4u);
}

SALUS_PACS_INTERNAL int buf_append_be16(ByteBuf* b, uint16_t v) {
    uint8_t x[2] = {(uint8_t)((v >> 8) & 0xFFu), (uint8_t)(v & 0xFFu)};
    return buf_append(b, x, 2u);
}

SALUS_PACS_INTERNAL int buf_append_be32(ByteBuf* b, uint32_t v) {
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

SALUS_PACS_INTERNAL int encode_dataset_body(const DicomDataset* ds, int explicit_vr, int skip_group2,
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

SALUS_PACS_INTERNAL int copy_uid_key(uint8_t out_key[32]) {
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

SALUS_PACS_INTERNAL void format_hmac_patient_id(const uint8_t key[32], const char* input, char out[32]) {
    uint8_t mac[32];
    const char dom[] = "salus-patient-id";
    salus_hmac_sha256_domain(key, 32u, (const uint8_t*)dom, sizeof(dom) - 1u,
                             (const uint8_t*)input, strlen(input), mac);
    snprintf(out, 32u, "PAT-%02x%02x%02x%02x%02x%02x%02x%02x",
             (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2], (unsigned)mac[3],
             (unsigned)mac[4], (unsigned)mac[5], (unsigned)mac[6], (unsigned)mac[7]);
    salus_sha256_wipe(mac, sizeof(mac));
}

SALUS_PACS_INTERNAL void format_hmac_uid(const uint8_t key[32], const char* domain, const char* input,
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

SALUS_PACS_INTERNAL int32_t write_part10_non_overwriting_locked(const DicomDataset* ds, const char* path,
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

SALUS_PACS_INTERNAL int parse_command_set_span(SpanReader* r, DicomDataset* out_cmd, int* out_cmd_bad) {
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

SALUS_PACS_INTERNAL int parse_dataset_span(SpanReader* r, int explicit_vr, int depth, int stop_at_item_delim,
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

SALUS_PACS_INTERNAL int32_t parse_part10_bytes(const uint8_t* raw, size_t raw_len, int strict_sorted) {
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
