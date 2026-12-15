/* Opt-in kcenon::container backend for runtime/abi/salus_rt_bytes.h.
 *
 * Tracks kcenon/container_system 'develop' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 *
 * Stores bounded MLLP and DICOM Upper Layer PDU frames inside thread-safe
 * kcenon::container::value_container instances with full C++ exception
 * containment across extern "C".
 */

#include "../abi/salus_rt_bytes.h"
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_CONTAINER) && SALUS_USE_KCENON_CONTAINER

#include <kcenon/container/container.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr std::size_t kMaxSlots = SALUS_BYTES_MAX_HANDLES;
constexpr int32_t kMaxFrameCap = 16 * 1024 * 1024;
constexpr const char* kFrameKey = "salus.frame";

struct ContainerFrameSlot {
    std::mutex mu;
    std::shared_ptr<kcenon::container::value_container> container;
    std::size_t cap = 0;
    std::size_t len = 0;
    std::string decoded;
};

struct ContainerRegistry {
    std::mutex mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<ContainerFrameSlot>, kMaxSlots> table;
};

ContainerRegistry& registry() noexcept {
    static auto* const state = new ContainerRegistry();
    return *state;
}

std::shared_ptr<ContainerFrameSlot> lookup_slot(int32_t handle) noexcept {
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
}

bool read_bytes_locked(const ContainerFrameSlot& slot, std::vector<uint8_t>& out) {
    if (!slot.container) return false;
    auto res = slot.container->get<std::vector<uint8_t>>(kFrameKey);
    if (res.is_err()) {
        out.clear();
        return slot.len == 0;
    }
    out = std::move(res.value());
    if (out.size() > slot.len) out.resize(slot.len);
    return true;
}

bool is_valid_utf8_no_nul(const unsigned char* s, std::size_t len) noexcept {
    std::size_t i = 0;
    while (i < len) {
        const unsigned char c = s[i];
        if (c == 0x00) return false;
        if (c < 0x80) {
            i += 1;
            continue;
        }
        if (c < 0xC2 || c > 0xF4) return false;
        const std::size_t w = (c < 0xE0) ? 2u : ((c < 0xF0) ? 3u : 4u);
        if (i + w > len) return false;
        for (std::size_t k = 1; k < w; ++k) {
            if ((s[i + k] & 0xC0u) != 0x80u) return false;
        }
        const unsigned char second = s[i + 1];
        if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second >= 0xA0) ||
            (c == 0xF0 && second < 0x90) || (c == 0xF4 && second >= 0x90)) {
            return false;
        }
        i += w;
    }
    return true;
}

int validate_pdu_bytes(const std::vector<uint8_t>& data, uint32_t* out_plen) noexcept {
    if (data.size() < 6) return SALUS_BYTES_ERR_TRUNCATED;
    const uint8_t ptype = data[0];
    if (ptype < SALUS_PDU_A_ASSOCIATE_RQ || ptype > SALUS_PDU_A_ABORT || data[1] != 0x00) {
        return SALUS_BYTES_ERR_BAD_MAGIC;
    }
    const uint32_t ulen =
        (static_cast<uint32_t>(data[2]) << 24) |
        (static_cast<uint32_t>(data[3]) << 16) |
        (static_cast<uint32_t>(data[4]) << 8) |
        static_cast<uint32_t>(data[5]);
    if (data.size() != static_cast<std::size_t>(ulen) + 6) return SALUS_BYTES_ERR_TRUNCATED;
    if (out_plen) *out_plen = ulen;
    return static_cast<int>(ptype);
}

} // namespace

extern "C" {

const char* salus_rt_bytes_backend_name(void) {
    return "kcenon::container";
}

int32_t salus_rt_bytes_new(int32_t max_bytes) {
    if (max_bytes < 1 || max_bytes > kMaxFrameCap) return SALUS_BYTES_ERR_INVALID;
    try {
        auto slot = std::make_shared<ContainerFrameSlot>();
        slot->container = std::make_shared<kcenon::container::value_container>();
        slot->container->set_message_type("salus.bytes.frame");
        slot->cap = static_cast<std::size_t>(max_bytes);
        slot->len = 0;

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.table.alloc_locked(std::move(slot), SALUS_BYTES_ERR_FULL);
    } catch (...) {
        return SALUS_BYTES_ERR_TOO_LARGE;
    }
}

int32_t salus_rt_bytes_len(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    std::lock_guard<std::mutex> lock(slot->mu);
    return static_cast<int32_t>(slot->len);
}

int32_t salus_rt_bytes_free(int32_t handle) {
    std::shared_ptr<ContainerFrameSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_BYTES_ERR_NOT_FOUND;
    }
    return SALUS_BYTES_OK;
}

