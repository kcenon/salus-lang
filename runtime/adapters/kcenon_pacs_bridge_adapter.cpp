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
#include <kcenon/pacs/network/association.h>
#include <kcenon/pacs/network/dicom_server.h>
#include <kcenon/pacs/network/dimse/dimse_message.h>
#include <kcenon/pacs/services/verification_scp.h>
#include <pacs/bridge/mapping/hl7_dicom_mapper.h>

#include <atomic>
#include <chrono>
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
constexpr std::size_t kMaxServers = 16;

struct ServerRegistry {
    std::mutex mu;
    std::vector<std::unique_ptr<kcenon::pacs::network::dicom_server>> slots{kMaxServers};
};

ServerRegistry& server_registry() {
    static ServerRegistry reg;
    return reg;
}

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
        static thread_local std::string tls_val;
        tls_val = slot->ds.get_string(tag, "");
        return tls_val.c_str();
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
            static std::atomic<uint64_t> uid_seq{1};
            const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const uint64_t seq = uid_seq.fetch_add(1, std::memory_order_relaxed);
            const std::string generated_uid =
                "1.2.826.0.1.3680043.8.498." + std::to_string(now_ns) + "." + std::to_string(seq);
            copy.set_string(
                kcenon::pacs::core::dicom_tag{0x0008, 0x0018},
                kcenon::pacs::encoding::vr_type::UI,
                generated_uid);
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
        // Fail closed on Burned-In Annotation (0028,0301 == "YES").
        if (slot->ds.get_string(dicom_tag{0x0028, 0x0301}, "") == "YES") {
            return SALUS_PACS_ERR_INVALID;
        }
        // Build a strict allow-listed clean dataset so no unlisted PHI, private tags,
        // 50xx curves, or 60xx overlays can survive de-identification.
        kcenon::pacs::core::dicom_dataset clean;
        const auto copy_if_present = [&](uint16_t g, uint16_t e, vr_type vr) {
            const std::string v = slot->ds.get_string(dicom_tag{g, e}, "");
            if (!v.empty()) clean.set_string(dicom_tag{g, e}, vr, v);
        };
        copy_if_present(0x0008, 0x0005, vr_type::CS); // SpecificCharacterSet
        copy_if_present(0x0008, 0x0008, vr_type::CS); // ImageType
        copy_if_present(0x0008, 0x0016, vr_type::UI); // SOPClassUID
        copy_if_present(0x0008, 0x0060, vr_type::CS); // Modality
        copy_if_present(0x0008, 0x0064, vr_type::CS); // ConversionType
        copy_if_present(0x0018, 0x0015, vr_type::CS); // BodyPartExamined
        copy_if_present(0x0018, 0x0050, vr_type::DS); // SliceThickness
        copy_if_present(0x0018, 0x0060, vr_type::DS); // KVP
        copy_if_present(0x0018, 0x0088, vr_type::DS); // SpacingBetweenSlices
        copy_if_present(0x0020, 0x0011, vr_type::IS); // SeriesNumber
        copy_if_present(0x0020, 0x0013, vr_type::IS); // InstanceNumber
        copy_if_present(0x0020, 0x0032, vr_type::DS); // ImagePositionPatient
        copy_if_present(0x0020, 0x0037, vr_type::DS); // ImageOrientationPatient
        copy_if_present(0x0020, 0x1041, vr_type::DS); // SliceLocation
        copy_if_present(0x0028, 0x0002, vr_type::US); // SamplesPerPixel
        copy_if_present(0x0028, 0x0004, vr_type::CS); // PhotometricInterpretation
        copy_if_present(0x0028, 0x0010, vr_type::US); // Rows
        copy_if_present(0x0028, 0x0011, vr_type::US); // Columns
        copy_if_present(0x0028, 0x0030, vr_type::DS); // PixelSpacing
        copy_if_present(0x0028, 0x0100, vr_type::US); // BitsAllocated
        copy_if_present(0x0028, 0x0101, vr_type::US); // BitsStored
        copy_if_present(0x0028, 0x0102, vr_type::US); // HighBit
        copy_if_present(0x0028, 0x0103, vr_type::US); // PixelRepresentation
        copy_if_present(0x0028, 0x0301, vr_type::CS); // BurnedInAnnotation (checked != YES)
        copy_if_present(0x0028, 0x1050, vr_type::DS); // WindowCenter
        copy_if_present(0x0028, 0x1051, vr_type::DS); // WindowWidth
        copy_if_present(0x0028, 0x1052, vr_type::DS); // RescaleIntercept
        copy_if_present(0x0028, 0x1053, vr_type::DS); // RescaleSlope
        copy_if_present(0x0028, 0x1054, vr_type::LO); // RescaleType

        clean.set_string(dicom_tag{0x0010, 0x0010}, vr_type::PN, "ANONYMIZED");
        clean.set_string(dicom_tag{0x0010, 0x0020}, vr_type::LO, "ANON-ID");
        clean.set_string(dicom_tag{0x0012, 0x0062}, vr_type::CS, "YES");
        clean.set_string(dicom_tag{0x0012, 0x0063}, vr_type::LO, "PS3.15-Basic-Profile");
        slot->ds = std::move(clean);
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
        // Normalize LF line endings to HL7 CR (\r) for strict pacs_bridge HL7 parser
        std::string normalized;
        normalized.reserve(std::strlen(hl7_orm));
        for (const char* p = hl7_orm; *p; ++p) {
            if (*p == '\n') {
                if (normalized.empty() || normalized.back() != '\r') normalized.push_back('\r');
            } else {
                normalized.push_back(*p);
            }
        }

        auto parsed = pacs::bridge::hl7::hl7_message::parse(normalized);
        if (!parsed) return SALUS_PACS_ERR_INVALID;

        // Enforce MSH-9 (ORM/OMG), dynamic MSH-1 field separator, MSH-18 charset,
        // and reject cancelled/discontinued/held orders across all ORC segments.
        if (normalized.size() < 4 || normalized.compare(0, 3, "MSH") != 0) return SALUS_PACS_ERR_INVALID;
        const char field_sep = normalized[3];
        const auto msh9 = std::string(parsed.value().get_value("MSH.9.1"));
        if (msh9 != "ORM" && msh9 != "OMG") return SALUS_PACS_ERR_INVALID;
        const auto msh18 = std::string(parsed.value().get_value("MSH.18.1"));
        std::string dicom_charset = "ISO_IR 192";
        if (!msh18.empty()) {
            if (msh18 == "UNICODE UTF-8" || msh18 == "UTF-8" || msh18 == "ISO_IR 192" || msh18 == "ASCII") {
                dicom_charset = "ISO_IR 192";
            } else if (msh18 == "ISO 2022 IR 149" || msh18 == "EUC-KR" || msh18 == "KS X 1001") {
                dicom_charset = "ISO 2022 IR 149";
            } else if (msh18 == "8859/1" || msh18 == "ISO-8859-1") {
                dicom_charset = "ISO_IR 100";
            } else {
                return SALUS_PACS_ERR_INVALID;
            }
        }
        {
            const std::string orc_tag = std::string("ORC") + field_sep;
            std::size_t pos = 0;
            while (pos < normalized.size()) {
                std::size_t end = normalized.find('\r', pos);
                if (end == std::string::npos) end = normalized.size();
                if (end - pos >= 4 && normalized.compare(pos, 4, orc_tag) == 0) {
                    const std::string seg = normalized.substr(pos, end - pos);
                    std::size_t p1 = seg.find(field_sep, 4);
                    const std::string ctrl = seg.substr(4, (p1 == std::string::npos ? seg.size() : p1) - 4);
                    if (ctrl == "CA" || ctrl == "OC" || ctrl == "CR" || ctrl == "DC" ||
                        ctrl == "OD" || ctrl == "DR" || ctrl == "OH" || ctrl == "HD") {
                        return SALUS_PACS_ERR_INVALID;
                    }
                    if (ctrl == "SC") {
                        int field = 0;
                        std::size_t cur = 0;
                        std::string orc5;
                        while (cur < seg.size()) {
                            std::size_t nxt = seg.find(field_sep, cur);
                            if (nxt == std::string::npos) nxt = seg.size();
                            if (field == 5) {
                                orc5 = seg.substr(cur, nxt - cur);
                                break;
                            }
                            field++;
                            cur = nxt + 1;
                        }
                        if (orc5 == "CA" || orc5 == "DC" || orc5 == "HD") return SALUS_PACS_ERR_INVALID;
                    }
                }
                pos = end + 1;
            }
        }

        pacs::bridge::mapping::hl7_dicom_mapper mapper;
        auto mapped = mapper.to_mwl(parsed.value());

        std::string pid_id;
        std::string pid_name;
        std::string accession;
        std::string modality;

        if (mapped.is_ok()) {
            const auto& mwl = mapped.value();
            pid_id = mwl.patient.patient_id;
            pid_name = mwl.patient.patient_name;
            accession = mwl.imaging_service_request.accession_number;
            if (!mwl.scheduled_steps.empty()) {
                modality = mwl.scheduled_steps.front().modality;
            }
        }

        // Fall back to direct pacs_bridge parsed segments for optional fields (never fabricate modality from OBR-4).
        if (pid_id.empty()) pid_id = std::string(parsed.value().get_value("PID.3.1"));
        if (pid_name.empty()) pid_name = std::string(parsed.value().get_value("PID.5"));
        if (accession.empty()) accession = std::string(parsed.value().get_value("OBR.3.1"));
        if (modality.empty()) modality = std::string(parsed.value().get_value("OBR.24.1"));

        if (pid_id.empty() || pid_name.empty() || accession.empty()) return SALUS_PACS_ERR_INVALID;
        if (pid_id.size() > 64 || pid_name.size() > 64 || accession.size() > 16 || modality.size() > 16) {
            return SALUS_PACS_ERR_INVALID;
        }
        const auto has_bad_chars = [](const std::string& s) {
            for (unsigned char c : s) {
                if (c == '\\' || c < 0x20 || c == 0x7F) return true;
            }
            return false;
        };
        if (has_bad_chars(pid_id) || has_bad_chars(pid_name) || has_bad_chars(accession)) {
            return SALUS_PACS_ERR_INVALID;
        }
        for (unsigned char c : modality) {
            const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '_';
            if (!ok) return SALUS_PACS_ERR_INVALID;
        }

        std::lock_guard<std::mutex> lock(slot->mu);
        using kcenon::pacs::core::dicom_tag;
        using kcenon::pacs::encoding::vr_type;
        slot->ds.set_string(dicom_tag{0x0008, 0x0005}, vr_type::CS, dicom_charset);
        slot->ds.set_string(dicom_tag{0x0010, 0x0020}, vr_type::LO, pid_id);
        slot->ds.set_string(dicom_tag{0x0010, 0x0010}, vr_type::PN, pid_name);
        slot->ds.set_string(dicom_tag{0x0008, 0x0050}, vr_type::SH, accession);
        if (!modality.empty()) {
            slot->ds.set_string(dicom_tag{0x0008, 0x0060}, vr_type::CS, modality);
        }
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_INVALID;
    }
}

