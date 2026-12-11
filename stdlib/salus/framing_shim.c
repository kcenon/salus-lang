/* Standalone C99 bounded binary framing implementation of runtime/abi/salus_rt_bytes.h.
 * Covers MLLP (HL7 v2) and DICOM Upper Layer PDU framing with strict size bounds.
 */

#include "../../runtime/abi/salus_rt_bytes.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FRAME_SLOTS 64
#define MAX_FRAME_CAP (16 * 1024 * 1024)

typedef struct {
    int in_use;
    uint8_t* data;
    size_t len;
    size_t cap;
    char* decoded;
} FrameSlot;

static FrameSlot g_frames[MAX_FRAME_SLOTS];

static FrameSlot* get_slot(int32_t handle) {
    if (handle < 1 || handle > MAX_FRAME_SLOTS) return NULL;
    FrameSlot* s = &g_frames[handle - 1];
    return s->in_use ? s : NULL;
}

const char* salus_rt_bytes_backend_name(void) {
    return "standalone-framing";
}

int32_t salus_rt_bytes_new(int32_t max_bytes) {
    if (max_bytes < 1 || max_bytes > MAX_FRAME_CAP) return SALUS_BYTES_ERR_INVALID;
    for (int i = 0; i < MAX_FRAME_SLOTS; ++i) {
        if (!g_frames[i].in_use) {
            uint8_t* buf = (uint8_t*)malloc((size_t)max_bytes);
            if (!buf) return SALUS_BYTES_ERR_TOO_LARGE;
            g_frames[i].in_use = 1;
            g_frames[i].data = buf;
            g_frames[i].len = 0;
            g_frames[i].cap = (size_t)max_bytes;
            g_frames[i].decoded = NULL;
            return i + 1;
        }
    }
    return SALUS_BYTES_ERR_FULL;
}

int32_t salus_rt_bytes_len(int32_t handle) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    return (int32_t)s->len;
}

int32_t salus_rt_bytes_free(int32_t handle) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    free(s->data);
    free(s->decoded);
    memset(s, 0, sizeof(*s));
    return SALUS_BYTES_OK;
}

int32_t salus_rt_bytes_mllp_encode(int32_t handle, const char* hl7_payload) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    if (!hl7_payload) return SALUS_BYTES_ERR_INVALID;
    size_t plen = strlen(hl7_payload);
    if (plen + 3 > s->cap) return SALUS_BYTES_ERR_TOO_LARGE;
    for (size_t i = 0; i < plen; ++i) {
        uint8_t b = (uint8_t)hl7_payload[i];
        if (b == 0x0B || b == 0x1C) return SALUS_BYTES_ERR_INVALID;
    }
    s->data[0] = 0x0B;
    memcpy(s->data + 1, hl7_payload, plen);
    s->data[1 + plen] = 0x1C;
    s->data[2 + plen] = 0x0D;
    s->len = plen + 3;
    return (int32_t)s->len;
}

int32_t salus_rt_bytes_mllp_validate(int32_t handle) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    if (s->len < 3) return SALUS_BYTES_ERR_TRUNCATED;
    if (s->data[0] != 0x0B) return SALUS_BYTES_ERR_BAD_MAGIC;
    if (s->data[s->len - 2] != 0x1C || s->data[s->len - 1] != 0x0D) {
        return SALUS_BYTES_ERR_TRUNCATED;
    }
    return SALUS_BYTES_OK;
}

const char* salus_rt_bytes_mllp_decode(int32_t handle) {
    FrameSlot* s = get_slot(handle);
    if (!s || salus_rt_bytes_mllp_validate(handle) != SALUS_BYTES_OK) return "";
    size_t plen = s->len - 3;
    char* copy = (char*)malloc(plen + 1);
    if (!copy) return "";
    memcpy(copy, s->data + 1, plen);
    copy[plen] = '\0';
    free(s->decoded);
    s->decoded = copy;
    return s->decoded;
}

int32_t salus_rt_bytes_dicom_pdu_encode(int32_t handle, int32_t pdu_type, const char* payload) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    if (!payload || pdu_type < SALUS_PDU_A_ASSOCIATE_RQ || pdu_type > SALUS_PDU_A_ABORT) {
        return SALUS_BYTES_ERR_INVALID;
    }
    size_t plen = strlen(payload);
    if (plen + 6 > s->cap) return SALUS_BYTES_ERR_TOO_LARGE;
    uint32_t ulen = (uint32_t)plen;
    s->data[0] = (uint8_t)pdu_type;
    s->data[1] = 0x00;
    s->data[2] = (uint8_t)((ulen >> 24) & 0xFFu);
    s->data[3] = (uint8_t)((ulen >> 16) & 0xFFu);
    s->data[4] = (uint8_t)((ulen >> 8) & 0xFFu);
    s->data[5] = (uint8_t)(ulen & 0xFFu);
    memcpy(s->data + 6, payload, plen);
    s->len = plen + 6;
    return (int32_t)s->len;
}

static int validate_pdu(const FrameSlot* s, uint32_t* out_plen) {
    if (s->len < 6) return SALUS_BYTES_ERR_TRUNCATED;
    uint8_t ptype = s->data[0];
    if (ptype < SALUS_PDU_A_ASSOCIATE_RQ || ptype > SALUS_PDU_A_ABORT || s->data[1] != 0x00) {
        return SALUS_BYTES_ERR_BAD_MAGIC;
    }
    uint32_t ulen =
        ((uint32_t)s->data[2] << 24) |
        ((uint32_t)s->data[3] << 16) |
        ((uint32_t)s->data[4] << 8) |
        ((uint32_t)s->data[5]);
    if (s->len != (size_t)ulen + 6) return SALUS_BYTES_ERR_TRUNCATED;
    if (out_plen) *out_plen = ulen;
    return (int)ptype;
}

int32_t salus_rt_bytes_dicom_pdu_type(int32_t handle) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    return validate_pdu(s, NULL);
}

int32_t salus_rt_bytes_dicom_pdu_payload_len(int32_t handle) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    uint32_t plen = 0;
    int rc = validate_pdu(s, &plen);
    if (rc < 0) return rc;
    return (int32_t)plen;
}

const char* salus_rt_bytes_dicom_pdu_payload_str(int32_t handle) {
    FrameSlot* s = get_slot(handle);
    if (!s) return "";
    uint32_t plen = 0;
    if (validate_pdu(s, &plen) < 0) return "";
    char* copy = (char*)malloc((size_t)plen + 1);
    if (!copy) return "";
    memcpy(copy, s->data + 6, (size_t)plen);
    copy[plen] = '\0';
    free(s->decoded);
    s->decoded = copy;
    return s->decoded;
}

int32_t salus_rt_bytes_truncate(int32_t handle, int32_t new_len) {
    FrameSlot* s = get_slot(handle);
    if (!s) return SALUS_BYTES_ERR_NOT_FOUND;
    if (new_len < 0 || (size_t)new_len > s->len) return SALUS_BYTES_ERR_INVALID;
    s->len = (size_t)new_len;
    return SALUS_BYTES_OK;
}