int32_t salus_rt_bytes_mllp_encode(int32_t handle, const char* hl7_payload) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    if (!hl7_payload) return SALUS_BYTES_ERR_INVALID;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const std::size_t plen = std::strlen(hl7_payload);
        if (plen + 3 > slot->cap) return SALUS_BYTES_ERR_TOO_LARGE;
        for (std::size_t i = 0; i < plen; ++i) {
            const auto b = static_cast<uint8_t>(hl7_payload[i]);
            if (b == 0x0B || b == 0x1C) return SALUS_BYTES_ERR_INVALID;
        }
        std::vector<uint8_t> buf;
        buf.reserve(plen + 3);
        buf.push_back(0x0B);
        buf.insert(buf.end(),
                   reinterpret_cast<const uint8_t*>(hl7_payload),
                   reinterpret_cast<const uint8_t*>(hl7_payload) + plen);
        buf.push_back(0x1C);
        buf.push_back(0x0D);
        slot->container->set(kFrameKey, buf);
        slot->len = buf.size();
        return static_cast<int32_t>(slot->len);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

int32_t salus_rt_bytes_mllp_validate(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::vector<uint8_t> data;
        if (!read_bytes_locked(*slot, data) || data.size() < 3) {
            return SALUS_BYTES_ERR_TRUNCATED;
        }
        if (data[0] != 0x0B) return SALUS_BYTES_ERR_BAD_MAGIC;
        if (data[data.size() - 2] != 0x1C || data[data.size() - 1] != 0x0D) {
            return SALUS_BYTES_ERR_TRUNCATED;
        }
        return SALUS_BYTES_OK;
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

const char* salus_rt_bytes_mllp_decode(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::vector<uint8_t> data;
        if (!read_bytes_locked(*slot, data) || data.size() < 3) return "";
        if (data[0] != 0x0B || data[data.size() - 2] != 0x1C || data[data.size() - 1] != 0x0D) {
            return "";
        }
        if (!is_valid_utf8_no_nul(data.data() + 1, data.size() - 3)) {
            return "";
        }
        static thread_local std::string tls_mllp;
        tls_mllp.assign(reinterpret_cast<const char*>(data.data() + 1), data.size() - 3);
        return tls_mllp.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_bytes_dicom_pdu_encode(int32_t handle, int32_t pdu_type, const char* payload) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    if (!payload || pdu_type < SALUS_PDU_A_ASSOCIATE_RQ || pdu_type > SALUS_PDU_A_ABORT) {
        return SALUS_BYTES_ERR_INVALID;
    }
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const std::size_t plen = std::strlen(payload);
        if (plen + 6 > slot->cap) return SALUS_BYTES_ERR_TOO_LARGE;
        const auto ulen = static_cast<uint32_t>(plen);
        std::vector<uint8_t> buf;
        buf.reserve(plen + 6);
        buf.push_back(static_cast<uint8_t>(pdu_type));
        buf.push_back(0x00);
        buf.push_back(static_cast<uint8_t>((ulen >> 24) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((ulen >> 16) & 0xFFu));
        buf.push_back(static_cast<uint8_t>((ulen >> 8) & 0xFFu));
        buf.push_back(static_cast<uint8_t>(ulen & 0xFFu));
        buf.insert(buf.end(),
                   reinterpret_cast<const uint8_t*>(payload),
                   reinterpret_cast<const uint8_t*>(payload) + plen);
        slot->container->set(kFrameKey, buf);
        slot->len = buf.size();
        return static_cast<int32_t>(slot->len);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

int32_t salus_rt_bytes_dicom_pdu_type(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::vector<uint8_t> data;
        if (!read_bytes_locked(*slot, data)) return SALUS_BYTES_ERR_TRUNCATED;
        return validate_pdu_bytes(data, nullptr);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

int32_t salus_rt_bytes_dicom_pdu_payload_len(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::vector<uint8_t> data;
        if (!read_bytes_locked(*slot, data)) return SALUS_BYTES_ERR_TRUNCATED;
        uint32_t plen = 0;
        const int rc = validate_pdu_bytes(data, &plen);
        if (rc < 0) return rc;
        return static_cast<int32_t>(plen);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

const char* salus_rt_bytes_dicom_pdu_payload_str(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::vector<uint8_t> data;
        if (!read_bytes_locked(*slot, data)) return "";
        uint32_t plen = 0;
        if (validate_pdu_bytes(data, &plen) < 0 ||
            !is_valid_utf8_no_nul(data.data() + 6, static_cast<std::size_t>(plen))) {
            return "";
        }
        static thread_local std::string tls_pdu;
        tls_pdu.assign(reinterpret_cast<const char*>(data.data() + 6), static_cast<std::size_t>(plen));
        return tls_pdu.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_bytes_truncate(int32_t handle, int32_t new_len) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (new_len < 0 || static_cast<std::size_t>(new_len) > slot->len) {
            return SALUS_BYTES_ERR_INVALID;
        }
        std::vector<uint8_t> data;
        if (!read_bytes_locked(*slot, data)) return SALUS_BYTES_ERR_INVALID;
        data.resize(static_cast<std::size_t>(new_len));
        slot->container->set(kFrameKey, data);
        slot->len = data.size();
        return SALUS_BYTES_OK;
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_CONTAINER */
