#ifndef SALUS_RT_BYTES_H
#define SALUS_RT_BYTES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Flat status codes for bounded binary framing (MLLP, DICOM UL PDU) C ABI. */
enum salus_bytes_status {
    SALUS_BYTES_OK = 0,
    SALUS_BYTES_ERR_INVALID = -1,
    SALUS_BYTES_ERR_TOO_LARGE = -2,
    SALUS_BYTES_ERR_TRUNCATED = -3,
    SALUS_BYTES_ERR_BAD_MAGIC = -4,
    SALUS_BYTES_ERR_FULL = -5,
    SALUS_BYTES_ERR_NOT_FOUND = -6
};

/* Cross-backend contract limit enforced identically by standalone C99 and kcenon::container. */
#define SALUS_BYTES_MAX_HANDLES 256

/* DICOM Upper Layer PDU types (PS3.8 Section 9.3). */
enum salus_dicom_pdu_type {
    SALUS_PDU_A_ASSOCIATE_RQ = 0x01,
    SALUS_PDU_A_ASSOCIATE_AC = 0x02,
    SALUS_PDU_A_ASSOCIATE_RJ = 0x03,
    SALUS_PDU_P_DATA_TF      = 0x04,
    SALUS_PDU_A_RELEASE_RQ   = 0x05,
    SALUS_PDU_A_RELEASE_RP   = 0x06,
    SALUS_PDU_A_ABORT        = 0x07
};

/* Returns active framing backend name ("standalone-framing" or "kcenon::container"). */
const char* salus_rt_bytes_backend_name(void);

/* Allocates a bounded frame buffer handle (capacity 1..16777216 bytes). */
int32_t salus_rt_bytes_new(int32_t max_bytes);
int32_t salus_rt_bytes_len(int32_t handle);
int32_t salus_rt_bytes_free(int32_t handle);

/* MLLP framing: 0x0B <payload> 0x1C 0x0D.
 * salus_rt_bytes_mllp_decode validates UTF-8 without embedded NUL and returns "" fail-closed otherwise. */
int32_t salus_rt_bytes_mllp_encode(int32_t handle, const char* hl7_payload);
int32_t salus_rt_bytes_mllp_validate(int32_t handle);
const char* salus_rt_bytes_mllp_decode(int32_t handle);

/* Streaming byte-buffer reassembly for fragmented / pipelined MLLP TCP streams.
 * - clear: resets buffered length to 0 and clears popped frame cache.
 * - append_hex / append_str: appends raw bytes within max_bytes (or returns SALUS_BYTES_ERR_TOO_LARGE).
 * - mllp_pop_status: extracts the next complete 0x0B <utf8> 0x1C 0x0D frame from the buffer front,
 *   preserving trailing pipelined bytes. Returns payload byte length >= 0 on success,
 *   SALUS_BYTES_ERR_TRUNCATED (-3) if incomplete, SALUS_BYTES_ERR_BAD_MAGIC (-4) on bad framing/smuggling,
 *   or SALUS_BYTES_ERR_INVALID (-1) if payload is not valid UTF-8 without NUL.
 * - mllp_pop_payload: returns the payload from the most recent successful mllp_pop_status call. */
int32_t salus_rt_bytes_clear(int32_t handle);
int32_t salus_rt_bytes_append_hex(int32_t handle, const char* hex_chunk);
int32_t salus_rt_bytes_append_str(int32_t handle, const char* chunk);
int32_t salus_rt_bytes_mllp_pop_status(int32_t handle);
const char* salus_rt_bytes_mllp_pop_payload(int32_t handle);

/* DICOM UL PDU framing: u8 type, u8 reserved(0), u32_be length, payload[length].
 * salus_rt_bytes_dicom_pdu_payload_str validates UTF-8 without embedded NUL and returns "" fail-closed otherwise. */
int32_t salus_rt_bytes_dicom_pdu_encode(int32_t handle, int32_t pdu_type, const char* payload);
int32_t salus_rt_bytes_dicom_pdu_type(int32_t handle);
int32_t salus_rt_bytes_dicom_pdu_payload_len(int32_t handle);
const char* salus_rt_bytes_dicom_pdu_payload_str(int32_t handle);

/* Truncates stored frame length (0..current_len) for fail-closed parser verification. */
int32_t salus_rt_bytes_truncate(int32_t handle, int32_t new_len);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_BYTES_H */
