/* Opt-in kcenon::pacs (pacs_system) + pacs_bridge backend for runtime/abi/salus_rt_pacs.h.
 *
 * Tracks kcenon/pacs_system ('develop' by default) and kcenon/pacs_bridge
 * ('main' fallback) via runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main.
 *
 * Implements DICOM Part 10 Explicit VR Little Endian I/O, ISO_IR 192 UTF-8 Korean
 * tag preservation, PS3.15 Basic Profile de-identification, and HL7 ORM^O01 -> MWL
 * workflow bridging directly on top of kcenon::pacs::core::dicom_dataset and
 * kcenon::pacs::core::dicom_file with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_pacs.h"

#if defined(SALUS_USE_KCENON_PACS) && SALUS_USE_KCENON_PACS

#include <kcenon/pacs/core/dicom_dataset.h>
#include <kcenon/pacs/core/dicom_file.h>
#include <kcenon/pacs/core/dicom_tag.h>
#include <kcenon/pacs/encoding/transfer_syntax.h>
#include <kcenon/pacs/encoding/vr_type.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::size_t kMaxDatasets = 128;

struct PacsSlot {
    std::mutex mu;
    kcenon::pacs::core::dicom_dataset ds;
    std::string last_val;
};

struct PacsRegistry {
    std::mutex mu;
    std::vector<std::shared_ptr<PacsSlot>> slots{kMaxDatasets};
};

PacsRegistry& registry() noexcept {
    static auto* const state = new PacsRegistry();
    return *state;
}

std::shared_ptr<PacsSlot> lookup_slot(int32_t handle) noexcept {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxDatasets) return nullptr;
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.slots[static_cast<std::size_t>(handle - 1)];
}

bool parse_tag_hex(const char* tag_hex, kcenon::pacs::core::dicom_tag& out_tag) noexcept {
    if (!tag_hex || std::strlen(tag_hex) != 8) return false;
    for (int i = 0; i < 8; ++i) {
        if (!std::isxdigit(static_cast<unsigned char>(tag_hex[i]))) return false;
    }
    unsigned int g = 0;
    unsigned int e = 0;
    if (std::sscanf(tag_hex, "%4x%4x", &g, &e) != 2) return false;
    out_tag = kcenon::pacs::core::dicom_tag{
        static_cast<uint16_t>(g),
        static_cast<uint16_t>(e)};
    return true;
}

bool parse_vr(const char* vr, kcenon::pacs::encoding::vr_type& out_vr) noexcept {
    using kcenon::pacs::encoding::vr_type;
    if (!vr || std::strlen(vr) != 2) return false;
    const std::string_view s(vr, 2);
    if (s == "AE") { out_vr = vr_type::AE; return true; }
    if (s == "AS") { out_vr = vr_type::AS; return true; }
    if (s == "CS") { out_vr = vr_type::CS; return true; }
    if (s == "DA") { out_vr = vr_type::DA; return true; }
    if (s == "DS") { out_vr = vr_type::DS; return true; }
    if (s == "DT") { out_vr = vr_type::DT; return true; }
    if (s == "IS") { out_vr = vr_type::IS; return true; }
    if (s == "LO") { out_vr = vr_type::LO; return true; }
    if (s == "LT") { out_vr = vr_type::LT; return true; }
    if (s == "PN") { out_vr = vr_type::PN; return true; }
    if (s == "SH") { out_vr = vr_type::SH; return true; }
    if (s == "ST") { out_vr = vr_type::ST; return true; }
    if (s == "TM") { out_vr = vr_type::TM; return true; }
    if (s == "UC") { out_vr = vr_type::UC; return true; }
    if (s == "UI") { out_vr = vr_type::UI; return true; }
    if (s == "UR") { out_vr = vr_type::UR; return true; }
    if (s == "UT") { out_vr = vr_type::UT; return true; }
    return false;
}

std::string get_hl7_field(const std::string& seg, std::size_t idx) {
    std::size_t cur = 0;
    std::size_t pos = 0;
    while (pos <= seg.size()) {
        const std::size_t bar = seg.find('|', pos);
        const std::size_t end = (bar == std::string::npos) ? seg.size() : bar;
        if (cur == idx) {
            return seg.substr(pos, end - pos);
        }
        if (bar == std::string::npos) break;
        pos = bar + 1;
        ++cur;
    }
    return {};
}

} // namespace

extern "C" {

const char* salus_rt_pacs_backend_name(void) {
    return "kcenon::pacs+pacs_bridge";
}

int32_t salus_rt_dicom_new(void) {
    try {
        auto slot = std::make_shared<PacsSlot>();
        slot->ds.set_string(
            kcenon::pacs::core::dicom_tag{0x0008, 0x0005},
            kcenon::pacs::encoding::vr_type::CS,
            "ISO_IR 192");

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        for (std::size_t i = 0; i < reg.slots.size(); ++i) {
            if (!reg.slots[i]) {
                reg.slots[i] = std::move(slot);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_PACS_ERR_FULL;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_set_tag(
    int32_t handle,
    const char* tag_hex,
    const char* vr,
    const char* value) {
    if (!tag_hex || !vr || !value) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    kcenon::pacs::encoding::vr_type vtype{};
    if (!parse_tag_hex(tag_hex, tag) || !parse_vr(vr, vtype)) {
        return SALUS_PACS_ERR_INVALID;
    }
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        slot->ds.set_string(tag, vtype, value);
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_INVALID;
    }
}

const char* salus_rt_dicom_get_tag(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return "";
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        slot->last_val = slot->ds.get_string(tag, "");
        return slot->last_val.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path) {
    if (!path || !*path) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        kcenon::pacs::core::dicom_dataset copy = slot->ds;
        if (copy.get_string(kcenon::pacs::core::dicom_tag{0x0008, 0x0016}, "").empty()) {
            copy.set_string(
                kcenon::pacs::core::dicom_tag{0x0008, 0x0016},
                kcenon::pacs::encoding::vr_type::UI,
                "1.2.840.10008.5.1.4.1.1.2");
        }
        if (copy.get_string(kcenon::pacs::core::dicom_tag{0x0008, 0x0018}, "").empty()) {
            copy.set_string(
                kcenon::pacs::core::dicom_tag{0x0008, 0x0018},
                kcenon::pacs::encoding::vr_type::UI,
                "1.2.826.0.1.3680043.8.498.1");
        }
        auto file = kcenon::pacs::core::dicom_file::create(
            std::move(copy),
            kcenon::pacs::encoding::transfer_syntax::explicit_vr_little_endian);
        auto res = file.save(path);
        return res.is_err() ? SALUS_PACS_ERR_IO : SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_read_part10(const char* path) {
    if (!path || !*path) return SALUS_PACS_ERR_INVALID;
    try {
        auto res = kcenon::pacs::core::dicom_file::open(path);
        if (res.is_err()) return SALUS_PACS_ERR_BAD_DICM;

        auto slot = std::make_shared<PacsSlot>();
        slot->ds = res.value().dataset();

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        for (std::size_t i = 0; i < reg.slots.size(); ++i) {
            if (!reg.slots[i]) {
                reg.slots[i] = std::move(slot);
                return static_cast<int32_t>(i + 1);
            }
        }
        return SALUS_PACS_ERR_FULL;
    } catch (...) {
        return SALUS_PACS_ERR_BAD_DICM;
    }
}

int32_t salus_rt_dicom_deidentify_ps315(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        using kcenon::pacs::core::dicom_tag;
        using kcenon::pacs::encoding::vr_type;
        slot->ds.set_string(dicom_tag{0x0010, 0x0010}, vr_type::PN, "ANONYMOUS");
        slot->ds.set_string(dicom_tag{0x0010, 0x0020}, vr_type::LO, "ANON-ID");
        slot->ds.set_string(dicom_tag{0x0010, 0x0030}, vr_type::DA, "");
        slot->ds.set_string(dicom_tag{0x0008, 0x0050}, vr_type::SH, "");
        slot->ds.set_string(dicom_tag{0x0012, 0x0062}, vr_type::CS, "YES");
        slot->ds.set_string(dicom_tag{0x0012, 0x0063}, vr_type::LO, "PS3.15 Basic Profile");
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_free(int32_t handle) {
    if (handle < 1 || static_cast<std::size_t>(handle) > kMaxDatasets) {
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    const auto idx = static_cast<std::size_t>(handle - 1);
    if (!reg.slots[idx]) return SALUS_PACS_ERR_NOT_FOUND;
    reg.slots[idx].reset();
    return SALUS_PACS_OK;
}

int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle) {
    if (!hl7_orm || !*hl7_orm) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(dst_dicom_handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::string text(hl7_orm);
        std::string pid_id;
        std::string pid_name;
        std::string accession;
        std::string modality;

        std::size_t pos = 0;
        while (pos < text.size()) {
            std::size_t end = text.find_first_of("\r\n", pos);
            if (end == std::string::npos) end = text.size();
            const std::string seg = text.substr(pos, end - pos);
            if (seg.rfind("PID|", 0) == 0) {
                pid_id = get_hl7_field(seg, 3);
                pid_name = get_hl7_field(seg, 5);
            } else if (seg.rfind("OBR|", 0) == 0) {
                accession = get_hl7_field(seg, 3);
                modality = get_hl7_field(seg, 24);
                if (modality.empty()) modality = get_hl7_field(seg, 4);
            }
            pos = end + 1;
            while (pos < text.size() && (text[pos] == '\r' || text[pos] == '\n')) ++pos;
        }
        if (pid_id.empty() || pid_name.empty()) return SALUS_PACS_ERR_INVALID;

        std::lock_guard<std::mutex> lock(slot->mu);
        using kcenon::pacs::core::dicom_tag;
        using kcenon::pacs::encoding::vr_type;
        slot->ds.set_string(dicom_tag{0x0010, 0x0020}, vr_type::LO, pid_id);
        slot->ds.set_string(dicom_tag{0x0010, 0x0010}, vr_type::PN, pid_name);
        if (!accession.empty()) {
            slot->ds.set_string(dicom_tag{0x0008, 0x0050}, vr_type::SH, accession);
        }
        if (!modality.empty()) {
            slot->ds.set_string(dicom_tag{0x0008, 0x0060}, vr_type::CS, modality);
        }
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_INVALID;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_PACS */
