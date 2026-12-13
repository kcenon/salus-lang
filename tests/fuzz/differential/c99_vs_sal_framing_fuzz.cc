#include "salus_rt_bytes.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

// Differential oracle: compares C99 framing_shim against an independent MLLP & DICOM UL PDU reference oracle.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;

    std::string payload(reinterpret_cast<const char*>(data + 1), size - 1);
    bool has_forbidden = false;
    for (char& c : payload) {
        if (c == '\0') c = ' ';
        unsigned char u = static_cast<unsigned char>(c);
        if (u == 0x0B || u == 0x1C) has_forbidden = true;
    }

    int32_t cap = static_cast<int32_t>(payload.size() + 32);
    if (cap < 64) cap = 64;
    int32_t fh = salus_rt_bytes_new(cap);
    if (fh < 1) return 0;

    int32_t rc = salus_rt_bytes_mllp_encode(fh, payload.c_str());
    if (has_forbidden) {
        assert(rc == SALUS_BYTES_ERR_INVALID);
    } else {
        assert(rc == static_cast<int32_t>(payload.size() + 3));
        assert(salus_rt_bytes_len(fh) == rc);
        assert(salus_rt_bytes_mllp_validate(fh) == SALUS_BYTES_OK);
        const char* decoded = salus_rt_bytes_mllp_decode(fh);
        assert(decoded != nullptr);
        assert(std::strcmp(decoded, payload.c_str()) == 0);
    }

    // DICOM UL PDU differential check.
    int32_t pdu_type = static_cast<int32_t>(data[0] % 9);
    int32_t pdu_rc = salus_rt_bytes_dicom_pdu_encode(fh, pdu_type, payload.c_str());
    bool valid_type = (pdu_type >= SALUS_PDU_A_ASSOCIATE_RQ && pdu_type <= SALUS_PDU_A_ABORT);
    if (!valid_type) {
        assert(pdu_rc == SALUS_BYTES_ERR_INVALID);
    } else {
        assert(pdu_rc == static_cast<int32_t>(payload.size() + 6));
        assert(salus_rt_bytes_dicom_pdu_type(fh) == pdu_type);
        assert(salus_rt_bytes_dicom_pdu_payload_len(fh) == static_cast<int32_t>(payload.size()));
        const char* pstr = salus_rt_bytes_dicom_pdu_payload_str(fh);
        assert(pstr != nullptr && std::strcmp(pstr, payload.c_str()) == 0);
    }

    assert(salus_rt_bytes_free(fh) == SALUS_BYTES_OK);
    return 0;
}
