#include "salus_rt_pacs.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <unistd.h>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;

    static const std::string dcm_path =
        "/tmp/salus_pacs_fuzz_" + std::to_string(getpid()) + ".dcm";

    // 1. Fuzz DICOM Part 10 binary reader on arbitrary raw bytes.
    {
        std::ofstream out(dcm_path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }
    int32_t read_h = salus_rt_dicom_read_part10(dcm_path.c_str());
    if (read_h >= 1) {
        (void)salus_rt_dicom_get_tag(read_h, "00100010");
        (void)salus_rt_dicom_get_tag(read_h, "00100020");
        (void)salus_rt_dicom_deidentify_ps315(read_h);
        (void)salus_rt_dicom_free(read_h);
    }
    std::remove(dcm_path.c_str());

    // 2. Fuzz HL7 v2 ORM -> MWL bridge + DICOM tag writer/deidentifier.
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
        (void)salus_rt_dicom_deidentify_ps315(ds);
        (void)salus_rt_dicom_free(ds);
    }
    return 0;
}
