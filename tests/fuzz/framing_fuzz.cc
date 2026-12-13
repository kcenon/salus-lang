#include "salus_rt_bytes.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;

    int32_t cap = static_cast<int32_t>((data[0] % 16) * 64 + 64);
    int32_t h = salus_rt_bytes_new(cap);
    if (h < 1) return 0;

    std::string payload(reinterpret_cast<const char*>(data + 1), size - 1);
    for (char& c : payload) {
        if (c == '\0') c = ' ';
    }

    // Exercise MLLP encode/validate/decode/truncate paths.
    if (salus_rt_bytes_mllp_encode(h, payload.c_str()) == SALUS_BYTES_OK) {
        (void)salus_rt_bytes_len(h);
        (void)salus_rt_bytes_mllp_validate(h);
        (void)salus_rt_bytes_mllp_decode(h);
        int32_t len = salus_rt_bytes_len(h);
        if (len > 1) {
            (void)salus_rt_bytes_truncate(h, len / 2);
            (void)salus_rt_bytes_mllp_validate(h);
            (void)salus_rt_bytes_mllp_decode(h);
        }
    }

    // Exercise DICOM UL PDU encode/parse/truncate paths.
    int32_t pdu_type = static_cast<int32_t>(data[0] % 10);
    if (salus_rt_bytes_dicom_pdu_encode(h, pdu_type, payload.c_str()) == SALUS_BYTES_OK) {
        (void)salus_rt_bytes_dicom_pdu_type(h);
        (void)salus_rt_bytes_dicom_pdu_payload_len(h);
        (void)salus_rt_bytes_dicom_pdu_payload_str(h);
        int32_t len = salus_rt_bytes_len(h);
        if (len > 0) {
            (void)salus_rt_bytes_truncate(h, len - 1);
            (void)salus_rt_bytes_dicom_pdu_type(h);
            (void)salus_rt_bytes_dicom_pdu_payload_len(h);
        }
    }

    (void)salus_rt_bytes_free(h);
    // Stale handle must fail closed.
    (void)salus_rt_bytes_len(h);
    return 0;
}
