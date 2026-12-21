/* Standalone C99 bounded binary framing implementation of runtime/abi/salus_rt_bytes.h.
 * Covers MLLP (HL7 v2) and DICOM Upper Layer PDU framing with strict size bounds.
 */

#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "../../runtime/abi/salus_rt_bytes.h"

#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FRAME_SLOTS SALUS_BYTES_MAX_HANDLES
#define MAX_FRAME_CAP (16 * 1024 * 1024)
#define FRAME_IDX_BITS 9u
#define FRAME_IDX_MASK ((1u << FRAME_IDX_BITS) - 1u)
#define FRAME_GEN_MASK ((1u << (31u - FRAME_IDX_BITS)) - 1u)

typedef struct {
    int in_use;
    uint32_t gen;
    uint8_t* data;
    size_t len;
    size_t cap;
    char* popped;
    size_t popped_len;
    int has_popped;
} FrameSlot;

static FrameSlot g_frames[MAX_FRAME_SLOTS];
static pthread_mutex_t g_frames_mu = PTHREAD_MUTEX_INITIALIZER;

static int32_t encode_frame_handle(int slot_idx, uint32_t gen) {
    return (int32_t)(((gen & FRAME_GEN_MASK) << FRAME_IDX_BITS) | (uint32_t)(slot_idx + 1));
}

static FrameSlot* get_slot_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (int)(((uint32_t)handle) & FRAME_IDX_MASK) - 1;
    uint32_t gen = ((uint32_t)handle) >> FRAME_IDX_BITS;
    if (idx < 0 || idx >= MAX_FRAME_SLOTS || gen == 0) return NULL;
    FrameSlot* s = &g_frames[idx];
    return (s->in_use && s->gen == gen) ? s : NULL;
}

const char* salus_rt_bytes_backend_name(void) {
    return "standalone-framing";
}

int32_t salus_rt_bytes_new(int32_t max_bytes) {
    if (max_bytes < 1 || max_bytes > MAX_FRAME_CAP) return SALUS_BYTES_ERR_INVALID;
    pthread_mutex_lock(&g_frames_mu);
    for (int i = 0; i < MAX_FRAME_SLOTS; ++i) {
        if (!g_frames[i].in_use) {
            uint8_t* buf = (uint8_t*)malloc((size_t)max_bytes);
            if (!buf) {
                pthread_mutex_unlock(&g_frames_mu);
                return SALUS_BYTES_ERR_TOO_LARGE;
            }
            uint32_t next_gen = (g_frames[i].gen & FRAME_GEN_MASK) + 1u;
            if (next_gen == 0 || next_gen > FRAME_GEN_MASK) next_gen = 1u;
            g_frames[i].in_use = 1;
            g_frames[i].gen = next_gen;
            g_frames[i].data = buf;
            g_frames[i].len = 0;
            g_frames[i].cap = (size_t)max_bytes;
            g_frames[i].popped = NULL;
            g_frames[i].popped_len = 0;
            g_frames[i].has_popped = 0;
            int32_t h = encode_frame_handle(i, next_gen);
            pthread_mutex_unlock(&g_frames_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_frames_mu);
    return SALUS_BYTES_ERR_FULL;
}

int32_t salus_rt_bytes_len(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    int32_t rc = s ? (int32_t)s->len : SALUS_BYTES_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_frames_mu);
    return rc;
}

int32_t salus_rt_bytes_free(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    uint32_t prev_gen = s->gen;
    free(s->data);
    free(s->popped);
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_frames_mu);
    return SALUS_BYTES_OK;
}

static int32_t mllp_validate_locked(const FrameSlot* s) {
    if (s->len < 3) return SALUS_BYTES_ERR_TRUNCATED;
    if (s->data[0] != 0x0B) return SALUS_BYTES_ERR_BAD_MAGIC;
    if (s->data[s->len - 2] != 0x1C || s->data[s->len - 1] != 0x0D) {
        return SALUS_BYTES_ERR_TRUNCATED;
    }
    for (size_t i = 1; i + 2 < s->len; ++i) {
        if (s->data[i] == 0x0B || s->data[i] == 0x1C) {
            return SALUS_BYTES_ERR_BAD_MAGIC;
        }
    }
    return SALUS_BYTES_OK;
}