int32_t salus_rt_dimse_echo_scp_start(const char* ae_title, int32_t port) {
    if (!ae_title || !*ae_title || port <= 0 || port > 65535) {
        return SALUS_PACS_ERR_INVALID;
    }
    try {
        kcenon::pacs::network::server_config cfg;
        cfg.ae_title = ae_title;
        cfg.port = static_cast<uint16_t>(port);
        cfg.max_associations = 16;

        auto server = std::make_unique<kcenon::pacs::network::dicom_server>(cfg);
        server->register_service(std::make_unique<kcenon::pacs::services::verification_scp>());
        auto started = server->start();
        if (started.is_err()) return SALUS_PACS_ERR_IO;

        auto& reg = server_registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        for (std::size_t i = 0; i < reg.slots.size(); ++i) {
            if (!reg.slots[i]) {
                reg.slots[i] = std::move(server);
                return static_cast<int32_t>(i + 1);
            }
        }
        server->stop(std::chrono::seconds{2});
        return SALUS_PACS_ERR_FULL;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle) {
    if (server_handle < 1 || static_cast<std::size_t>(server_handle) > kMaxServers) {
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    try {
        std::unique_ptr<kcenon::pacs::network::dicom_server> server;
        {
            auto& reg = server_registry();
            std::lock_guard<std::mutex> lock(reg.mu);
            const auto idx = static_cast<std::size_t>(server_handle - 1);
            if (!reg.slots[idx]) return SALUS_PACS_ERR_NOT_FOUND;
            server = std::move(reg.slots[idx]);
        }
        server->stop(std::chrono::seconds{5});
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dimse_c_echo(const char* host, int32_t port,
                              const char* calling_ae, const char* called_ae,
                              int32_t timeout_ms) {
    if (!host || !*host || !calling_ae || !*calling_ae || !called_ae || !*called_ae ||
        port <= 0 || port > 65535 || timeout_ms <= 0) {
        return SALUS_PACS_ERR_INVALID;
    }
    try {
        using namespace kcenon::pacs::network;
        const auto timeout = std::chrono::milliseconds{timeout_ms};

        association_config cfg;
        cfg.calling_ae_title = calling_ae;
        cfg.called_ae_title = called_ae;
        cfg.proposed_contexts.emplace_back(
            uint8_t{1},
            std::string{kcenon::pacs::services::verification_sop_class_uid},
            std::vector<std::string>{"1.2.840.10008.1.2.1", "1.2.840.10008.1.2"});

        auto conn = association::connect(host, static_cast<uint16_t>(port), cfg, timeout);
        if (conn.is_err()) return SALUS_PACS_ERR_IO;

        auto& assoc = conn.value();
        auto rq = dimse::make_c_echo_rq(1, kcenon::pacs::services::verification_sop_class_uid);
        auto sent = assoc.send_dimse(1, rq);
        if (sent.is_err()) {
            (void)assoc.release(timeout);
            return SALUS_PACS_ERR_IO;
        }

        auto rsp = assoc.receive_dimse(timeout);
        (void)assoc.release(timeout);
        if (rsp.is_err()) return SALUS_PACS_ERR_IO;

        const auto& msg = rsp.value().second;
        if (msg.command() != dimse::command_field::c_echo_rsp ||
            msg.status() != dimse::status_success) {
            return SALUS_PACS_ERR_IO;
        }
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_PACS */
