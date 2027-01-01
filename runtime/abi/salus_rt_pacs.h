#ifndef SALUS_RT_PACS_H
#define SALUS_RT_PACS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Flat status codes for DICOM Part 10, PACS, and HL7/FHIR bridge C ABI. */
enum salus_pacs_status {
    SALUS_PACS_OK = 0,
    SALUS_PACS_ERR_INVALID = -1,
    SALUS_PACS_ERR_IO = -2,
    SALUS_PACS_ERR_BAD_DICM = -3,
    SALUS_PACS_ERR_CHARSET = -4,
    SALUS_PACS_ERR_FULL = -5,
    SALUS_PACS_ERR_NOT_FOUND = -6,
    SALUS_PACS_ERR_SANDBOX = -8
};

/* Cross-backend contract limits enforced identically by standalone C99 and kcenon::pacs. */
#define SALUS_PACS_MAX_DATASETS 128
#define SALUS_PACS_MAX_SCP_CONCURRENCY 16

/* CL-56 tag presence / value state for distinguishing absent vs empty vs populated attributes. */
enum salus_dicom_tag_state {
    SALUS_TAG_ABSENT = 0,
    SALUS_TAG_EMPTY = 1,
    SALUS_TAG_VALUE = 2
};

/* Returns active PACS/DICOM backend name ("standalone-dicom" or "kcenon::pacs+pacs_bridge"). */
const char* salus_rt_pacs_backend_name(void);

/* DICOM Part 10 dataset lifecycle & Explicit/Implicit VR Little Endian I/O. */
int32_t salus_rt_dicom_new(void);
/* Sets a string-VR tag (the 17 DICOM string VRs: AE/AS/CS/DA/DS/DT/IS/LO/LT/PN/SH/ST/TM/UC/UI/UR/UT).
 * Returns SALUS_PACS_ERR_INVALID (-1) for binary/sequence/unknown VRs or malformed tag hex. */
int32_t salus_rt_dicom_set_tag(int32_t handle, const char* tag_hex, const char* vr, const char* value);
/* Returns tag text decoded to valid UTF-8 (via dataset SpecificCharacterSet) without NUL;
 * returns "" for absent, binary/numeric/SQ VR, or charset decode failure (CL-50). */
const char* salus_rt_dicom_get_tag(int32_t handle, const char* tag_hex);
/* CL-56: distinguishes SALUS_TAG_ABSENT (0), SALUS_TAG_EMPTY (1), SALUS_TAG_VALUE (2), or negative error (<0). */
int32_t salus_rt_dicom_tag_state(int32_t handle, const char* tag_hex);
/* Like tag_state, but returns SALUS_PACS_ERR_INVALID (-1) when tag is binary/numeric/SQ VR. */
int32_t salus_rt_dicom_get_tag_str_status(int32_t handle, const char* tag_hex);
/* Returns 2-character VR string (e.g. "PN", "US", "OW", "SQ") or "" if absent/invalid. */
const char* salus_rt_dicom_get_tag_vr(int32_t handle, const char* tag_hex);
/* Returns raw stored byte length >= 0 or SALUS_PACS_ERR_NOT_FOUND (-6) if absent/invalid handle. */
int32_t salus_rt_dicom_get_tag_len(int32_t handle, const char* tag_hex);

/* Binary and numeric VR setters/getters (US, UL, SS, SL, FL, FD, AT, OB, OW, UN, etc.). */
int32_t salus_rt_dicom_set_tag_u16(int32_t handle, const char* tag_hex, int32_t value);
int32_t salus_rt_dicom_set_tag_u32(int32_t handle, const char* tag_hex, int64_t value);
int32_t salus_rt_dicom_set_tag_i16(int32_t handle, const char* tag_hex, int32_t value);
int32_t salus_rt_dicom_set_tag_i32(int32_t handle, const char* tag_hex, int32_t value);
int32_t salus_rt_dicom_set_tag_f32(int32_t handle, const char* tag_hex, double value);
int32_t salus_rt_dicom_set_tag_f64(int32_t handle, const char* tag_hex, double value);
int32_t salus_rt_dicom_set_tag_at(int32_t handle, const char* tag_hex, const char* target_tag_hex);
int32_t salus_rt_dicom_set_tag_bytes_hex(int32_t handle, const char* tag_hex, const char* vr, const char* hex_bytes);
int32_t salus_rt_dicom_set_tag_bytes_from_file(int32_t handle, const char* tag_hex, const char* vr, const char* raw_path);
int32_t salus_rt_dicom_get_tag_u16(int32_t handle, const char* tag_hex);
int64_t salus_rt_dicom_get_tag_i64(int32_t handle, const char* tag_hex);
double salus_rt_dicom_get_tag_f64(int32_t handle, const char* tag_hex);
const char* salus_rt_dicom_get_tag_at(int32_t handle, const char* tag_hex);
const char* salus_rt_dicom_get_tag_bytes_hex(int32_t handle, const char* tag_hex);
const char* salus_rt_dicom_get_tag_sha256(int32_t handle, const char* tag_hex);

/* Checked fetch + thread-local accessors distinguishing OK (0), NOT_FOUND (-6), and INVALID (-1). */
int32_t salus_rt_dicom_fetch_tag_i64(int32_t handle, const char* tag_hex);
int64_t salus_rt_dicom_last_i64(void);
int32_t salus_rt_dicom_fetch_tag_f64(int32_t handle, const char* tag_hex);
double salus_rt_dicom_last_f64(void);
int32_t salus_rt_dicom_fetch_tag_at(int32_t handle, const char* tag_hex);
int32_t salus_rt_dicom_fetch_tag_bytes_hex(int32_t handle, const char* tag_hex);
int32_t salus_rt_dicom_fetch_tag_sha256(int32_t handle, const char* tag_hex);
const char* salus_rt_dicom_last_str(void);

