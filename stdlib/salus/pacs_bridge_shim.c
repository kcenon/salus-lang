/* Standalone C99 DICOM Part 10, PS3.15 de-identification, and HL7 ORM -> MWL bridge
 * implementation of runtime/abi/salus_rt_pacs.h.
 *
 * Writes and parses real DICOM Part 10 files (128-byte preamble + "DICM" + Explicit VR
 * Little Endian elements), preserving ISO_IR 192 (UTF-8 Korean) and ISO 2022 IR 149 tags.
 */

#include "../../runtime/abi/salus_rt_pacs.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DATASETS 32
#define MAX_TAGS_PER_DS 64
#define MAX_VAL_LEN 256

typedef struct {
    int in_use;
    uint16_t group;
    uint16_t elem;
    char tag_hex[9];
    char vr[3];
    char value[MAX_VAL_LEN];
} DicomTag;

typedef struct {
    int in_use;
    DicomTag tags[MAX_TAGS_PER_DS];
} DicomDataset;

static DicomDataset g_ds[MAX_DATASETS];

static DicomDataset* get_ds(int32_t handle) {
    if (handle < 1 || handle > MAX_DATASETS) return NULL;
    return g_ds[handle - 1].in_use ? &g_ds[handle - 1] : NULL;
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

int32_t salus_rt_dicom_new(void) {
    for (int i = 0; i < MAX_DATASETS; ++i) {
        if (!g_ds[i].in_use) {
            memset(&g_ds[i], 0, sizeof(g_ds[i]));
            g_ds[i].in_use = 1;
            int32_t h = i + 1;
            salus_rt_dicom_set_tag(h, "00080005", "CS", "ISO_IR 192");
            return h;
        }
    }
    return SALUS_PACS_ERR_FULL;
}

int32_t salus_rt_dicom_set_tag(int32_t handle, const char* tag_hex, const char* vr, const char* value) {
    DicomDataset* ds = get_ds(handle);
    if (!ds) return SALUS_PACS_ERR_NOT_FOUND;
    if (!tag_hex || !vr || !value || strlen(vr) != 2) return SALUS_PACS_ERR_INVALID;
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return SALUS_PACS_ERR_INVALID;
    if (strlen(value) >= MAX_VAL_LEN) return SALUS_PACS_ERR_INVALID;

    for (int i = 0; i < MAX_TAGS_PER_DS; ++i) {
        if (ds->tags[i].in_use && ds->tags[i].group == g && ds->tags[i].elem == e) {
            snprintf(ds->tags[i].vr, sizeof(ds->tags[i].vr), "%s", vr);
            snprintf(ds->tags[i].value, sizeof(ds->tags[i].value), "%s", value);
            return SALUS_PACS_OK;
        }
    }
    for (int i = 0; i < MAX_TAGS_PER_DS; ++i) {
        if (!ds->tags[i].in_use) {
            ds->tags[i].in_use = 1;
            ds->tags[i].group = g;
            ds->tags[i].elem = e;
            memcpy(ds->tags[i].tag_hex, norm, 9);
            snprintf(ds->tags[i].vr, sizeof(ds->tags[i].vr), "%s", vr);
            snprintf(ds->tags[i].value, sizeof(ds->tags[i].value), "%s", value);
            return SALUS_PACS_OK;
        }
    }
    return SALUS_PACS_ERR_FULL;
}

const char* salus_rt_dicom_get_tag(int32_t handle, const char* tag_hex) {
    DicomDataset* ds = get_ds(handle);
    if (!ds || !tag_hex) return "";
    uint16_t g = 0, e = 0;
    char norm[9];
    if (parse_tag_hex(tag_hex, &g, &e, norm) != 0) return "";
    for (int i = 0; i < MAX_TAGS_PER_DS; ++i) {
        if (ds->tags[i].in_use && ds->tags[i].group == g && ds->tags[i].elem == e) {
            return ds->tags[i].value;
        }
    }
    return "";
}

static void write_le16(FILE* fp, uint16_t v) {
    uint8_t b[2] = { (uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu) };
    fwrite(b, 1, 2, fp);
}

static int read_le16(FILE* fp, uint16_t* out) {
    uint8_t b[2];
    if (fread(b, 1, 2, fp) != 2) return -1;
    *out = (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
    return 0;
}

int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path) {
    DicomDataset* ds = get_ds(handle);
    if (!ds) return SALUS_PACS_ERR_NOT_FOUND;
    if (!path || path[0] == '\0') return SALUS_PACS_ERR_INVALID;

    FILE* fp = fopen(path, "wb");
    if (!fp) return SALUS_PACS_ERR_IO;

    /* 128-byte zero preamble + "DICM" magic (DICOM PS3.10 Section 7.1). */
    uint8_t preamble[128];
    memset(preamble, 0, sizeof(preamble));
    fwrite(preamble, 1, sizeof(preamble), fp);
    fwrite("DICM", 1, 4, fp);

    for (int i = 0; i < MAX_TAGS_PER_DS; ++i) {
        if (!ds->tags[i].in_use) continue;
        size_t vlen = strlen(ds->tags[i].value);
        size_t padded = (vlen % 2 == 1) ? vlen + 1 : vlen;
        write_le16(fp, ds->tags[i].group);
        write_le16(fp, ds->tags[i].elem);
        fwrite(ds->tags[i].vr, 1, 2, fp);
        write_le16(fp, (uint16_t)padded);
        fwrite(ds->tags[i].value, 1, vlen, fp);
        if (padded > vlen) {
            uint8_t pad = (strcmp(ds->tags[i].vr, "UI") == 0) ? 0x00 : 0x20;
            fwrite(&pad, 1, 1, fp);
        }
    }
    fclose(fp);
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
        uint16_t g = 0, e = 0, vlen = 0;
        char vr[3] = {0, 0, 0};
        if (read_le16(fp, &g) != 0) break;
        if (read_le16(fp, &e) != 0 || fread(vr, 1, 2, fp) != 2 || read_le16(fp, &vlen) != 0) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (vlen >= MAX_VAL_LEN) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        char val[MAX_VAL_LEN];
        if (vlen > 0 && fread(val, 1, vlen, fp) != vlen) {
            salus_rt_dicom_free(h);
            fclose(fp);
            return SALUS_PACS_ERR_BAD_DICM;
        }
        val[vlen] = '\0';
        /* Strip trailing DICOM padding space/NUL. */
        while (vlen > 0 && (val[vlen - 1] == ' ' || val[vlen - 1] == '\0')) {
            val[--vlen] = '\0';
        }
        char tag_hex[9];
        snprintf(tag_hex, sizeof(tag_hex), "%04X%04X", (unsigned int)g, (unsigned int)e);
        salus_rt_dicom_set_tag(h, tag_hex, vr, val);
    }

    fclose(fp);
    return h;
}