int32_t salus_rt_bytes_mllp_encode(int32_t handle, const char* hl7_payload) {
    if (!hl7_payload) return SALUS_BYTES_ERR_INVALID;
    size_t plen = strlen(hl7_payload);
    for (size_t i = 0; i < plen; ++i) {
        uint8_t b = (uint8_t)hl7_payload[i];
        if (b == 0x0B || b == 0x1C) return SALUS_BYTES_ERR_INVALID;
    }
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    if (plen + 3 > s->cap) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_TOO_LARGE;
    }
    s->data[0] = 0x0B;
    memcpy(s->data + 1, hl7_payload, plen);
    s->data[1 + plen] = 0x1C;
    s->data[2 + plen] = 0x0D;
    s->len = plen + 3;
    int32_t out_len = (int32_t)s->len;
    pthread_mutex_unlock(&g_frames_mu);
    return out_len;
}

int32_t salus_rt_bytes_mllp_validate(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    int32_t rc = s ? mllp_validate_locked(s) : SALUS_BYTES_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_frames_mu);
    return rc;
}

static _Thread_local char g_tls_decoded_buf[65536];
static pthread_key_t g_tls_large_key;
static pthread_once_t g_tls_large_once = PTHREAD_ONCE_INIT;
static int g_tls_large_ready = 0;

static void init_tls_large_key(void) {
    if (pthread_key_create(&g_tls_large_key, free) == 0) {
        g_tls_large_ready = 1;
    }
}

static const char* copy_to_tls_decoded(const uint8_t* src, size_t plen) {
    if (plen < sizeof(g_tls_decoded_buf)) {
        memcpy(g_tls_decoded_buf, src, plen);
        g_tls_decoded_buf[plen] = '\0';
        return g_tls_decoded_buf;
    }
    (void)pthread_once(&g_tls_large_once, init_tls_large_key);
    if (!g_tls_large_ready) return "";
    char* prev = (char*)pthread_getspecific(g_tls_large_key);
    char* copy = (char*)malloc(plen + 1);
    if (!copy) return "";
    memcpy(copy, src, plen);
    copy[plen] = '\0';
    if (pthread_setspecific(g_tls_large_key, copy) != 0) {
        free(copy);
        return "";
    }
    free(prev);
    return copy;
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

const char* salus_rt_bytes_mllp_decode(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s || mllp_validate_locked(s) != SALUS_BYTES_OK) {
        pthread_mutex_unlock(&g_frames_mu);
        return "";
    }
    size_t plen = s->len - 3;
    if (!is_valid_utf8_no_nul(s->data + 1, plen)) {
        pthread_mutex_unlock(&g_frames_mu);
        return "";
    }
    const char* out = copy_to_tls_decoded(s->data + 1, plen);
    pthread_mutex_unlock(&g_frames_mu);
    return out;
}

static int hex_nibble_val(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static void clear_popped_locked(FrameSlot* s) {
    free(s->popped);
    s->popped = NULL;
    s->popped_len = 0;
    s->has_popped = 0;
}

int32_t salus_rt_bytes_clear(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    s->len = 0;
    clear_popped_locked(s);
    pthread_mutex_unlock(&g_frames_mu);
    return SALUS_BYTES_OK;
}

int32_t salus_rt_bytes_append_hex(int32_t handle, const char* hex_chunk) {
    if (!hex_chunk) return SALUS_BYTES_ERR_INVALID;
    size_t hlen = strlen(hex_chunk);
    if ((hlen % 2u) != 0u) return SALUS_BYTES_ERR_INVALID;
    for (size_t i = 0; i < hlen; ++i) {
        if (hex_nibble_val((unsigned char)hex_chunk[i]) < 0) return SALUS_BYTES_ERR_INVALID;
    }
    size_t nbytes = hlen / 2u;
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    if (nbytes > s->cap - s->len) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_TOO_LARGE;
    }
    for (size_t i = 0; i < nbytes; ++i) {
        int hi = hex_nibble_val((unsigned char)hex_chunk[i * 2u]);
        int lo = hex_nibble_val((unsigned char)hex_chunk[i * 2u + 1u]);
        s->data[s->len + i] = (uint8_t)((hi << 4) | lo);
    }
    s->len += nbytes;
    int32_t new_len = (int32_t)s->len;
    pthread_mutex_unlock(&g_frames_mu);
    return new_len;
}

int32_t salus_rt_bytes_append_str(int32_t handle, const char* chunk) {
    if (!chunk) return SALUS_BYTES_ERR_INVALID;
    size_t nbytes = strlen(chunk);
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    if (nbytes > s->cap - s->len) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_TOO_LARGE;
    }
    if (nbytes > 0) {
        memcpy(s->data + s->len, chunk, nbytes);
        s->len += nbytes;
    }
    int32_t new_len = (int32_t)s->len;
    pthread_mutex_unlock(&g_frames_mu);
    return new_len;
}