/* Sequence (SQ) item accessors. */
int32_t salus_rt_dicom_seq_count(int32_t handle, const char* seq_tag_hex);
int32_t salus_rt_dicom_seq_add_item(int32_t handle, const char* seq_tag_hex);
int32_t salus_rt_dicom_seq_set_tag(int32_t handle, const char* seq_tag_hex, int32_t item_idx,
                                   const char* item_tag_hex, const char* vr, const char* value);
const char* salus_rt_dicom_seq_get_tag(int32_t handle, const char* seq_tag_hex, int32_t item_idx,
                                       const char* item_tag_hex);

int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path);
int32_t salus_rt_dicom_write_part10_ts(int32_t handle, const char* path, const char* transfer_syntax_uid);
int32_t salus_rt_dicom_read_part10(const char* path);
int32_t salus_rt_dicom_deidentify_ps315(int32_t handle);
int32_t salus_rt_dicom_free(int32_t handle);

/* CL-75: Process-isolated sandboxed DICOM frame decoder (separate child process with closed FDs
 * and resource limits; populates last_str with decoded frame hex and last_i64 with child PID).
 * fault_mode: 0=normal decode, 1=inject child crash, 2=verify unauthorized open denial, 3=timeout kill. */
int32_t salus_rt_dicom_decode_frame_sandboxed(const char* dcm_path, int32_t frame_idx,
                                              int32_t timeout_ms, int32_t fault_mode);

/* CL-68: Deterministic non-contracted IEEE-754 CPU measurement kernels (no FMA contraction,
 * no SIMD reassociation, no dynamic CPU dispatch; result retrieved via salus_rt_dicom_last_f64). */
int32_t salus_rt_pacs_det_roi_mean_hu(const char* le16_hex, int32_t signed_rep,
                                      double slope, double intercept);
int32_t salus_rt_pacs_det_distance3_mm(double ax, double ay, double az,
                                       double bx, double by, double bz);

/* HL7 v2 ORM^O01 -> DICOM Modality Worklist (MWL) bridge helpers (UTF-8 and raw-hex strict charset). */
int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle);
int32_t salus_rt_bridge_hl7_orm_hex_to_mwl(const char* hl7_orm_hex, int32_t dst_dicom_handle);

/* DICOM Verification (C-ECHO) & Storage (C-STORE) SCP/SCU over TCP and TLS 1.3 / mTLS.
 * Legacy start helpers bind loopback (127.0.0.1); *_bind variants resolve an explicit
 * bind_host (e.g. "0.0.0.0", "::1", "::", interface IP, or hostname) with bounded association concurrency. */
int32_t salus_rt_dimse_echo_scp_start(const char* ae_title, int32_t port);
int32_t salus_rt_dimse_echo_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port);
int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle);
int32_t salus_rt_dimse_store_scp_start(const char* ae_title, int32_t port, const char* store_dir);
int32_t salus_rt_dimse_store_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port,
                                            const char* store_dir);
int32_t salus_rt_dimse_store_scp_start_tls(const char* ae_title, int32_t port, const char* store_dir,
                                           const char* cert_pem, const char* key_pem, const char* ca_pem);
int32_t salus_rt_dimse_store_scp_start_tls_bind(const char* bind_host, const char* ae_title, int32_t port,
                                                const char* store_dir,
                                                const char* cert_pem, const char* key_pem, const char* ca_pem);
int32_t salus_rt_dimse_store_scp_start_mtls_ae(const char* ae_title, int32_t port, const char* store_dir,
                                               const char* cert_pem, const char* key_pem, const char* ca_pem);
int32_t salus_rt_dimse_store_scp_start_mtls_ae_bind(const char* bind_host, const char* ae_title, int32_t port,
                                                    const char* store_dir,
                                                    const char* cert_pem, const char* key_pem, const char* ca_pem);
int32_t salus_rt_dimse_scp_port(int32_t server_handle);
int32_t salus_rt_dimse_scp_received_count(int32_t server_handle);
int32_t salus_rt_dimse_scp_stop(int32_t server_handle);
int32_t salus_rt_dimse_c_echo(const char* host, int32_t port,
                              const char* calling_ae, const char* called_ae,
                              int32_t timeout_ms);
int32_t salus_rt_dimse_c_echo_tls(const char* host, int32_t port,
                                  const char* calling_ae, const char* called_ae,
                                  const char* ca_pem, const char* client_cert_pem, const char* client_key_pem,
                                  int32_t timeout_ms);
int32_t salus_rt_dimse_c_store(const char* host, int32_t port,
                               const char* calling_ae, const char* called_ae,
                               int32_t dataset_handle, int32_t timeout_ms);
int32_t salus_rt_dimse_c_store_tls(const char* host, int32_t port,
                                   const char* calling_ae, const char* called_ae,
                                   int32_t dataset_handle,
                                   const char* ca_pem, const char* client_cert_pem, const char* client_key_pem,
                                   int32_t timeout_ms);

#if defined(SALUS_ENABLE_PACS_FUZZ_HOOKS)
/* In-memory UL A-ASSOCIATE-AC and DICOM dataset parser fuzz hooks (no live sockets). */
int32_t salus_rt_pacs_fuzz_ul_assoc_ac(const uint8_t* data, size_t len);
int32_t salus_rt_pacs_fuzz_dataset_span(const uint8_t* data, size_t len, int32_t explicit_vr);
#endif

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_PACS_H */