static void scrub_tag(DicomDataset* ds, uint16_t g, uint16_t e, const char* replacement) {
    for (int i = 0; i < MAX_TAGS_PER_DS; ++i) {
        if (ds->tags[i].in_use && ds->tags[i].group == g && ds->tags[i].elem == e) {
            snprintf(ds->tags[i].value, sizeof(ds->tags[i].value), "%s", replacement);
            return;
        }
    }
}

int32_t salus_rt_dicom_deidentify_ps315(int32_t handle) {
    DicomDataset* ds = get_ds(handle);
    if (!ds) return SALUS_PACS_ERR_NOT_FOUND;
    scrub_tag(ds, 0x0010, 0x0010, "ANONYMIZED"); /* PatientName */
    scrub_tag(ds, 0x0010, 0x0020, "ANON-ID");    /* PatientID */
    scrub_tag(ds, 0x0010, 0x0030, "");           /* PatientBirthDate */
    scrub_tag(ds, 0x0010, 0x0040, "");           /* PatientSex */
    scrub_tag(ds, 0x0010, 0x1000, "");           /* OtherPatientIDs */
    scrub_tag(ds, 0x0010, 0x1001, "");           /* OtherPatientNames */
    scrub_tag(ds, 0x0010, 0x1010, "");           /* PatientAge */
    scrub_tag(ds, 0x0010, 0x1040, "");           /* PatientAddress */
    scrub_tag(ds, 0x0010, 0x2154, "");           /* PatientTelephoneNumbers */
    scrub_tag(ds, 0x0008, 0x0050, "");           /* AccessionNumber */
    scrub_tag(ds, 0x0008, 0x0080, "");           /* InstitutionName */
    scrub_tag(ds, 0x0008, 0x0081, "");           /* InstitutionAddress */
    scrub_tag(ds, 0x0008, 0x0090, "");           /* ReferringPhysicianName */
    scrub_tag(ds, 0x0008, 0x1048, "");           /* PhysiciansOfRecord */
    scrub_tag(ds, 0x0008, 0x1050, "");           /* PerformingPhysicianName */
    scrub_tag(ds, 0x0008, 0x1070, "");           /* OperatorsName */
    salus_rt_dicom_set_tag(handle, "00120062", "CS", "YES");
    salus_rt_dicom_set_tag(handle, "00120063", "LO", "SALUS-DEID-BASIC-SUBSET");
    return SALUS_PACS_OK;
}

