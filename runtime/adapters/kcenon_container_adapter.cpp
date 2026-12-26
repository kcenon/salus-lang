/* Opt-in kcenon::container backend for runtime/abi/salus_rt_bytes.h.
 *
 * Tracks kcenon/container_system 'main' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF).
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
    std::vector<uint8_t> data;
    std::size_t cap = 0;
    std::size_t len = 0;
    std::string popped;
    bool has_popped = false;
};

struct ContainerRegistry {
    struct Inner {
        std::mutex mu;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<ContainerFrameSlot>, kMaxSlots> table;

        ~Inner() {
            std::array<std::shared_ptr<ContainerFrameSlot>, kMaxSlots> remaining{};
            {
                std::lock_guard<std::mutex> lock(mu);
                remaining = table.drain_locked();
            }
            remaining.fill({});
        }
    };
    union Storage {
        Inner inner;
        Storage() : inner() {}
        ~Storage() {}
        Storage(const Storage&) = delete;
        Storage& operator=(const Storage&) = delete;
    } storage;

    std::mutex& mu = storage.inner.mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<ContainerFrameSlot>, kMaxSlots>& table =
        storage.inner.table;

    ~ContainerRegistry();
};

std::atomic<bool> g_container_registry_destroyed{false};

ContainerRegistry::~ContainerRegistry() {
    const bool quiesced = salus::rt::exit_quiesce_registry().quiesce_all_pools();
    if (g_container_registry_destroyed.exchange(true, std::memory_order_acq_rel)) return;
    if (!quiesced) return;
    storage.inner.~Inner();
}

ContainerRegistry& registry() noexcept {
    static ContainerRegistry state;
    return state;
}

std::shared_ptr<ContainerFrameSlot> lookup_slot(int32_t handle) noexcept {
    if (g_container_registry_destroyed.load(std::memory_order_acquire)) return {};
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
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

int validate_mllp_bytes(const std::vector<uint8_t>& data) noexcept {
    if (data.size() < 3) return SALUS_BYTES_ERR_TRUNCATED;
    if (data[0] != 0x0B) return SALUS_BYTES_ERR_BAD_MAGIC;
    if (data[data.size() - 2] != 0x1C || data[data.size() - 1] != 0x0D) {
        return SALUS_BYTES_ERR_TRUNCATED;
    }
    for (std::size_t i = 1; i + 2 < data.size(); ++i) {
        if (data[i] == 0x0B || data[i] == 0x1C) {
            return SALUS_BYTES_ERR_BAD_MAGIC;
        }
    }
    return SALUS_BYTES_OK;
}

int hex_nibble_val(unsigned char c) noexcept {
    if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
    return -1;
}

} // namespace

extern "C" {

const char* salus_rt_bytes_backend_name(void) {
    return "kcenon::container";
}

int32_t salus_rt_bytes_new(int32_t max_bytes) {
    if (g_container_registry_destroyed.load(std::memory_order_acquire)) return SALUS_BYTES_ERR_FULL;
    if (max_bytes < 1 || max_bytes > kMaxFrameCap) return SALUS_BYTES_ERR_INVALID;
    try {
        auto slot = std::make_shared<ContainerFrameSlot>();
        slot->container = std::make_shared<kcenon::container::value_container>();
        slot->container->set_message_type("salus.bytes.frame");
        slot->cap = static_cast<std::size_t>(max_bytes);
        slot->len = 0;

        if (g_container_registry_destroyed.load(std::memory_order_acquire)) return SALUS_BYTES_ERR_FULL;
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
    if (g_container_registry_destroyed.load(std::memory_order_acquire)) return SALUS_BYTES_ERR_NOT_FOUND;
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
        slot->data.clear();
        slot->data.reserve(plen + 3);
        slot->data.push_back(0x0B);
        slot->data.insert(slot->data.end(),
                          reinterpret_cast<const uint8_t*>(hl7_payload),
                          reinterpret_cast<const uint8_t*>(hl7_payload) + plen);
        slot->data.push_back(0x1C);
        slot->data.push_back(0x0D);
        slot->container->set(kFrameKey, slot->data);
        slot->len = slot->data.size();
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
        if (slot->data.empty()) {
            return SALUS_BYTES_ERR_TRUNCATED;
        }
        return validate_mllp_bytes(slot->data);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

const char* salus_rt_bytes_mllp_decode(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (validate_mllp_bytes(slot->data) != SALUS_BYTES_OK) {
            return "";
        }
        if (!is_valid_utf8_no_nul(slot->data.data() + 1, slot->data.size() - 3)) {
            return "";
        }
        static thread_local std::string tls_mllp;
        tls_mllp.assign(reinterpret_cast<const char*>(slot->data.data() + 1), slot->data.size() - 3);
        return tls_mllp.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_bytes_clear(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        slot->data.clear();
        slot->container->set(kFrameKey, slot->data);
        slot->len = 0;
        slot->popped.clear();
        slot->has_popped = false;
        return SALUS_BYTES_OK;
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

int32_t salus_rt_bytes_append_hex(int32_t handle, const char* hex_chunk) {
    if (!hex_chunk) return SALUS_BYTES_ERR_INVALID;
    const std::size_t hlen = std::strlen(hex_chunk);
    if ((hlen % 2u) != 0u) return SALUS_BYTES_ERR_INVALID;
    for (std::size_t i = 0; i < hlen; ++i) {
        if (hex_nibble_val(static_cast<unsigned char>(hex_chunk[i])) < 0) {
            return SALUS_BYTES_ERR_INVALID;
        }
    }
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    const std::size_t nbytes = hlen / 2u;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (nbytes > slot->cap - slot->data.size()) return SALUS_BYTES_ERR_TOO_LARGE;
        slot->data.reserve(slot->data.size() + nbytes);
        for (std::size_t i = 0; i < nbytes; ++i) {
            const int hi = hex_nibble_val(static_cast<unsigned char>(hex_chunk[i * 2u]));
            const int lo = hex_nibble_val(static_cast<unsigned char>(hex_chunk[i * 2u + 1u]));
            slot->data.push_back(static_cast<uint8_t>((hi << 4) | lo));
        }
        slot->container->set(kFrameKey, slot->data);
        slot->len = slot->data.size();
        return static_cast<int32_t>(slot->len);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

int32_t salus_rt_bytes_append_str(int32_t handle, const char* chunk) {
    if (!chunk) return SALUS_BYTES_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    const std::size_t nbytes = std::strlen(chunk);
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (nbytes > slot->cap - slot->data.size()) return SALUS_BYTES_ERR_TOO_LARGE;
        if (nbytes > 0) {
            const auto* raw = reinterpret_cast<const uint8_t*>(chunk);
            slot->data.insert(slot->data.end(), raw, raw + nbytes);
            slot->container->set(kFrameKey, slot->data);
            slot->len = slot->data.size();
        }
        return static_cast<int32_t>(slot->len);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

int32_t salus_rt_bytes_mllp_pop_status(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        slot->popped.clear();
        slot->has_popped = false;
        if (slot->data.empty()) return SALUS_BYTES_ERR_TRUNCATED;
        if (slot->data[0] != 0x0B) return SALUS_BYTES_ERR_BAD_MAGIC;
        for (std::size_t i = 1; i < slot->data.size(); ++i) {
            if (slot->data[i] == 0x0B) return SALUS_BYTES_ERR_BAD_MAGIC;
            if (slot->data[i] == 0x1C) {
                if (i + 1 >= slot->data.size()) return SALUS_BYTES_ERR_TRUNCATED;
                if (slot->data[i + 1] != 0x0D) return SALUS_BYTES_ERR_BAD_MAGIC;
                const std::size_t plen = i - 1;
                if (!is_valid_utf8_no_nul(slot->data.data() + 1, plen)) {
                    return SALUS_BYTES_ERR_INVALID;
                }
                slot->popped.assign(reinterpret_cast<const char*>(slot->data.data() + 1), plen);
                slot->has_popped = true;
                slot->data.erase(slot->data.begin(), slot->data.begin() + static_cast<std::ptrdiff_t>(i + 2));
                slot->container->set(kFrameKey, slot->data);
                slot->len = slot->data.size();
                return static_cast<int32_t>(plen);
            }
        }
        return SALUS_BYTES_ERR_TRUNCATED;
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

const char* salus_rt_bytes_mllp_pop_payload(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!slot->has_popped) return "";
        static thread_local std::string tls_pop;
        tls_pop = slot->popped;
        return tls_pop.c_str();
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
        slot->data.clear();
        slot->data.reserve(plen + 6);
        slot->data.push_back(static_cast<uint8_t>(pdu_type));
        slot->data.push_back(0x00);
        slot->data.push_back(static_cast<uint8_t>((ulen >> 24) & 0xFFu));
        slot->data.push_back(static_cast<uint8_t>((ulen >> 16) & 0xFFu));
        slot->data.push_back(static_cast<uint8_t>((ulen >> 8) & 0xFFu));
        slot->data.push_back(static_cast<uint8_t>(ulen & 0xFFu));
        slot->data.insert(slot->data.end(),
                          reinterpret_cast<const uint8_t*>(payload),
                          reinterpret_cast<const uint8_t*>(payload) + plen);
        slot->container->set(kFrameKey, slot->data);
        slot->len = slot->data.size();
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
        return validate_pdu_bytes(slot->data, nullptr);
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

int32_t salus_rt_bytes_dicom_pdu_payload_len(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_BYTES_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        uint32_t plen = 0;
        const int rc = validate_pdu_bytes(slot->data, &plen);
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
        uint32_t plen = 0;
        if (validate_pdu_bytes(slot->data, &plen) < 0 ||
            !is_valid_utf8_no_nul(slot->data.data() + 6, static_cast<std::size_t>(plen))) {
            return "";
        }
        static thread_local std::string tls_pdu;
        tls_pdu.assign(reinterpret_cast<const char*>(slot->data.data() + 6), static_cast<std::size_t>(plen));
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
        if (new_len < 0 || static_cast<std::size_t>(new_len) > slot->data.size()) {
            return SALUS_BYTES_ERR_INVALID;
        }
        slot->data.resize(static_cast<std::size_t>(new_len));
        slot->container->set(kFrameKey, slot->data);
        slot->len = slot->data.size();
        return SALUS_BYTES_OK;
    } catch (...) {
        return SALUS_BYTES_ERR_INVALID;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_CONTAINER */
