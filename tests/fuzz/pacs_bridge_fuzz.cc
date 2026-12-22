#include "salus_rt_pacs.h"
#if defined(SALUS_ENABLE_PACS_TLS_FUZZ)
#include "tls_bio_fuzz_common.hpp"
#endif

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;

#if defined(SALUS_ENABLE_PACS_TLS_FUZZ)
    // Exercise OpenSSL memory BIO handshake/X.509 parsing alongside DIMSE/DICOM fuzzing.
    salus::fuzz::fuzz_openssl_memory_bio(data, size);
#endif

#if defined(SALUS_ENABLE_PACS_FUZZ_HOOKS)
    const size_t pacs_capped = size > 16384u ? 16384u : size;
    (void)salus_rt_pacs_fuzz_ul_assoc_ac(data, pacs_capped);
    (void)salus_rt_pacs_fuzz_dataset_span(data, pacs_capped, 0);
    (void)salus_rt_pacs_fuzz_dataset_span(data, pacs_capped, 1);
#endif

    static const std::string dcm_path =
        "/tmp/salus_pacs_fuzz_" + std::to_string(getpid()) + ".dcm";
    static const std::string out_dcm_path =
        "/tmp/salus_pacs_out_fuzz_" + std::to_string(getpid()) + ".dcm";

    // 1. Fuzz DICOM Part 10 binary reader + fail-closed and PS3.15 Basic Profile de-identification.
    {
        std::ofstream out(dcm_path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }
    int32_t read_h = salus_rt_dicom_read_part10(dcm_path.c_str());
    if (read_h >= 1) {
        (void)salus_rt_dicom_get_tag(read_h, "00100010");
        (void)salus_rt_dicom_get_tag(read_h, "00100020");
        (void)salus_rt_dicom_deidentify_ps315(read_h);
        if (salus_rt_dicom_set_tag(read_h, "00280301", "CS", "NO") == SALUS_PACS_OK) {
            (void)salus_rt_dicom_deidentify_ps315(read_h);
            (void)salus_rt_dicom_get_tag(read_h, "00120062");
        }
        (void)salus_rt_dicom_free(read_h);
    }
    std::remove(dcm_path.c_str());

    // 2. Fuzz HL7 v2 ORM -> MWL bridge + DICOM tag writer + PS3.15 Basic Profile de-identifier.
    std::string hl7(reinterpret_cast<const char*>(data), size);
    for (char& c : hl7) {
        if (c == '\0') c = ' ';
    }
    int32_t ds = salus_rt_dicom_new();
    if (ds >= 1) {
        (void)salus_rt_bridge_hl7_orm_to_mwl(hl7.c_str(), ds);
        std::string short_val = hl7.substr(0, 64);
        (void)salus_rt_dicom_set_tag(ds, "00100010", "PN", short_val.c_str());
        (void)salus_rt_dicom_set_tag(ds, "00100020", "LO", short_val.c_str());
        (void)salus_rt_dicom_set_tag(ds, "00080060", "CS", "CT");
        std::string uid_val = "1.2.840.10008.99." + std::to_string(static_cast<unsigned>(data[0]) + 1u);
        (void)salus_rt_dicom_set_tag(ds, "0020000D", "UI", uid_val.c_str());

        // Without (0028,0301)="NO", PS3.15 de-identification must fail closed.
        (void)salus_rt_dicom_deidentify_ps315(ds);
        if (salus_rt_dicom_set_tag(ds, "00280301", "CS", "NO") == SALUS_PACS_OK) {
            if (salus_rt_dicom_deidentify_ps315(ds) == SALUS_PACS_OK) {
                (void)salus_rt_dicom_get_tag(ds, "00100010");
                (void)salus_rt_dicom_get_tag(ds, "00100020");
                (void)salus_rt_dicom_get_tag(ds, "00120062");
                (void)salus_rt_dicom_get_tag(ds, "00120063");
                (void)salus_rt_dicom_get_tag(ds, "0020000D");
                if (salus_rt_dicom_write_part10(ds, out_dcm_path.c_str()) == SALUS_PACS_OK) {
                    int32_t rt_h = salus_rt_dicom_read_part10(out_dcm_path.c_str());
                    if (rt_h >= 1) {
                        (void)salus_rt_dicom_get_tag(rt_h, "00120062");
                        (void)salus_rt_dicom_free(rt_h);
                    }
                    std::remove(out_dcm_path.c_str());
                }
            }
        }
        (void)salus_rt_dicom_free(ds);
    }
    return 0;
}
