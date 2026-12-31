#include "pacs_shim_internal.h"
#include "../../runtime/abi/salus_rt_ksx1001.h"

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

SALUS_PACS_INTERNAL int32_t decode_tag_string_locked(const DicomDataset* root_ds, const DicomDataset* cur_ds,
                                        const DicomTag* t, char** out_utf8, size_t* out_len) {
    if (!t || !is_string_vr(t->vr)) return SALUS_PACS_ERR_INVALID;
    if (t->group == 0x0008u && t->elem == 0x0005u) {
        return salus_dicom_decode_to_utf8("ISO_IR 6", (const uint8_t*)t->value, t->len, 0, out_utf8, out_len);
    }
    const char* cs = resolve_charset_locked(root_ds, cur_ds == root_ds ? NULL : cur_ds);
    return salus_dicom_decode_to_utf8(cs, (const uint8_t*)t->value, t->len, vr_eq(t->vr, "PN"), out_utf8, out_len);
}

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

/* --- CL-75: Process-isolated sandboxed DICOM frame decoder --- */

static int pacs_write_all_fd(int fd, const void* buf, size_t len) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t sent = 0u;
    while (sent < len) {
        ssize_t w = write(fd, p + sent, len - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        sent += (size_t)w;
    }
    return 0;
}

static int pacs_read_all_fd(int fd, void* buf, size_t len) {
    uint8_t* p = (uint8_t*)buf;
    size_t got = 0u;
    while (got < len) {
        ssize_t r = read(fd, p + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int64_t pacs_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static int pacs_read_timed_fd(int fd, void* buf, size_t len, int64_t deadline_ms, int* out_timed_out) {
    uint8_t* p = (uint8_t*)buf;
    size_t got = 0u;
    *out_timed_out = 0;
    while (got < len) {
        int64_t rem = deadline_ms - pacs_monotonic_ms();
        if (rem <= 0) {
            *out_timed_out = 1;
            return -1;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, (int)(rem > 30000 ? 30000 : rem));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) {
            *out_timed_out = 1;
            return -1;
        }
        ssize_t r = read(fd, p + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

typedef struct {
    int32_t status;
    int64_t child_pid;
    uint32_t payload_len;
} SandboxedFrameReply;

static void pacs_sandbox_child_main(int in_fd, int out_fd, int32_t frame_idx, int32_t fault_mode) {
    if (dup2(in_fd, STDIN_FILENO) < 0 || dup2(out_fd, STDOUT_FILENO) < 0) {
        _exit(126);
    }
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 64 || max_fd > 4096) max_fd = 1024;
    for (int fd = 2; fd < (int)max_fd; ++fd) {
        (void)close(fd);
    }
    (void)signal(SIGABRT, SIG_DFL);
    (void)signal(SIGSEGV, SIG_DFL);
    (void)signal(SIGPIPE, SIG_DFL);
    if (chdir("/var/empty") != 0 && chdir("/") != 0) {
        _exit(126);
    }
    struct rlimit rl_zero = {0, 0};
    struct rlimit rl_cpu = {2, 2};
    struct rlimit rl_nofile = {2, 2};
    (void)setrlimit(RLIMIT_CORE, &rl_zero);
    (void)setrlimit(RLIMIT_FSIZE, &rl_zero);
    (void)setrlimit(RLIMIT_CPU, &rl_cpu);
    (void)setrlimit(RLIMIT_NOFILE, &rl_nofile);
#if defined(__linux__)
    (void)prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif

    SandboxedFrameReply rep;
    memset(&rep, 0, sizeof(rep));
    rep.child_pid = (int64_t)getpid();

    if (fault_mode == 1) {
        (void)raise(SIGABRT);
        _exit(134);
    }
    if (fault_mode == 2) {
        int probe = open("/etc/hosts", O_RDONLY);
        if (probe >= 0) {
            (void)close(probe);
            rep.status = SALUS_PACS_ERR_IO;
        } else {
            rep.status = SALUS_PACS_ERR_SANDBOX;
        }
        (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        _exit(0);
    }
    if (fault_mode == 3) {
        for (;;) {
            (void)pause();
        }
    }

    uint32_t raw_len = 0u;
    if (pacs_read_all_fd(STDIN_FILENO, &raw_len, sizeof(raw_len)) != 0 ||
        raw_len < 132u || raw_len > MAX_TAG_VAL_BYTES) {
        rep.status = SALUS_PACS_ERR_BAD_DICM;
        (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        _exit(0);
    }
    uint8_t* raw = (uint8_t*)malloc(raw_len);
    if (!raw || pacs_read_all_fd(STDIN_FILENO, raw, raw_len) != 0) {
        free(raw);
        rep.status = SALUS_PACS_ERR_IO;
        (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        _exit(0);
    }
    int32_t h = parse_part10_bytes(raw, raw_len, 1);
    free(raw);
    if (h < 1) {
        rep.status = h;
        (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        _exit(0);
    }
    int32_t rows = salus_rt_dicom_get_tag_u16(h, "00280010");
    int32_t cols = salus_rt_dicom_get_tag_u16(h, "00280011");
    int32_t bits = salus_rt_dicom_get_tag_u16(h, "00280100");
    int32_t nframes = 1;
    if (salus_rt_dicom_tag_state(h, "00280008") == SALUS_TAG_VALUE) {
        const char* nf_s = salus_rt_dicom_get_tag(h, "00280008");
        long parsed_nf = strtol(nf_s, NULL, 10);
        if (parsed_nf < 1 || parsed_nf > 65535) {
            rep.status = SALUS_PACS_ERR_BAD_DICM;
            (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
            _exit(0);
        }
        nframes = (int32_t)parsed_nf;
    }
    if (rows <= 0 || cols <= 0 || (bits != 8 && bits != 16) || frame_idx < 0 || frame_idx >= nframes) {
        rep.status = SALUS_PACS_ERR_INVALID;
        (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        _exit(0);
    }
    size_t frame_bytes = (size_t)rows * (size_t)cols * (size_t)(bits / 8);
    size_t offset = (size_t)frame_idx * frame_bytes;

    pthread_mutex_lock(&g_pacs_mu);
    DicomDataset* ds = get_ds_locked(h);
    const DicomTag* pix = ds ? find_tag_locked(ds, 0x7FE0u, 0x0010u) : NULL;
    if (!pix || !pix->value || offset + frame_bytes > pix->len || frame_bytes > MAX_TAG_VAL_BYTES) {
        pthread_mutex_unlock(&g_pacs_mu);
        rep.status = SALUS_PACS_ERR_BAD_DICM;
        (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        _exit(0);
    }
    rep.status = SALUS_PACS_OK;
    rep.payload_len = (uint32_t)frame_bytes;
    (void)pacs_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
    (void)pacs_write_all_fd(STDOUT_FILENO, pix->value + offset, frame_bytes);
    pthread_mutex_unlock(&g_pacs_mu);
    _exit(0);
}

int32_t salus_rt_dicom_decode_frame_sandboxed(const char* dcm_path, int32_t frame_idx,
                                              int32_t timeout_ms, int32_t fault_mode) {
    if (!dcm_path || dcm_path[0] == '\0' || frame_idx < 0 ||
        timeout_ms < 10 || timeout_ms > 30000 || fault_mode < 0 || fault_mode > 3) {
        return SALUS_PACS_ERR_INVALID;
    }
    uint8_t* raw = NULL;
    size_t raw_len = 0u;
    if (fault_mode == 0) {
        struct stat st;
        if (stat(dcm_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 132 ||
            (size_t)st.st_size > MAX_TAG_VAL_BYTES) {
            return SALUS_PACS_ERR_IO;
        }
        raw_len = (size_t)st.st_size;
        FILE* fp = fopen(dcm_path, "rb");
        if (!fp) return SALUS_PACS_ERR_IO;
        raw = (uint8_t*)malloc(raw_len);
        if (!raw) {
            fclose(fp);
            return SALUS_PACS_ERR_IO;
        }
        if (fread(raw, 1u, raw_len, fp) != raw_len) {
            free(raw);
            fclose(fp);
            return SALUS_PACS_ERR_IO;
        }
        fclose(fp);
    }

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) {
        if (in_pipe[0] >= 0) close(in_pipe[0]);
        if (in_pipe[1] >= 0) close(in_pipe[1]);
        if (out_pipe[0] >= 0) close(out_pipe[0]);
        if (out_pipe[1] >= 0) close(out_pipe[1]);
        free(raw);
        return SALUS_PACS_ERR_IO;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        free(raw);
        return SALUS_PACS_ERR_IO;
    }
    if (pid == 0) {
        close(in_pipe[1]);
        close(out_pipe[0]);
        free(raw);
        pacs_sandbox_child_main(in_pipe[0], out_pipe[1], frame_idx, fault_mode);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);

    if (fault_mode == 0) {
        uint32_t len32 = (uint32_t)raw_len;
        (void)pacs_write_all_fd(in_pipe[1], &len32, sizeof(len32));
        (void)pacs_write_all_fd(in_pipe[1], raw, raw_len);
    }
    free(raw);
    close(in_pipe[1]);

    SalusPacsTlsState* tls = get_pacs_tls_state(1);
    if (tls) tls->last_i64 = (int64_t)pid;

    int64_t deadline = pacs_monotonic_ms() + (int64_t)timeout_ms;
    SandboxedFrameReply rep;
    memset(&rep, 0, sizeof(rep));
    int timed_out = 0;
    int got_hdr = pacs_read_timed_fd(out_pipe[0], &rep, sizeof(rep), deadline, &timed_out);
    if (timed_out) {
        (void)kill(pid, SIGKILL);
        int wst = 0;
        (void)waitpid(pid, &wst, 0);
        close(out_pipe[0]);
        (void)pacs_store_fetched_str_n("SANDBOX_TIMEOUT", 15u);
        return SALUS_PACS_ERR_SANDBOX;
    }

    uint8_t* payload = NULL;
    if (got_hdr == 0 && rep.status == SALUS_PACS_OK && rep.payload_len > 0u) {
        if (rep.payload_len > MAX_TAG_VAL_BYTES) {
            (void)kill(pid, SIGKILL);
            int wst = 0;
            (void)waitpid(pid, &wst, 0);
            close(out_pipe[0]);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        payload = (uint8_t*)malloc(rep.payload_len);
        if (!payload || pacs_read_timed_fd(out_pipe[0], payload, rep.payload_len, deadline, &timed_out) != 0) {
            free(payload);
            (void)kill(pid, SIGKILL);
            int wst = 0;
            (void)waitpid(pid, &wst, 0);
            close(out_pipe[0]);
            return timed_out ? SALUS_PACS_ERR_SANDBOX : SALUS_PACS_ERR_IO;
        }
    }
    close(out_pipe[0]);

    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {}

    if (WIFSIGNALED(wstatus)) {
        free(payload);
        (void)pacs_store_fetched_str_n("SANDBOX_CHILD_CRASHED", 21u);
        return SALUS_PACS_ERR_SANDBOX;
    }
    if (got_hdr != 0) {
        free(payload);
        return SALUS_PACS_ERR_SANDBOX;
    }
    if (tls && rep.child_pid > 0) tls->last_i64 = rep.child_pid;
    if (rep.status == SALUS_PACS_ERR_SANDBOX) {
        free(payload);
        (void)pacs_store_fetched_str_n("SANDBOX_ACCESS_DENIED", 21u);
        return SALUS_PACS_ERR_SANDBOX;
    }
    if (rep.status != SALUS_PACS_OK || !WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
        free(payload);
        return rep.status != SALUS_PACS_OK ? rep.status : SALUS_PACS_ERR_BAD_DICM;
    }

    static const char kHexDigits[] = "0123456789abcdef";
    size_t hex_len = (size_t)rep.payload_len * 2u;
    char* hex_out = (char*)malloc(hex_len + 1u);
    if (!hex_out) {
        free(payload);
        return SALUS_PACS_ERR_IO;
    }
    for (size_t i = 0; i < (size_t)rep.payload_len; ++i) {
        uint8_t b = payload[i];
        hex_out[i * 2u] = kHexDigits[b >> 4];
        hex_out[i * 2u + 1u] = kHexDigits[b & 0x0Fu];
    }
    hex_out[hex_len] = '\0';
    int32_t store_rc = pacs_store_fetched_str_n(hex_out, hex_len);
    free(hex_out);
    free(payload);
    if (store_rc != SALUS_PACS_OK) return store_rc;
    return (int32_t)rep.payload_len;
}

/* --- CL-68: Deterministic non-contracted IEEE-754 CPU measurement kernels --- */

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

int32_t salus_rt_pacs_det_roi_mean_hu(const char* le16_hex, int32_t signed_rep,
                                      double slope, double intercept) {
    if (!le16_hex || (signed_rep != 0 && signed_rep != 1) ||
        !isfinite(slope) || !isfinite(intercept)) {
        return SALUS_PACS_ERR_INVALID;
    }
    size_t hlen = strlen(le16_hex);
    if (hlen < 4u || (hlen % 4u) != 0u || hlen > (4u * 1024u * 1024u)) {
        return SALUS_PACS_ERR_INVALID;
    }
    size_t n = hlen / 4u;
    volatile double acc = 0.0;
    for (size_t i = 0u; i < n; ++i) {
        int b0h = hex_val((unsigned char)le16_hex[i * 4u]);
        int b0l = hex_val((unsigned char)le16_hex[i * 4u + 1u]);
        int b1h = hex_val((unsigned char)le16_hex[i * 4u + 2u]);
        int b1l = hex_val((unsigned char)le16_hex[i * 4u + 3u]);
        if (b0h < 0 || b0l < 0 || b1h < 0 || b1l < 0) return SALUS_PACS_ERR_INVALID;
        uint16_t raw_u16 = (uint16_t)(((uint16_t)((b0h << 4) | b0l)) |
                                      ((uint16_t)((b1h << 4) | b1l) << 8));
        double sample = signed_rep ? (double)((int16_t)raw_u16) : (double)raw_u16;
        volatile double prod = sample * slope;
        volatile double hu = prod + intercept;
        volatile double next_acc = acc + hu;
        acc = next_acc;
    }
    volatile double mean = acc / (double)n;
    double result = mean;
    if (!isfinite(result)) return SALUS_PACS_ERR_INVALID;
    SalusPacsTlsState* st = get_pacs_tls_state(1);
    if (!st) return SALUS_PACS_ERR_IO;
    st->last_f64 = result;
    return SALUS_PACS_OK;
}

static double det_sqrt_f64(double x) {
    uint64_t bits = 0ULL;
    memcpy(&bits, &x, sizeof(bits));
    if ((bits & 0x7fffffffffffffffULL) == 0ULL) return x;
    if ((bits >> 63) != 0ULL || ((bits >> 52) & 0x7ffULL) == 0x7ffULL) return x;
    int exp = (int)((bits >> 52) & 0x7ffULL);
    uint64_t sig = bits & 0x000fffffffffffffULL;
    if (exp == 0) {
        exp = 1;
        while ((sig & (1ULL << 52)) == 0ULL) {
            sig <<= 1;
            --exp;
        }
    } else {
        sig |= (1ULL << 52);
    }
    exp -= 1023;
    if (exp & 1) {
        sig <<= 1;
        --exp;
    }
    uint64_t q = 0ULL;
    uint64_t rem = 0ULL;
    for (int i = 53; i >= 0; --i) {
        uint64_t two = (2 * i >= 54) ? ((sig >> (2 * i - 54)) & 3ULL) : 0ULL;
        rem = (rem << 2) | two;
        uint64_t cand = (q << 2) | 1ULL;
        if (rem >= cand) {
            rem -= cand;
            q = (q << 1) | 1ULL;
        } else {
            q <<= 1;
        }
    }
    uint64_t mant = q >> 1;
    if ((q & 1ULL) != 0ULL && (rem != 0ULL || (mant & 1ULL) != 0ULL)) {
        ++mant;
    }
    int out_exp = (exp / 2) + 1023;
    if (mant == (1ULL << 53)) {
        mant >>= 1;
        ++out_exp;
    }
    uint64_t out_bits = ((uint64_t)out_exp << 52) | (mant & 0x000fffffffffffffULL);
    double out = 0.0;
    memcpy(&out, &out_bits, sizeof(out));
    return out;
}

int32_t salus_rt_pacs_det_distance3_mm(double ax, double ay, double az,
                                       double bx, double by, double bz) {
    if (!isfinite(ax) || !isfinite(ay) || !isfinite(az) ||
        !isfinite(bx) || !isfinite(by) || !isfinite(bz)) {
        return SALUS_PACS_ERR_INVALID;
    }
    volatile double dx = bx - ax;
    volatile double dy = by - ay;
    volatile double dz = bz - az;
    volatile double sx = dx * dx;
    volatile double sy = dy * dy;
    volatile double sz = dz * dz;
    volatile double sxy = sx + sy;
    volatile double sum = sxy + sz;
    double dist = det_sqrt_f64((double)sum);
    if (!isfinite(dist)) return SALUS_PACS_ERR_INVALID;
    SalusPacsTlsState* st = get_pacs_tls_state(1);
    if (!st) return SALUS_PACS_ERR_IO;
    st->last_f64 = dist;
    return SALUS_PACS_OK;
}
