#ifndef SALUS_RT_PACS_H
#define SALUS_RT_PACS_H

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
    SALUS_PACS_ERR_NOT_FOUND = -6
};

/* Cross-backend contract limit enforced identically by standalone C99 and kcenon::pacs. */
#define SALUS_PACS_MAX_DATASETS 128

/* Returns active PACS/DICOM backend name ("standalone-dicom" or "kcenon::pacs+pacs_bridge"). */
const char* salus_rt_pacs_backend_name(void);

/* DICOM Part 10 dataset lifecycle & Explicit VR Little Endian I/O. */
int32_t salus_rt_dicom_new(void);
/* Sets a string-VR tag (the 17 DICOM string VRs: AE/AS/CS/DA/DS/DT/IS/LO/LT/PN/SH/ST/TM/UC/UI/UR/UT).
 * Returns SALUS_PACS_ERR_INVALID (-1) for binary/sequence/unknown VRs or malformed tag hex. */
int32_t salus_rt_dicom_set_tag(int32_t handle, const char* tag_hex, const char* vr, const char* value);
/* Returns tag text as valid UTF-8 without NUL; returns "" for absent, binary/numeric VR, or non-UTF-8 values. */
const char* salus_rt_dicom_get_tag(int32_t handle, const char* tag_hex);
int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path);
int32_t salus_rt_dicom_read_part10(const char* path);
int32_t salus_rt_dicom_deidentify_ps315(int32_t handle);
int32_t salus_rt_dicom_free(int32_t handle);

/* HL7 v2 ORM^O01 -> DICOM Modality Worklist (MWL) bridge helper. */
int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle);

/* DICOM Verification (DIMSE C-ECHO, SOP Class 1.2.840.10008.1.1) SCP/SCU helpers. */
int32_t salus_rt_dimse_echo_scp_start(const char* ae_title, int32_t port);
int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle);
int32_t salus_rt_dimse_c_echo(const char* host, int32_t port,
                              const char* calling_ae, const char* called_ae,
                              int32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_PACS_H */
