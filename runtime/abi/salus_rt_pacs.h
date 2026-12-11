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

/* Returns active PACS/DICOM backend name ("standalone-dicom" or "kcenon::pacs+dicom_bridge"). */
const char* salus_rt_pacs_backend_name(void);

/* DICOM Part 10 dataset lifecycle & Explicit VR Little Endian I/O. */
int32_t salus_rt_dicom_new(void);
int32_t salus_rt_dicom_set_tag(int32_t handle, const char* tag_hex, const char* vr, const char* value);
const char* salus_rt_dicom_get_tag(int32_t handle, const char* tag_hex);
int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path);
int32_t salus_rt_dicom_read_part10(const char* path);
int32_t salus_rt_dicom_deidentify_ps315(int32_t handle);
int32_t salus_rt_dicom_free(int32_t handle);

/* HL7 v2 ORM^O01 -> DICOM Modality Worklist (MWL) bridge helper. */
int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_PACS_H */