int32_t salus_rt_dicom_free(int32_t handle) {
    DicomDataset* ds = get_ds(handle);
    if (!ds) return SALUS_PACS_ERR_NOT_FOUND;
    memset(ds, 0, sizeof(*ds));
    return SALUS_PACS_OK;
}

static void extract_hl7_field(const char* seg, int field_idx, int first_component_only,
                              char field_sep, char comp_sep, char rep_sep, char esc_char, char sub_sep,
                              char* out, size_t out_cap) {
    out[0] = '\0';
    int cur = 0;
    const char* p = seg;
    while (*p && *p != '\r' && *p != '\n') {
        if (cur == field_idx) {
            size_t out_len = 0;
            while (*p && *p != field_sep && *p != '\r' && *p != '\n' && out_len + 1 < out_cap) {
                if (first_component_only && (*p == comp_sep || *p == rep_sep)) break;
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
            return;
        }
        if (*p == field_sep) cur++;
        p++;
    }
}

static const char* find_hl7_segment(const char* msg, const char* prefix) {
    if (!msg || !prefix) return NULL;
    const size_t plen = strlen(prefix);
    const char* p = msg;
    while (*p) {
        if (strncmp(p, prefix, plen) == 0) return p;
        while (*p && *p != '\r' && *p != '\n') ++p;
        while (*p == '\r' || *p == '\n') ++p;
    }
    return NULL;
}

int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle) {
    DicomDataset* ds = get_ds(dst_dicom_handle);
    if (!ds) return SALUS_PACS_ERR_NOT_FOUND;
    const char* msh = find_hl7_segment(hl7_orm, "MSH");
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

    char pid_prefix[5] = {'P', 'I', 'D', field_sep, '\0'};
    char obr_prefix[5] = {'O', 'B', 'R', field_sep, '\0'};
    const char* pid = find_hl7_segment(hl7_orm, pid_prefix);
    const char* obr = find_hl7_segment(hl7_orm, obr_prefix);
    if (!pid || !obr) return SALUS_PACS_ERR_INVALID;

    char pat_id[128], pat_name[128], accession[128], modality[64];
    extract_hl7_field(pid, 3, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, pat_id, sizeof(pat_id));
    extract_hl7_field(pid, 5, 0, field_sep, comp_sep, rep_sep, esc_char, sub_sep, pat_name, sizeof(pat_name));
    extract_hl7_field(obr, 3, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, accession, sizeof(accession));
    extract_hl7_field(obr, 24, 1, field_sep, comp_sep, rep_sep, esc_char, sub_sep, modality, sizeof(modality));
    if (pat_id[0] == '\0' || pat_name[0] == '\0' || accession[0] == '\0') {
        return SALUS_PACS_ERR_INVALID;
    }

    salus_rt_dicom_set_tag(dst_dicom_handle, "00080005", "CS", "ISO_IR 192");
    salus_rt_dicom_set_tag(dst_dicom_handle, "00100020", "LO", pat_id);
    salus_rt_dicom_set_tag(dst_dicom_handle, "00100010", "PN", pat_name);
    salus_rt_dicom_set_tag(dst_dicom_handle, "00080050", "SH", accession);
    if (modality[0] != '\0') {
        salus_rt_dicom_set_tag(dst_dicom_handle, "00080060", "CS", modality);
    }
    return SALUS_PACS_OK;
}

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