int32_t salus_rt_bytes_mllp_pop_status(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    clear_popped_locked(s);
    if (s->len == 0) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_TRUNCATED;
    }
    if (s->data[0] != 0x0B) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_BAD_MAGIC;
    }
    for (size_t i = 1; i < s->len; ++i) {
        if (s->data[i] == 0x0B) {
            pthread_mutex_unlock(&g_frames_mu);
            return SALUS_BYTES_ERR_BAD_MAGIC;
        }
        if (s->data[i] == 0x1C) {
            if (i + 1 >= s->len) {
                pthread_mutex_unlock(&g_frames_mu);
                return SALUS_BYTES_ERR_TRUNCATED;
            }
            if (s->data[i + 1] != 0x0D) {
                pthread_mutex_unlock(&g_frames_mu);
                return SALUS_BYTES_ERR_BAD_MAGIC;
            }
            size_t plen = i - 1;
            if (!is_valid_utf8_no_nul(s->data + 1, plen)) {
                pthread_mutex_unlock(&g_frames_mu);
                return SALUS_BYTES_ERR_INVALID;
            }
            char* copy = (char*)malloc(plen + 1u);
            if (!copy) {
                pthread_mutex_unlock(&g_frames_mu);
                return SALUS_BYTES_ERR_TOO_LARGE;
            }
            if (plen > 0) memcpy(copy, s->data + 1, plen);
            copy[plen] = '\0';
            s->popped = copy;
            s->popped_len = plen;
            s->has_popped = 1;
            size_t consumed = i + 2;
            size_t rem = s->len - consumed;
            if (rem > 0) memmove(s->data, s->data + consumed, rem);
            s->len = rem;
            pthread_mutex_unlock(&g_frames_mu);
            return (int32_t)plen;
        }
    }
    pthread_mutex_unlock(&g_frames_mu);
    return SALUS_BYTES_ERR_TRUNCATED;
}

const char* salus_rt_bytes_mllp_pop_payload(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s || !s->has_popped || !s->popped) {
        pthread_mutex_unlock(&g_frames_mu);
        return "";
    }
    const char* out = copy_to_tls_decoded((const uint8_t*)s->popped, s->popped_len);
    pthread_mutex_unlock(&g_frames_mu);
    return out;
}

int32_t salus_rt_bytes_dicom_pdu_encode(int32_t handle, int32_t pdu_type, const char* payload) {
    if (!payload || pdu_type < SALUS_PDU_A_ASSOCIATE_RQ || pdu_type > SALUS_PDU_A_ABORT) {
        return SALUS_BYTES_ERR_INVALID;
    }
    size_t plen = strlen(payload);
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    if (plen + 6 > s->cap) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_TOO_LARGE;
    }
    uint32_t ulen = (uint32_t)plen;
    s->data[0] = (uint8_t)pdu_type;
    s->data[1] = 0x00;
    s->data[2] = (uint8_t)((ulen >> 24) & 0xFFu);
    s->data[3] = (uint8_t)((ulen >> 16) & 0xFFu);
    s->data[4] = (uint8_t)((ulen >> 8) & 0xFFu);
    s->data[5] = (uint8_t)(ulen & 0xFFu);
    memcpy(s->data + 6, payload, plen);
    s->len = plen + 6;
    int32_t out_len = (int32_t)s->len;
    pthread_mutex_unlock(&g_frames_mu);
    return out_len;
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
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    int32_t rc = s ? validate_pdu(s, NULL) : SALUS_BYTES_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_frames_mu);
    return rc;
}

int32_t salus_rt_bytes_dicom_pdu_payload_len(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    uint32_t plen = 0;
    int rc = validate_pdu(s, &plen);
    pthread_mutex_unlock(&g_frames_mu);
    if (rc < 0) return rc;
    return (int32_t)plen;
}

const char* salus_rt_bytes_dicom_pdu_payload_str(int32_t handle) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return "";
    }
    uint32_t plen = 0;
    if (validate_pdu(s, &plen) < 0 || !is_valid_utf8_no_nul(s->data + 6, (size_t)plen)) {
        pthread_mutex_unlock(&g_frames_mu);
        return "";
    }
    const char* out = copy_to_tls_decoded(s->data + 6, (size_t)plen);
    pthread_mutex_unlock(&g_frames_mu);
    return out;
}

int32_t salus_rt_bytes_truncate(int32_t handle, int32_t new_len) {
    pthread_mutex_lock(&g_frames_mu);
    FrameSlot* s = get_slot_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_NOT_FOUND;
    }
    if (new_len < 0 || (size_t)new_len > s->len) {
        pthread_mutex_unlock(&g_frames_mu);
        return SALUS_BYTES_ERR_INVALID;
    }
    s->len = (size_t)new_len;
    pthread_mutex_unlock(&g_frames_mu);
    return SALUS_BYTES_OK;
}
