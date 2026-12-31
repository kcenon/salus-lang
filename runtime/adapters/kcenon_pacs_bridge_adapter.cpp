/* Opt-in kcenon::pacs (pacs_system) + pacs_bridge backend for runtime/abi/salus_rt_pacs.h.
 *
 * Tracks kcenon/pacs_system and kcenon/pacs_bridge via runtime/adapters/kcenon_ecosystem.json
 * or SALUS_KCENON_REF.
 *
 * Implements DICOM Part 10 (Explicit & Implicit VR Little Endian, nested SQ), strict
 * KS X 1001 / ISO 2022 IR 149 / Latin-1 / UTF-8 charset decoding, CL-56 tag state,
 * binary/numeric VRs, allow-list recursive-SQ PS3.15 de-identification, HL7 ORM->MWL
 * transcoding, and real TCP + TLS 1.3 / mTLS DIMSE C-ECHO & C-STORE SCP/SCU over
 * kcenon::pacs with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_pacs.h"
#include "../abi/salus_rt_sha256.h"
#include "../abi/salus_rt_ksx1001.h"
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_PACS) && SALUS_USE_KCENON_PACS

#include <kcenon/pacs/core/dicom_dataset.h>
#include <kcenon/pacs/core/dicom_dictionary.h>
#include <kcenon/pacs/core/dicom_element.h>
#include <kcenon/pacs/core/dicom_file.h>
#include <kcenon/pacs/core/dicom_tag.h>
#include <kcenon/pacs/encoding/explicit_vr_codec.h>
#include <kcenon/pacs/encoding/implicit_vr_codec.h>
#include <kcenon/pacs/encoding/transfer_syntax.h>
#include <kcenon/pacs/encoding/vr_type.h>
#include <kcenon/pacs/network/association.h>
#include <kcenon/pacs/network/detail/dimse_framing.h>
#include <kcenon/pacs/network/dimse/dimse_message.h>
#include <kcenon/pacs/network/dimse/status_codes.h>
#include <kcenon/pacs/network/pdu_decoder.h>
#include <kcenon/pacs/network/pdu_encoder.h>
#include <kcenon/pacs/network/pdu_types.h>
#include <kcenon/pacs/network/tls_config.h>
#include <pacs/bridge/mapping/hl7_dicom_mapper.h>

#ifdef PACS_WITH_TLS
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

#include <arpa/inet.h>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <optional>
#include <poll.h>
#include <span>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

constexpr std::size_t kMaxDatasets = SALUS_PACS_MAX_DATASETS;
constexpr std::size_t kMaxServers = 16;
constexpr std::size_t kMaxTagsPerDs = 4096;
constexpr std::size_t kMaxTagValBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxPixelValBytes = 64u * 1024u * 1024u;
constexpr uint32_t kMaxDimseBytes = 64u * 1024u * 1024u;
constexpr int kMaxSqDepth = 16;
constexpr std::size_t kMaxSqItems = 256;
constexpr uint32_t kDefaultMaxPduSize = 16384u;

constexpr std::string_view kDicomAppContextUid = "1.2.840.10008.3.1.1.1";
constexpr std::string_view kDicomTsImplicitLe = "1.2.840.10008.1.2";
constexpr std::string_view kDicomTsExplicitLe = "1.2.840.10008.1.2.1";
constexpr std::string_view kDicomVerificationSop = "1.2.840.10008.1.1";
constexpr std::string_view kDicomCtStorageSop = "1.2.840.10008.5.1.4.1.1.2";
constexpr std::string_view kSalusImplUid = "2.25.3141592653589793238462643383279";
constexpr std::string_view kSalusImplVer = "SALUS_PACS_01";

bool get_uid_hmac_key(std::array<uint8_t, 32>& out_key) {
    if (const char* env_key = std::getenv("SALUS_DEID_HMAC_KEY"); env_key && env_key[0] != '\0') {
        salus_sha256_ctx st;
        salus_sha256_init(&st);
        constexpr char dom[] = "salus-deid-key-v1";
        salus_sha256_update(&st, reinterpret_cast<const uint8_t*>(dom), sizeof(dom) - 1u);
        salus_sha256_update(&st, reinterpret_cast<const uint8_t*>(env_key), std::strlen(env_key));
        salus_sha256_final(&st, out_key.data());
        return true;
    }
    static std::mutex mu;
    static bool ready = false;
    static std::array<uint8_t, 32> key{};
    std::lock_guard<std::mutex> lock(mu);
    if (!ready) {
        const int fd = ::open("/dev/urandom", O_RDONLY);
        if (fd < 0) return false;
        std::size_t got = 0;
        while (got < key.size()) {
            const ssize_t n = ::read(fd, key.data() + got, key.size() - got);
            if (n <= 0) {
                ::close(fd);
                return false;
            }
            got += static_cast<std::size_t>(n);
        }
        ::close(fd);
        ready = true;
    }
    out_key = key;
    return true;
}

std::string hmac_remap_patient_id(const std::array<uint8_t, 32>& key, std::string_view input) {
    uint8_t mac[32];
    constexpr std::string_view dom = "salus-patient-id";
    salus_hmac_sha256_domain(key.data(), key.size(),
                             reinterpret_cast<const uint8_t*>(dom.data()), dom.size(),
                             reinterpret_cast<const uint8_t*>(input.data()), input.size(), mac);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "PAT-%02x%02x%02x%02x%02x%02x%02x%02x",
                  static_cast<unsigned>(mac[0]), static_cast<unsigned>(mac[1]),
                  static_cast<unsigned>(mac[2]), static_cast<unsigned>(mac[3]),
                  static_cast<unsigned>(mac[4]), static_cast<unsigned>(mac[5]),
                  static_cast<unsigned>(mac[6]), static_cast<unsigned>(mac[7]));
    salus_sha256_wipe(mac, sizeof(mac));
    return std::string(buf);
}

std::string hmac_remap_uid(const std::array<uint8_t, 32>& key, std::string_view domain, std::string_view input) {
    uint8_t mac[32];
    salus_hmac_sha256_domain(key.data(), key.size(),
                             reinterpret_cast<const uint8_t*>(domain.data()), domain.size(),
                             reinterpret_cast<const uint8_t*>(input.data()), input.size(), mac);
    uint64_t hi = 0;
    uint64_t lo = 0;
    for (int i = 0; i < 8; ++i) {
        hi = (hi << 8) | static_cast<uint64_t>(mac[i]);
        lo = (lo << 8) | static_cast<uint64_t>(mac[8 + i]);
    }
    salus_sha256_wipe(mac, sizeof(mac));
    char buf[64];
    std::snprintf(buf, sizeof(buf), "2.25.%llu%010llu",
                  static_cast<unsigned long long>(hi % 1000000000000000ULL),
                  static_cast<unsigned long long>(lo % 10000000000ULL));
    return std::string(buf);
}

uint16_t read_u16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_u64_le(const uint8_t* p) noexcept {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= (static_cast<uint64_t>(p[i]) << (i * 8));
    }
    return v;
}

void write_u16_le(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void write_u32_le(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void write_u64_le(uint8_t* p, uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

int hex_val(unsigned char c) noexcept {
    if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
    return -1;
}

std::string trim_ascii(std::string_view s) {
    std::size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    std::size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

std::string first_component(std::string_view s, char comp_sep, char rep_sep = '~') {
    std::size_t pos = s.size();
    const std::size_t cpos = s.find(comp_sep);
    if (cpos != std::string_view::npos && cpos < pos) pos = cpos;
    const std::size_t rpos = s.find(rep_sep);
    if (rpos != std::string_view::npos && rpos < pos) pos = rpos;
    return std::string(s.substr(0, pos));
}

bool is_strict_no_cs(std::string_view raw) {
    const std::string t = trim_ascii(raw);
    return t.size() == 2 &&
           (t[0] == 'N' || t[0] == 'n') &&
           (t[1] == 'O' || t[1] == 'o');
}

bool is_msh2_sep_char(unsigned char c, unsigned char fsep) noexcept {
    if (c < 33u || c > 126u || c == fsep) return false;
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return false;
    return true;
}

bool is_active_orc1(std::string_view ctrl) noexcept {
    return ctrl == "NW" || ctrl == "XO" || ctrl == "SC" || ctrl == "RE" ||
           ctrl == "RO" || ctrl == "RL" || ctrl == "RU" || ctrl == "PA" || ctrl == "CH";
}

bool is_active_orc5(std::string_view st) noexcept {
    return st.empty() || st == "IP" || st == "SC" || st == "CM" || st == "A";
}

struct PacsSlot {
    std::mutex mu;
    kcenon::pacs::core::dicom_dataset ds;
    uint64_t uid_gen = 0;
};

std::atomic<uint64_t> g_next_pacs_uid_gen{1};

struct PacsRegistry {
    struct Inner {
        std::mutex mu;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<PacsSlot>, kMaxDatasets> table;

        ~Inner() {
            std::array<std::shared_ptr<PacsSlot>, kMaxDatasets> remaining{};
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
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<PacsSlot>, kMaxDatasets>& table =
        storage.inner.table;

    ~PacsRegistry();
};

std::atomic<bool> g_pacs_registry_destroyed{false};

PacsRegistry::~PacsRegistry() {
    const bool quiesced = salus::rt::exit_quiesce_registry().quiesce_all_pools();
    if (g_pacs_registry_destroyed.exchange(true, std::memory_order_acq_rel)) return;
    if (!quiesced) return;
    storage.inner.~Inner();
}

PacsRegistry& registry() noexcept {
    static PacsRegistry state;
    return state;
}

int32_t alloc_pacs_slot_locked(PacsRegistry& reg, std::shared_ptr<PacsSlot> slot) noexcept {
    return reg.table.alloc_locked(std::move(slot), SALUS_PACS_ERR_FULL);
}

std::shared_ptr<PacsSlot> lookup_slot(int32_t handle) noexcept {
    if (g_pacs_registry_destroyed.load(std::memory_order_acquire)) return {};
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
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

bool salus_is_string_vr(kcenon::pacs::encoding::vr_type vr) noexcept {
    using kcenon::pacs::encoding::vr_type;
    switch (vr) {
        case vr_type::AE: case vr_type::AS: case vr_type::CS: case vr_type::DA:
        case vr_type::DS: case vr_type::DT: case vr_type::IS: case vr_type::LO:
        case vr_type::LT: case vr_type::PN: case vr_type::SH: case vr_type::ST:
        case vr_type::TM: case vr_type::UC: case vr_type::UI: case vr_type::UR:
        case vr_type::UT:
            return true;
        default:
            return false;
    }
}

bool salus_is_binary_vr(kcenon::pacs::encoding::vr_type vr) noexcept {
    using kcenon::pacs::encoding::vr_type;
    switch (vr) {
        case vr_type::US: case vr_type::UL: case vr_type::SS: case vr_type::SL:
        case vr_type::FL: case vr_type::FD: case vr_type::OB: case vr_type::OW:
        case vr_type::OD: case vr_type::OF: case vr_type::OL: case vr_type::OV:
        case vr_type::AT: case vr_type::UN: case vr_type::SV: case vr_type::UV:
            return true;
        default:
            return false;
    }
}

bool salus_is_long_vr(kcenon::pacs::encoding::vr_type vr) noexcept {
    using kcenon::pacs::encoding::vr_type;
    switch (vr) {
        case vr_type::OB: case vr_type::OD: case vr_type::OF: case vr_type::OL:
        case vr_type::OV: case vr_type::OW: case vr_type::SQ: case vr_type::SV:
        case vr_type::UC: case vr_type::UN: case vr_type::UR: case vr_type::UT:
        case vr_type::UV:
            return true;
        default:
            return false;
    }
}

std::size_t max_bytes_for_tag(kcenon::pacs::core::dicom_tag tag) noexcept {
    if (tag.group() == 0x7FE0u && tag.element() == 0x0010u) return kMaxPixelValBytes;
    return kMaxTagValBytes;
}

bool valid_binary_len_for_vr(kcenon::pacs::encoding::vr_type vr, std::size_t nbytes) noexcept {
    using kcenon::pacs::encoding::vr_type;
    switch (vr) {
        case vr_type::US: case vr_type::SS: case vr_type::OW:
            return (nbytes % 2u) == 0u;
        case vr_type::UL: case vr_type::SL: case vr_type::FL:
        case vr_type::OF: case vr_type::OL: case vr_type::AT:
            return (nbytes % 4u) == 0u;
        case vr_type::FD: case vr_type::OD: case vr_type::OV:
        case vr_type::SV: case vr_type::UV:
            return (nbytes % 8u) == 0u;
        default:
            return salus_is_binary_vr(vr);
    }
}

bool parse_string_vr(const char* vr, kcenon::pacs::encoding::vr_type& out_vr) noexcept {
    if (!vr || std::strlen(vr) != 2) return false;
    const auto parsed = kcenon::pacs::encoding::from_string(std::string_view(vr, 2));
    if (!parsed || !salus_is_string_vr(*parsed)) return false;
    out_vr = *parsed;
    return true;
}

bool parse_binary_vr(const char* vr, kcenon::pacs::encoding::vr_type& out_vr) noexcept {
    if (!vr || std::strlen(vr) != 2) return false;
    const auto parsed = kcenon::pacs::encoding::from_string(std::string_view(vr, 2));
    if (!parsed || !salus_is_binary_vr(*parsed)) return false;
    out_vr = *parsed;
    return true;
}

bool is_valid_utf8_no_nul(const unsigned char* s, std::size_t len) noexcept {
    return salus_ksx_valid_utf8_no_nul(s, len) != 0;
}

bool has_non_ascii_bytes(const std::string& s) noexcept {
    for (unsigned char c : s) {
        if (c >= 0x80u) return true;
    }
    return false;
}

std::span<const uint8_t> trimmed_raw_span(const kcenon::pacs::core::dicom_element& elem) noexcept {
    const auto s = elem.raw_data();
    if (!salus_is_string_vr(elem.vr())) return s;
    std::size_t n = s.size();
    while (n > 0u && (s[n - 1u] == static_cast<uint8_t>(' ') || s[n - 1u] == 0u)) {
        --n;
    }
    return s.subspan(0u, n);
}

std::string trim_uid_str(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.remove_suffix(1u);
    return std::string(s);
}

std::string raw_string_trimmed(const kcenon::pacs::core::dicom_dataset& ds,
                               kcenon::pacs::core::dicom_tag tag) {
    const auto* elem = ds.get(tag);
    if (!elem || !salus_is_string_vr(elem->vr())) return {};
    const auto sp = trimmed_raw_span(*elem);
    return std::string(reinterpret_cast<const char*>(sp.data()), sp.size());
}

enum class UidElemState { Missing, EmptyUi, ValidUi, Malformed };

UidElemState inspect_uid_element(const kcenon::pacs::core::dicom_dataset& ds,
                                 kcenon::pacs::core::dicom_tag tag,
                                 std::string& out_uid) {
    out_uid.clear();
    const auto* elem = ds.get(tag);
    if (!elem) return UidElemState::Missing;
    if (elem->vr() != kcenon::pacs::encoding::vr_type::UI) return UidElemState::Malformed;
    const auto sp = trimmed_raw_span(*elem);
    if (sp.empty()) return UidElemState::EmptyUi;
    for (uint8_t b : sp) {
        if (b == 0u) return UidElemState::Malformed;
    }
    out_uid.assign(reinterpret_cast<const char*>(sp.data()), sp.size());
    return UidElemState::ValidUi;
}

enum class RawDimseCheck { Ok, Malformed, DupUid, DupTag, Full, Abort };

RawDimseCheck validate_raw_top_level_dataset(std::span<const uint8_t> data, bool explicit_vr);

RawDimseCheck validate_raw_top_level_dimse_bytes(std::span<const uint8_t> data, bool explicit_vr, bool is_cmd) {
    if (!is_cmd) {
        return validate_raw_top_level_dataset(data, explicit_vr);
    }
    std::unordered_set<uint32_t> seen_cmd_tags;
    std::span<const uint8_t> cur = data;
    std::size_t elem_idx = 0u;
    RawDimseCheck worst = RawDimseCheck::Ok;
    while (!cur.empty()) {
        if (cur.size() < 4u) return RawDimseCheck::Abort;
        const uint16_t g = static_cast<uint16_t>(cur[0]) | (static_cast<uint16_t>(cur[1]) << 8);
        if (g == 0xFFFEu) {
            if (elem_idx == 0u || cur.size() < 8u) return RawDimseCheck::Abort;
            const uint32_t dlen =
                static_cast<uint32_t>(cur[4]) |
                (static_cast<uint32_t>(cur[5]) << 8) |
                (static_cast<uint32_t>(cur[6]) << 16) |
                (static_cast<uint32_t>(cur[7]) << 24);
            if (dlen != 0u) return RawDimseCheck::Abort;
            cur = cur.subspan(8u);
            worst = RawDimseCheck::Malformed;
            ++elem_idx;
            continue;
        }
        const std::size_t before = cur.size();
        auto elem_res = explicit_vr
            ? kcenon::pacs::encoding::explicit_vr_codec::decode_element(cur)
            : kcenon::pacs::encoding::implicit_vr_codec::decode_element(cur);
        if (!elem_res.is_ok() || cur.size() >= before) return RawDimseCheck::Abort;
        const auto tag = elem_res.value().tag();
        const uint16_t el = tag.element();
        const auto raw_bytes = elem_res.value().raw_data();
        const std::size_t vlen = raw_bytes.size();
        if (tag.group() == 0x0000u && elem_res.value().is_sequence()) {
            return RawDimseCheck::Abort;
        }
        if (!elem_res.value().is_sequence() && vlen > max_bytes_for_tag(tag)) {
            return RawDimseCheck::Abort;
        }
        if (elem_idx == 0u) {
            if (tag.group() != 0x0000u || el != 0x0000u || vlen != 4u) {
                return RawDimseCheck::Abort;
            }
            const uint32_t declared =
                static_cast<uint32_t>(raw_bytes[0]) |
                (static_cast<uint32_t>(raw_bytes[1]) << 8) |
                (static_cast<uint32_t>(raw_bytes[2]) << 16) |
                (static_cast<uint32_t>(raw_bytes[3]) << 24);
            if (declared != static_cast<uint32_t>(cur.size())) {
                return RawDimseCheck::Abort;
            }
        }
        if (tag.group() != 0x0000u) {
            worst = RawDimseCheck::Malformed;
            ++elem_idx;
            continue;
        }
        if ((el == 0x0100u || el == 0x0110u || el == 0x0800u) && vlen != 2u) {
            return RawDimseCheck::Abort;
        }
        if ((el == 0x0000u && vlen != 4u) ||
            ((el == 0x0120u || el == 0x0700u || el == 0x0900u) && vlen != 2u)) {
            worst = RawDimseCheck::Malformed;
        }
        const uint32_t key = (static_cast<uint32_t>(tag.group()) << 16) | tag.element();
        if (!seen_cmd_tags.insert(key).second) {
            worst = RawDimseCheck::Malformed;
        }
        ++elem_idx;
    }
    return elem_idx > 0u ? worst : RawDimseCheck::Abort;
}

std::string resolve_charset(const kcenon::pacs::core::dicom_dataset& root_ds,
                            const kcenon::pacs::core::dicom_dataset* item_ds) {
    constexpr kcenon::pacs::core::dicom_tag kCsTag{0x0008, 0x0005};
    if (item_ds) {
        std::string item_cs = raw_string_trimmed(*item_ds, kCsTag);
        if (!item_cs.empty()) return item_cs;
    }
    return raw_string_trimmed(root_ds, kCsTag);
}

int32_t decode_element_utf8(const kcenon::pacs::core::dicom_dataset& root_ds,
                            const kcenon::pacs::core::dicom_dataset* item_ds,
                            const kcenon::pacs::core::dicom_element& elem,
                            std::string& out_utf8) {
    const std::string cs = resolve_charset(root_ds, item_ds);
    const auto raw = trimmed_raw_span(elem);
    char* utf8 = nullptr;
    std::size_t ulen = 0;
    const int is_pn = (elem.vr() == kcenon::pacs::encoding::vr_type::PN) ? 1 : 0;
    const int32_t rc = salus_dicom_decode_to_utf8(cs.c_str(), raw.data(), raw.size(), is_pn, &utf8, &ulen);
    if (rc == SALUS_PACS_OK && utf8) {
        out_utf8.assign(utf8, ulen);
    } else {
        out_utf8.clear();
    }
    std::free(utf8);
    return rc;
}

int32_t insert_binary_element_locked(kcenon::pacs::core::dicom_dataset& ds,
                                     kcenon::pacs::core::dicom_tag tag,
                                     kcenon::pacs::encoding::vr_type vr,
                                     std::span<const uint8_t> data) noexcept {
    if (data.size() > max_bytes_for_tag(tag)) return SALUS_PACS_ERR_INVALID;
    if (!salus_is_long_vr(vr) && data.size() > 65534u) return SALUS_PACS_ERR_INVALID;
    if (!ds.contains(tag) && ds.size() >= kMaxTagsPerDs) return SALUS_PACS_ERR_FULL;
    try {
        ds.insert(kcenon::pacs::core::dicom_element{tag, vr, data});
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

bool fsync_parent_dir(const std::string& dst) noexcept {
    try {
        const std::size_t slash = dst.rfind('/');
        char stack_dir[1024];
        std::string heap_dir;
        const char* parent_cstr = ".";
        if (slash != std::string::npos) {
            const std::size_t dlen = (slash == 0) ? 1u : slash;
            if (dlen < sizeof(stack_dir)) {
                std::memcpy(stack_dir, dst.data(), dlen);
                stack_dir[dlen] = '\0';
                parent_cstr = stack_dir;
            } else {
                heap_dir = dst.substr(0, dlen);
                parent_cstr = heap_dir.c_str();
            }
        }
        const int dir_fd = ::open(parent_cstr, O_RDONLY | O_DIRECTORY);
        if (dir_fd < 0) return false;
        int rc = -1;
        do {
            rc = ::fsync(dir_fd);
        } while (rc != 0 && errno == EINTR);
        const int saved = errno;
        ::close(dir_fd);
        errno = saved;
        return rc == 0;
    } catch (...) {
        return false;
    }
}

bool sha256_file_bytes(const std::string& path, std::array<uint8_t, 32>& out_hash) noexcept {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return false;
    }
    salus_sha256_ctx ctx{};
    salus_sha256_init(&ctx);
    uint8_t buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            salus_sha256_update(&ctx, buf, static_cast<std::size_t>(n));
        } else if (n == 0) {
            break;
        } else {
            if (errno == EINTR) continue;
            ::close(fd);
            salus_sha256_wipe(&ctx, sizeof(ctx));
            return false;
        }
    }
    ::close(fd);
    salus_sha256_final(&ctx, out_hash.data());
    salus_sha256_wipe(&ctx, sizeof(ctx));
    return true;
}

int32_t atomic_write_file_0600(const std::string& dst, std::span<const uint8_t> bytes,
                               bool overwrite = true, bool* out_conflict = nullptr) {
    if (out_conflict) *out_conflict = false;
    if (dst.empty() || bytes.empty()) return SALUS_PACS_ERR_IO;
    const std::size_t slash = dst.rfind('/');
    std::string tmp_path = (slash == std::string::npos)
                               ? std::string(".salus-kdcm-XXXXXX")
                               : (dst.substr(0, slash + 1) + ".salus-kdcm-XXXXXX");
    const int tmp_fd = ::mkstemp(tmp_path.data());
    if (tmp_fd < 0) return SALUS_PACS_ERR_IO;
    struct TmpCleanup {
        std::string p;
        int fd = -1;
        bool armed = true;
        ~TmpCleanup() {
            if (fd >= 0) ::close(fd);
            if (armed && !p.empty()) ::unlink(p.c_str());
        }
    } cleanup{tmp_path, tmp_fd, true};

    if (::fchmod(tmp_fd, 0600) != 0) return SALUS_PACS_ERR_IO;
    std::size_t written = 0;
    while (written < bytes.size()) {
        const ssize_t n = ::write(tmp_fd, bytes.data() + written, bytes.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            return SALUS_PACS_ERR_IO;
        }
        if (n == 0) return SALUS_PACS_ERR_IO;
        written += static_cast<std::size_t>(n);
    }
    if (::fsync(tmp_fd) != 0) return SALUS_PACS_ERR_IO;
    const int close_rc = ::close(tmp_fd);
    cleanup.fd = -1;
    if (close_rc != 0) return SALUS_PACS_ERR_IO;
    if (overwrite) {
        if (::rename(tmp_path.c_str(), dst.c_str()) != 0) return SALUS_PACS_ERR_IO;
        cleanup.armed = false;
        return fsync_parent_dir(dst) ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
    }
    if (::link(tmp_path.c_str(), dst.c_str()) == 0) {
        if (::unlink(tmp_path.c_str()) != 0 && errno != ENOENT) return SALUS_PACS_ERR_IO;
        cleanup.armed = false;
        return fsync_parent_dir(dst) ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
    }
    if (errno == EEXIST) {
        if (::unlink(tmp_path.c_str()) != 0 && errno != ENOENT) return SALUS_PACS_ERR_IO;
        cleanup.armed = false;
        std::array<uint8_t, 32> new_hash{};
        std::array<uint8_t, 32> cur_hash{};
        salus_sha256_ctx ctx{};
        salus_sha256_init(&ctx);
        salus_sha256_update(&ctx, bytes.data(), bytes.size());
        salus_sha256_final(&ctx, new_hash.data());
        salus_sha256_wipe(&ctx, sizeof(ctx));
        const bool existing_ok = sha256_file_bytes(dst, cur_hash);
        if (existing_ok && new_hash == cur_hash) {
            return fsync_parent_dir(dst) ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
        }
        if (out_conflict) *out_conflict = existing_ok;
        return SALUS_PACS_ERR_IO;
    }
    return SALUS_PACS_ERR_IO;
}

int32_t write_dataset_part10_to_path(const kcenon::pacs::core::dicom_dataset& src_ds,
                                     const std::string& dst_path,
                                     std::string_view ts_uid,
                                     bool overwrite = true,
                                     bool* out_conflict = nullptr) {
    if (out_conflict) *out_conflict = false;
    using kcenon::pacs::core::dicom_tag;
    using kcenon::pacs::encoding::transfer_syntax;
    using kcenon::pacs::encoding::vr_type;
    if (dst_path.empty()) return SALUS_PACS_ERR_INVALID;
    const transfer_syntax* ts_ptr = nullptr;
    if (ts_uid == kDicomTsExplicitLe) ts_ptr = &transfer_syntax::explicit_vr_little_endian;
    else if (ts_uid == kDicomTsImplicitLe) ts_ptr = &transfer_syntax::implicit_vr_little_endian;
    else return SALUS_PACS_ERR_INVALID;

    kcenon::pacs::core::dicom_dataset copy;
    for (const auto& [t, el] : src_ds) {
        if (t.group() == 0x0002u) continue;
        copy.insert(el);
    }
    if (raw_string_trimmed(copy, dicom_tag{0x0008, 0x0016}).empty()) {
        copy.set_string(dicom_tag{0x0008, 0x0016}, vr_type::UI, kDicomCtStorageSop);
    }
    if (raw_string_trimmed(copy, dicom_tag{0x0008, 0x0018}).empty()) {
        std::array<uint8_t, 32> uid_key{};
        if (!get_uid_hmac_key(uid_key)) return SALUS_PACS_ERR_IO;
        char seed_buf[64];
        std::snprintf(seed_buf, sizeof(seed_buf), "%p:%zu", static_cast<const void*>(&src_ds), copy.size());
        const std::string gen_uid = hmac_remap_uid(uid_key, "sop-default", seed_buf);
        salus_sha256_wipe(uid_key.data(), uid_key.size());
        copy.set_string(dicom_tag{0x0008, 0x0018}, vr_type::UI, gen_uid);
    }
    auto file = kcenon::pacs::core::dicom_file::create(std::move(copy), *ts_ptr);
    const auto bytes = file.to_bytes();
    if (bytes.empty()) return SALUS_PACS_ERR_IO;
    return atomic_write_file_0600(dst_path, bytes, overwrite, out_conflict);
}

// ---------------- Strict Part 10 Wire Validation (Ascending Unique Tags + Bounds) ----------------

struct StrictReader {
    const uint8_t* p;
    std::size_t len;
    std::size_t pos;
};

bool strict_read_u16(StrictReader& r, uint16_t& out) noexcept {
    if (r.len - r.pos < 2u) return false;
    out = read_u16_le(r.p + r.pos);
    r.pos += 2u;
    return true;
}

bool strict_read_u32(StrictReader& r, uint32_t& out) noexcept {
    if (r.len - r.pos < 4u) return false;
    out = read_u32_le(r.p + r.pos);
    r.pos += 4u;
    return true;
}

int32_t strict_validate_dataset(StrictReader& r, bool explicit_vr, int depth, bool stop_at_item_delim);

int32_t strict_validate_sq(StrictReader& r, uint32_t sq_len, bool explicit_vr, int depth) {
    if (depth >= kMaxSqDepth) return SALUS_PACS_ERR_BAD_DICM;
    const bool defined_len = (sq_len != 0xFFFFFFFFu);
    if (defined_len && sq_len > r.len - r.pos) return SALUS_PACS_ERR_BAD_DICM;
    StrictReader sq_sub{
        r.p + r.pos,
        defined_len ? static_cast<std::size_t>(sq_len) : (r.len - r.pos),
        0u,
    };
    StrictReader* cur = defined_len ? &sq_sub : &r;
    if (defined_len) r.pos += static_cast<std::size_t>(sq_len);
    std::size_t item_count = 0;

    while (cur->pos < cur->len) {
        uint16_t ig = 0, ie = 0;
        uint32_t ilen = 0;
        if (!strict_read_u16(*cur, ig) || !strict_read_u16(*cur, ie) || !strict_read_u32(*cur, ilen)) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (ig == 0xFFFEu && ie == 0xE0DDu) {
            if (ilen != 0u) return SALUS_PACS_ERR_BAD_DICM;
            return defined_len ? SALUS_PACS_ERR_BAD_DICM : SALUS_PACS_OK;
        }
        if (ig != 0xFFFEu || ie != 0xE000u) return SALUS_PACS_ERR_BAD_DICM;
        if (item_count >= kMaxSqItems) return SALUS_PACS_ERR_FULL;
        ++item_count;

        if (ilen == 0xFFFFFFFFu) {
            const int32_t rc = strict_validate_dataset(*cur, explicit_vr, depth + 1, true);
            if (rc != SALUS_PACS_OK) return rc;
        } else {
            if (ilen > cur->len - cur->pos) return SALUS_PACS_ERR_BAD_DICM;
            StrictReader sub{cur->p + cur->pos, static_cast<std::size_t>(ilen), 0u};
            cur->pos += static_cast<std::size_t>(ilen);
            const int32_t rc = strict_validate_dataset(sub, explicit_vr, depth + 1, false);
            if (rc != SALUS_PACS_OK || sub.pos != sub.len) {
                return (rc != SALUS_PACS_OK) ? rc : SALUS_PACS_ERR_BAD_DICM;
            }
        }
    }
    if (!defined_len) return SALUS_PACS_ERR_BAD_DICM;
    return (cur->pos == cur->len) ? SALUS_PACS_OK : SALUS_PACS_ERR_BAD_DICM;
}

int32_t strict_validate_dataset(StrictReader& r, bool explicit_vr, int depth, bool stop_at_item_delim) {
    if (depth > kMaxSqDepth) return SALUS_PACS_ERR_BAD_DICM;
    bool have_prev = false;
    uint16_t prev_g = 0;
    uint16_t prev_e = 0;
    std::size_t tag_count = 0;

    while (r.pos < r.len) {
        uint16_t g = 0, e = 0;
        if (!strict_read_u16(r, g) || !strict_read_u16(r, e)) return SALUS_PACS_ERR_BAD_DICM;
        if (stop_at_item_delim && g == 0xFFFEu && e == 0xE00Du) {
            uint32_t dlen = 0;
            if (!strict_read_u32(r, dlen) || dlen != 0u) return SALUS_PACS_ERR_BAD_DICM;
            return SALUS_PACS_OK;
        }
        if (g == 0xFFFEu) return SALUS_PACS_ERR_BAD_DICM;
        if (have_prev && (g < prev_g || (g == prev_g && e <= prev_e))) return SALUS_PACS_ERR_BAD_DICM;
        have_prev = true;
        prev_g = g;
        prev_e = e;
        if (tag_count >= kMaxTagsPerDs) return SALUS_PACS_ERR_FULL;
        ++tag_count;

        kcenon::pacs::encoding::vr_type vr = kcenon::pacs::encoding::vr_type::UN;
        uint32_t vlen = 0;
        if (explicit_vr) {
            if (r.len - r.pos < 2u) return SALUS_PACS_ERR_BAD_DICM;
            const std::string_view vr_sv(reinterpret_cast<const char*>(r.p + r.pos), 2u);
            r.pos += 2u;
            const auto parsed_vr = kcenon::pacs::encoding::from_string(vr_sv);
            if (!parsed_vr) return SALUS_PACS_ERR_BAD_DICM;
            vr = *parsed_vr;
            if (salus_is_long_vr(vr)) {
                uint16_t reserved = 0;
                if (!strict_read_u16(r, reserved) || !strict_read_u32(r, vlen)) return SALUS_PACS_ERR_BAD_DICM;
            } else {
                uint16_t vlen16 = 0;
                if (!strict_read_u16(r, vlen16)) return SALUS_PACS_ERR_BAD_DICM;
                vlen = vlen16;
            }
        } else {
            if (!strict_read_u32(r, vlen)) return SALUS_PACS_ERR_BAD_DICM;
            if (e == 0x0000u) {
                vr = kcenon::pacs::encoding::vr_type::UL;
            } else if (vlen == 0xFFFFFFFFu) {
                vr = kcenon::pacs::encoding::vr_type::SQ;
            } else if (const auto ti = kcenon::pacs::core::dicom_dictionary::instance().find(
                           kcenon::pacs::core::dicom_tag{g, e})) {
                vr = static_cast<kcenon::pacs::encoding::vr_type>(ti->vr);
            }
        }

        if (vr == kcenon::pacs::encoding::vr_type::SQ) {
            const int32_t sq_rc = strict_validate_sq(r, vlen, explicit_vr, depth);
            if (sq_rc != SALUS_PACS_OK) return sq_rc;
            continue;
        }
        const std::size_t max_b = max_bytes_for_tag(kcenon::pacs::core::dicom_tag{g, e});
        if (vlen == 0xFFFFFFFFu || vlen > max_b || vlen > r.len - r.pos) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        r.pos += static_cast<std::size_t>(vlen);
    }
    return stop_at_item_delim ? SALUS_PACS_ERR_BAD_DICM : SALUS_PACS_OK;
}

RawDimseCheck validate_raw_dataset_span(StrictReader& r, bool explicit_vr, int depth, bool stop_at_item_delim);

RawDimseCheck validate_raw_sq_span(StrictReader& r, uint32_t sq_len, bool explicit_vr, int depth) {
    if (depth >= kMaxSqDepth) return RawDimseCheck::Abort;
    const bool defined_len = (sq_len != 0xFFFFFFFFu);
    if (defined_len && sq_len > r.len - r.pos) return RawDimseCheck::Abort;
    StrictReader sq_sub{
        r.p + r.pos,
        defined_len ? static_cast<std::size_t>(sq_len) : (r.len - r.pos),
        0u,
    };
    StrictReader* cur = defined_len ? &sq_sub : &r;
    if (defined_len) r.pos += static_cast<std::size_t>(sq_len);
    std::size_t item_count = 0;

    while (cur->pos < cur->len) {
        uint16_t ig = 0, ie = 0;
        uint32_t ilen = 0;
        if (!strict_read_u16(*cur, ig) || !strict_read_u16(*cur, ie) || !strict_read_u32(*cur, ilen)) {
            return RawDimseCheck::Abort;
        }
        if (ig == 0xFFFEu && ie == 0xE0DDu) {
            if (ilen != 0u) return RawDimseCheck::Abort;
            return defined_len ? RawDimseCheck::Abort : RawDimseCheck::Ok;
        }
        if (ig != 0xFFFEu || ie != 0xE000u) return RawDimseCheck::Abort;
        if (item_count >= kMaxSqItems) return RawDimseCheck::Full;
        ++item_count;

        if (ilen == 0xFFFFFFFFu) {
            const RawDimseCheck rc = validate_raw_dataset_span(*cur, explicit_vr, depth + 1, true);
            if (rc != RawDimseCheck::Ok) return rc;
        } else {
            if (ilen > cur->len - cur->pos) return RawDimseCheck::Abort;
            StrictReader sub{cur->p + cur->pos, static_cast<std::size_t>(ilen), 0u};
            cur->pos += static_cast<std::size_t>(ilen);
            const RawDimseCheck rc = validate_raw_dataset_span(sub, explicit_vr, depth + 1, false);
            if (rc != RawDimseCheck::Ok) return rc;
            if (sub.pos != sub.len) return RawDimseCheck::Abort;
        }
    }
    if (!defined_len) return RawDimseCheck::Abort;
    return (cur->pos == cur->len) ? RawDimseCheck::Ok : RawDimseCheck::Abort;
}

RawDimseCheck validate_raw_dataset_span(StrictReader& r, bool explicit_vr, int depth, bool stop_at_item_delim) {
    if (depth > kMaxSqDepth) return RawDimseCheck::Abort;
    std::unordered_set<uint32_t> seen_tags;
    std::size_t tag_count = 0;

    while (r.pos < r.len) {
        uint16_t g = 0, e = 0;
        if (!strict_read_u16(r, g) || !strict_read_u16(r, e)) return RawDimseCheck::Abort;
        if (stop_at_item_delim && g == 0xFFFEu && e == 0xE00Du) {
            uint32_t dlen = 0;
            if (!strict_read_u32(r, dlen) || dlen != 0u) return RawDimseCheck::Abort;
            return RawDimseCheck::Ok;
        }
        if (g == 0xFFFEu) {
            return (depth == 0 && !stop_at_item_delim) ? RawDimseCheck::Malformed : RawDimseCheck::Abort;
        }

        kcenon::pacs::encoding::vr_type vr = kcenon::pacs::encoding::vr_type::UN;
        uint32_t vlen = 0;
        if (explicit_vr) {
            if (r.len - r.pos < 2u) return RawDimseCheck::Abort;
            const std::string_view vr_sv(reinterpret_cast<const char*>(r.p + r.pos), 2u);
            r.pos += 2u;
            const auto parsed_vr = kcenon::pacs::encoding::from_string(vr_sv);
            if (!parsed_vr) return RawDimseCheck::Abort;
            vr = *parsed_vr;
            if (salus_is_long_vr(vr)) {
                uint16_t reserved = 0;
                if (!strict_read_u16(r, reserved) || !strict_read_u32(r, vlen)) return RawDimseCheck::Abort;
            } else {
                uint16_t vlen16 = 0;
                if (!strict_read_u16(r, vlen16)) return RawDimseCheck::Abort;
                vlen = vlen16;
            }
        } else {
            if (!strict_read_u32(r, vlen)) return RawDimseCheck::Abort;
            if (e == 0x0000u) {
                vr = kcenon::pacs::encoding::vr_type::UL;
            } else if (vlen == 0xFFFFFFFFu) {
                vr = kcenon::pacs::encoding::vr_type::SQ;
            } else if (const auto ti = kcenon::pacs::core::dicom_dictionary::instance().find(
                           kcenon::pacs::core::dicom_tag{g, e})) {
                vr = static_cast<kcenon::pacs::encoding::vr_type>(ti->vr);
            }
        }

        const uint32_t key = (static_cast<uint32_t>(g) << 16) | e;
        if (!seen_tags.insert(key).second) {
            if (depth == 0 && (g == 0x0008u && (e == 0x0016u || e == 0x0018u))) {
                return RawDimseCheck::DupUid;
            }
            return RawDimseCheck::DupTag;
        }
        if (tag_count >= kMaxTagsPerDs) return RawDimseCheck::Full;
        ++tag_count;

        if (vr == kcenon::pacs::encoding::vr_type::SQ) {
            const RawDimseCheck sq_rc = validate_raw_sq_span(r, vlen, explicit_vr, depth);
            if (sq_rc != RawDimseCheck::Ok) return sq_rc;
            continue;
        }
        const std::size_t max_b = max_bytes_for_tag(kcenon::pacs::core::dicom_tag{g, e});
        if (vlen == 0xFFFFFFFFu || vlen > max_b || vlen > r.len - r.pos) {
            return RawDimseCheck::Abort;
        }
        r.pos += static_cast<std::size_t>(vlen);
    }
    return stop_at_item_delim ? RawDimseCheck::Abort : RawDimseCheck::Ok;
}

RawDimseCheck validate_raw_top_level_dataset(std::span<const uint8_t> data, bool explicit_vr) {
    StrictReader r{data.data(), data.size(), 0u};
    return validate_raw_dataset_span(r, explicit_vr, 0, false);
}

int32_t validate_part10_strict(std::span<const uint8_t> raw) noexcept {
    if (raw.size() < 132u || std::memcmp(raw.data() + 128u, "DICM", 4u) != 0) {
        return SALUS_PACS_ERR_BAD_DICM;
    }
    StrictReader r{raw.data(), raw.size(), 132u};
    bool seen_valid_ts = false;
    bool explicit_body = true;
    bool have_prev_meta = false;
    uint16_t prev_meta_e = 0;

    while (r.pos < r.len) {
        if (r.len - r.pos < 2u) return SALUS_PACS_ERR_BAD_DICM;
        const uint16_t g = read_u16_le(r.p + r.pos);
        if (g != 0x0002u) break;
        r.pos += 2u;
        uint16_t e = 0;
        if (!strict_read_u16(r, e) || r.len - r.pos < 2u) return SALUS_PACS_ERR_BAD_DICM;
        const std::string_view vr_sv(reinterpret_cast<const char*>(r.p + r.pos), 2u);
        r.pos += 2u;
        const auto parsed_vr = kcenon::pacs::encoding::from_string(vr_sv);
        if (!parsed_vr) return SALUS_PACS_ERR_BAD_DICM;
        if (have_prev_meta && e <= prev_meta_e) return SALUS_PACS_ERR_BAD_DICM;
        have_prev_meta = true;
        prev_meta_e = e;

        uint32_t vlen = 0;
        if (salus_is_long_vr(*parsed_vr)) {
            uint16_t res = 0;
            if (!strict_read_u16(r, res) || !strict_read_u32(r, vlen)) return SALUS_PACS_ERR_BAD_DICM;
        } else {
            uint16_t vlen16 = 0;
            if (!strict_read_u16(r, vlen16)) return SALUS_PACS_ERR_BAD_DICM;
            vlen = vlen16;
        }
        if (vlen == 0xFFFFFFFFu || vlen > kMaxTagValBytes || vlen > r.len - r.pos) {
            return SALUS_PACS_ERR_BAD_DICM;
        }
        if (e == 0x0010u) {
            std::size_t tlen = static_cast<std::size_t>(vlen);
            const uint8_t* val = r.p + r.pos;
            while (tlen > 0u && (val[tlen - 1u] == ' ' || val[tlen - 1u] == 0u)) --tlen;
            const std::string_view ts_sv(reinterpret_cast<const char*>(val), tlen);
            if (ts_sv == kDicomTsExplicitLe) {
                explicit_body = true;
                seen_valid_ts = true;
            } else if (ts_sv == kDicomTsImplicitLe) {
                explicit_body = false;
                seen_valid_ts = true;
            } else {
                return SALUS_PACS_ERR_BAD_DICM;
            }
        }
        r.pos += static_cast<std::size_t>(vlen);
    }
    if (!seen_valid_ts) return SALUS_PACS_ERR_BAD_DICM;
    return strict_validate_dataset(r, explicit_body, 0, false);
}

// ---------------- Allow-List Recursive-SQ PS3.15 De-identification ----------------

bool has_ctl_or_nul(std::span<const uint8_t> sp) noexcept {
    for (uint8_t c : sp) {
        if (c < 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

std::string_view uid_remap_domain(uint16_t g, uint16_t e, bool in_sq) noexcept {
    if (g == 0x0020u && e == 0x000Du) return "salus-study-uid";
    if (g == 0x0020u && e == 0x000Eu) return "salus-series-uid";
    if (g == 0x0008u && e == 0x0018u) return "salus-sop-uid";
    if (in_sq && g == 0x0008u && e == 0x1155u) return "salus-sop-uid";
    if (g == 0x0020u && e == 0x0052u) return "salus-for-uid";
    if (g == 0x0008u && e == 0x0014u) return "salus-creator-uid";
    if (g == 0x0020u && e == 0x0200u) return "salus-sync-for-uid";
    if (g == 0x0008u && e == 0x3010u) return "salus-irrad-uid";
    if (g == 0x0028u && e == 0x1199u) return "salus-pal-uid";
    if (g == 0x0028u && e == 0x1214u) return "salus-lpal-uid";
    return {};
}

bool is_safe_technical_sq_tag(uint16_t g, uint16_t e) noexcept {
    if (g == 0x0008u && (e == 0x1115u || e == 0x1140u || e == 0x2112u)) return true;
    if (g == 0x0020u && (e == 0x9113u || e == 0x9116u)) return true;
    if (g == 0x0028u && (e == 0x6100u || e == 0x9110u)) return true;
    if (g == 0x5200u && (e == 0x9229u || e == 0x9230u)) return true;
    return false;
}

bool is_safe_technical_tag(const kcenon::pacs::core::dicom_element& el, bool in_sq) noexcept {
    using kcenon::pacs::encoding::vr_type;
    const uint16_t g = el.tag().group();
    const uint16_t e = el.tag().element();
    const vr_type vr = el.vr();
    if (vr == vr_type::UN || vr == vr_type::SQ) return false;
    if ((g & 1u) != 0u) return false;
    if ((g & 0xFF00u) == 0x5000u || (g & 0xFF00u) == 0x6000u) return false;
    if (g == 0x7FE0u && e == 0x0010u) {
        return vr == vr_type::OB || vr == vr_type::OW;
    }

    std::optional<vr_type> req_vr;
    std::optional<vr_type> alt_vr;
    std::size_t max_len = 64u;
    if (g == 0x0008u) {
        if (e == 0x0005u || e == 0x0008u || e == 0x0060u || e == 0x0064u) {
            req_vr = vr_type::CS;
            max_len = (e == 0x0008u || e == 0x0005u) ? 64u : 16u;
        } else if (e == 0x0016u || (in_sq && e == 0x1150u)) {
            req_vr = vr_type::UI;
            max_len = 64u;
        }
    } else if (g == 0x0012u) {
        if (e == 0x0062u) { req_vr = vr_type::CS; max_len = 16u; }
        else if (e == 0x0063u) { req_vr = vr_type::LO; max_len = 64u; }
    } else if (g == 0x0018u) {
        if (e == 0x0015u) { req_vr = vr_type::CS; max_len = 16u; }
        else if (e == 0x0050u || e == 0x0060u || e == 0x0088u) { req_vr = vr_type::DS; max_len = 32u; }
    } else if (g == 0x0020u) {
        if (e == 0x0011u || e == 0x0013u) { req_vr = vr_type::IS; max_len = 16u; }
        else if (e == 0x0032u || e == 0x0037u || e == 0x1041u) { req_vr = vr_type::DS; max_len = 128u; }
    } else if (g == 0x0028u) {
        if (e == 0x0002u || e == 0x0006u || e == 0x0010u || e == 0x0011u ||
            e == 0x0100u || e == 0x0101u || e == 0x0102u || e == 0x0103u) {
            if (vr == vr_type::US && el.raw_data().size() == 2u) return true;
            const auto sp = trimmed_raw_span(el);
            if (vr == vr_type::IS && sp.size() <= 12u && !has_ctl_or_nul(sp)) return true;
            return false;
        } else if (e == 0x0004u || e == 0x0301u) {
            req_vr = vr_type::CS; max_len = 16u;
        } else if (e == 0x0008u) {
            req_vr = vr_type::IS; max_len = 12u;
        } else if (e == 0x0030u || e == 0x1050u || e == 0x1051u || e == 0x1052u || e == 0x1053u) {
            req_vr = vr_type::DS; max_len = 32u;
        } else if (e == 0x1054u) {
            req_vr = vr_type::LO; alt_vr = vr_type::CS; max_len = 64u;
        }
    }
    if (!req_vr) return false;
    if (vr != *req_vr && (!alt_vr || vr != *alt_vr)) return false;
    const auto sp = trimmed_raw_span(el);
    if (sp.size() > max_len || has_ctl_or_nul(sp)) return false;
    return true;
}

int32_t scrub_dataset_ps315(const kcenon::pacs::core::dicom_dataset& src,
                            kcenon::pacs::core::dicom_dataset& dst,
                            bool in_sq,
                            int depth,
                            const std::array<uint8_t, 32>& uid_key) {
    using kcenon::pacs::core::dicom_dataset;
    using kcenon::pacs::encoding::vr_type;
    if (depth > kMaxSqDepth) return SALUS_PACS_ERR_INVALID;

    for (const auto& [tag, el] : src) {
        const uint16_t g = tag.group();
        const uint16_t e = tag.element();
        if (!in_sq && g == 0x0010u && e == 0x0010u) {
            dst.set_string(tag, vr_type::PN, "ANONYMIZED");
        } else if (!in_sq && g == 0x0010u && e == 0x0020u) {
            const std::string pat_id = raw_string_trimmed(src, tag);
            const std::string anon = pat_id.empty() ? std::string("ANON-ID") : hmac_remap_patient_id(uid_key, pat_id);
            dst.set_string(tag, vr_type::LO, anon);
        } else if (const auto dom = uid_remap_domain(g, e, in_sq); !dom.empty() && el.vr() == vr_type::UI) {
            const std::string orig = raw_string_trimmed(src, tag);
            if (!orig.empty()) {
                dst.set_string(tag, vr_type::UI, hmac_remap_uid(uid_key, dom, orig));
            }
        } else if (el.vr() == vr_type::SQ) {
            if (is_safe_technical_sq_tag(g, e)) {
                auto& dst_items = dst.get_or_create_sequence(tag);
                for (const auto& item : el.sequence_items()) {
                    dicom_dataset clean_item;
                    const int32_t rc = scrub_dataset_ps315(item, clean_item, true, depth + 1, uid_key);
                    if (rc != SALUS_PACS_OK) return rc;
                    dst_items.push_back(std::move(clean_item));
                }
            }
        } else if (is_safe_technical_tag(el, in_sq)) {
            dst.insert(el);
        }
    }
    return SALUS_PACS_OK;
}

// ---------------- HL7 ORM^O01 -> MWL Implementation ----------------

int32_t hl7_orm_to_mwl_impl(std::string_view hl7_orm, int32_t dst_dicom_handle, bool transcode_bytes) {
    if (hl7_orm.empty()) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(dst_dicom_handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::string normalized;
        normalized.reserve(hl7_orm.size());
        for (char ch : hl7_orm) {
            if (ch == '\0') return SALUS_PACS_ERR_INVALID;
            if (ch == '\n') {
                if (normalized.empty() || normalized.back() != '\r') normalized.push_back('\r');
            } else {
                normalized.push_back(ch);
            }
        }

        auto parsed = pacs::bridge::hl7::hl7_message::parse(normalized);
        if (!parsed) return SALUS_PACS_ERR_INVALID;

        if (normalized.size() < 9 || normalized.compare(0, 3, "MSH") != 0) return SALUS_PACS_ERR_INVALID;
        const char field_sep = normalized[3];
        if (field_sep != '|' || normalized[8] != field_sep) return SALUS_PACS_ERR_INVALID;
        for (int idx = 4; idx < 8; ++idx) {
            if (!is_msh2_sep_char(static_cast<unsigned char>(normalized[idx]),
                                  static_cast<unsigned char>(field_sep))) {
                return SALUS_PACS_ERR_INVALID;
            }
            for (int prev = 4; prev < idx; ++prev) {
                if (normalized[idx] == normalized[prev]) return SALUS_PACS_ERR_INVALID;
            }
        }
        const char comp_sep = normalized[4];
        const std::string msh9 = std::string(parsed.value().get_value("MSH.9.1"));
        if (msh9 != "ORM" && msh9 != "OMG") return SALUS_PACS_ERR_INVALID;
        const std::string msh18 = std::string(parsed.value().get_value("MSH.18.1"));
        std::string dicom_charset = "ISO_IR 192";
        bool require_ascii = false;
        if (!msh18.empty()) {
            if (msh18 == "UNICODE UTF-8" || msh18 == "UTF-8" || msh18 == "ISO_IR 192") {
                dicom_charset = "ISO_IR 192";
            } else if (msh18 == "ASCII") {
                dicom_charset = "ISO_IR 192";
                require_ascii = true;
            } else if (msh18 == "ISO 2022 IR 149" || msh18 == "EUC-KR" || msh18 == "KS X 1001") {
                dicom_charset = transcode_bytes ? "ISO_IR 192" : "ISO 2022 IR 149";
                require_ascii = !transcode_bytes;
            } else if (msh18 == "8859/1" || msh18 == "ISO-8859-1") {
                dicom_charset = transcode_bytes ? "ISO_IR 192" : "ISO_IR 100";
                require_ascii = !transcode_bytes;
            } else {
                return SALUS_PACS_ERR_CHARSET;
            }
        }

        {
            const std::string orc_tag = std::string("ORC") + field_sep;
            const std::string pid_tag = std::string("PID") + field_sep;
            const std::string obr_tag = std::string("OBR") + field_sep;
            int pid_count = 0;
            int obr_count = 0;
            std::size_t pos = 0;
            while (pos < normalized.size()) {
                std::size_t end = normalized.find('\r', pos);
                if (end == std::string::npos) end = normalized.size();
                if (end - pos >= 4 && normalized.compare(pos, 4, pid_tag) == 0) {
                    ++pid_count;
                } else if (end - pos >= 4 && normalized.compare(pos, 4, obr_tag) == 0) {
                    ++obr_count;
                } else if (end - pos >= 4 && normalized.compare(pos, 4, orc_tag) == 0) {
                    const std::string seg = normalized.substr(pos, end - pos);
                    const std::size_t p1 = seg.find(field_sep, 4);
                    const std::string ctrl = trim_ascii(first_component(
                        seg.substr(4, (p1 == std::string::npos ? seg.size() : p1) - 4), comp_sep));
                    if (!is_active_orc1(ctrl)) return SALUS_PACS_ERR_INVALID;
                    int field = 0;
                    std::size_t cur = 0;
                    std::string orc5;
                    while (cur < seg.size()) {
                        std::size_t nxt = seg.find(field_sep, cur);
                        if (nxt == std::string::npos) nxt = seg.size();
                        if (field == 5) {
                            orc5 = trim_ascii(first_component(seg.substr(cur, nxt - cur), comp_sep));
                            break;
                        }
                        ++field;
                        cur = nxt + 1;
                    }
                    if (!is_active_orc5(orc5)) return SALUS_PACS_ERR_INVALID;
                }
                pos = end + 1;
            }
            if (pid_count != 1 || obr_count != 1) return SALUS_PACS_ERR_INVALID;
        }

        std::string pid_id = std::string(parsed.value().get_value("PID.3.1"));
        std::string pid_name;
        {
            const std::array<std::string, 5> comps = {
                std::string(parsed.value().get_value("PID.5.1")),
                std::string(parsed.value().get_value("PID.5.2")),
                std::string(parsed.value().get_value("PID.5.3")),
                std::string(parsed.value().get_value("PID.5.5")),
                std::string(parsed.value().get_value("PID.5.4")),
            };
            for (const auto& c : comps) {
                if (c.find('^') != std::string::npos || c.find('=') != std::string::npos) {
                    return SALUS_PACS_ERR_INVALID;
                }
            }
            std::size_t last = 5;
            while (last > 0 && comps[last - 1].empty()) --last;
            for (std::size_t idx = 0; idx < last; ++idx) {
                if (idx > 0) pid_name.push_back('^');
                pid_name += comps[idx];
            }
        }
        std::string accession = std::string(parsed.value().get_value("OBR.3.1"));
        const std::string modality = std::string(parsed.value().get_value("OBR.24.1"));
        std::string proc_desc = std::string(parsed.value().get_value("OBR.4.1"));

        if (pid_id.empty() || pid_name.empty() || accession.empty()) return SALUS_PACS_ERR_INVALID;

        if (transcode_bytes) {
            auto transcode_field = [&](std::string& f) -> int32_t {
                char* utf8 = nullptr;
                std::size_t ulen = 0;
                const int32_t rc = salus_decode_hl7_charset_to_utf8(
                    msh18.c_str(),
                    reinterpret_cast<const uint8_t*>(f.data()),
                    f.size(),
                    &utf8,
                    &ulen);
                if (rc == SALUS_PACS_OK && utf8) {
                    f.assign(utf8, ulen);
                }
                std::free(utf8);
                return rc;
            };
            for (std::string* fp : {&pid_id, &pid_name, &accession, &proc_desc}) {
                const int32_t rc = transcode_field(*fp);
                if (rc != SALUS_PACS_OK) return rc;
            }
        }

        if (pid_id.size() > 64u || pid_name.size() > 64u || accession.size() > 16u ||
            modality.size() > 16u || proc_desc.size() > 64u) {
            return SALUS_PACS_ERR_INVALID;
        }
        const auto has_bad_chars = [](const std::string& s) {
            for (unsigned char c : s) {
                if (c == '\\' || c < 0x20u || c == 0x7Fu) return true;
            }
            return false;
        };
        if (has_bad_chars(pid_id) || has_bad_chars(pid_name) ||
            has_bad_chars(accession) || has_bad_chars(proc_desc)) {
            return SALUS_PACS_ERR_INVALID;
        }
        if (require_ascii) {
            if (has_non_ascii_bytes(pid_id) || has_non_ascii_bytes(pid_name) ||
                has_non_ascii_bytes(accession) || has_non_ascii_bytes(proc_desc)) {
                return SALUS_PACS_ERR_CHARSET;
            }
        } else {
            if (!is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(pid_id.data()), pid_id.size()) ||
                !is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(pid_name.data()), pid_name.size()) ||
                !is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(accession.data()), accession.size()) ||
                !is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(proc_desc.data()), proc_desc.size())) {
                return SALUS_PACS_ERR_CHARSET;
            }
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
        if (!proc_desc.empty()) {
            slot->ds.set_string(dicom_tag{0x0040, 0x0007}, vr_type::LO, proc_desc);
        }
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_INVALID;
    }
}

// ---------------- Real TCP + OpenSSL 3 TLS 1.3 / mTLS DIMSE SCP & SCU ----------------

bool is_valid_ae(const char* ae) noexcept {
    if (!ae || ae[0] == '\0') return false;
    const std::size_t n = std::strlen(ae);
    if (n > 16u) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(ae[i]);
        if (c < 0x20u || c == '\\' || c >= 0x7Fu) return false;
    }
    return true;
}

bool is_valid_uid_str(std::string_view uid) noexcept {
    if (uid.empty() || uid.size() > 64u || uid.front() == '.' || uid.back() == '.') return false;
    std::size_t comp_len = 0u;
    char comp_first = '\0';
    for (char c : uid) {
        if (c == '.') {
            if (comp_len == 0u) return false;
            comp_len = 0u;
            comp_first = '\0';
        } else if (c >= '0' && c <= '9') {
            if (comp_len == 0u) {
                comp_first = c;
            } else if (comp_first == '0') {
                return false;
            }
            ++comp_len;
        } else {
            return false;
        }
    }
    return comp_len > 0u;
}

bool is_supported_storage_sop(std::string_view uid) noexcept {
    static constexpr std::string_view kStorageUids[] = {
        "1.2.840.10008.5.1.4.1.1.1",
        "1.2.840.10008.5.1.4.1.1.1.1",
        "1.2.840.10008.5.1.4.1.1.2",
        "1.2.840.10008.5.1.4.1.1.2.1",
        "1.2.840.10008.5.1.4.1.1.4",
        "1.2.840.10008.5.1.4.1.1.4.1",
        "1.2.840.10008.5.1.4.1.1.6.1",
        "1.2.840.10008.5.1.4.1.1.7",
        "1.2.840.10008.5.1.4.1.1.7.1",
        "1.2.840.10008.5.1.4.1.1.7.2",
        "1.2.840.10008.5.1.4.1.1.7.3",
        "1.2.840.10008.5.1.4.1.1.7.4",
    };
    for (const auto u : kStorageUids) {
        if (uid == u) return true;
    }
    return false;
}

int64_t now_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void ensure_sigpipe_ignored() noexcept {
#if defined(SIGPIPE)
    static const bool ignored = []() noexcept {
        std::signal(SIGPIPE, SIG_IGN);
        return true;
    }();
    (void)ignored;
#endif
}

bool parse_bind_host(const char* raw_host, std::string& out_host) {
    out_host.clear();
    if (!raw_host || raw_host[0] == '\0') return false;
    const std::string_view sv(raw_host);
    for (unsigned char c : sv) {
        if (c <= 0x20u || c == 0x7Fu) return false;
    }
    std::string_view inner = sv;
    bool bracketed = false;
    if (sv.front() == '[') {
        if (sv.size() <= 2u || sv.back() != ']') return false;
        inner = sv.substr(1u, sv.size() - 2u);
        bracketed = true;
    } else if (sv.find('[') != std::string_view::npos || sv.find(']') != std::string_view::npos) {
        return false;
    }
    if (inner.empty() || inner.size() >= 512u ||
        inner.find('[') != std::string_view::npos || inner.find(']') != std::string_view::npos) {
        return false;
    }
    const std::size_t pct = inner.find('%');
    const std::string_view ip_only = (pct != std::string_view::npos) ? inner.substr(0u, pct) : inner;
    if (pct != std::string_view::npos && pct + 1u >= inner.size()) return false;
    if (ip_only.empty()) return false;
    const std::string ip_str(ip_only);
    struct in_addr ipv4{};
    struct in6_addr ipv6{};
    if (!bracketed && pct == std::string_view::npos && ::inet_pton(AF_INET, ip_str.c_str(), &ipv4) == 1) {
        out_host = std::string(inner);
        return true;
    }
    if (::inet_pton(AF_INET6, ip_str.c_str(), &ipv6) == 1) {
        out_host = std::string(inner);
        return true;
    }
    if (bracketed || pct != std::string_view::npos || inner.find(':') != std::string_view::npos) {
        return false;
    }
    out_host = std::string(inner);
    return true;
}

bool wait_fd_rw(int fd, bool want_write, int64_t deadline_ms, int wake_fd = -1) noexcept {
    for (;;) {
        const int64_t rem = deadline_ms - now_ms();
        if (rem <= 0) return false;
        struct pollfd pfds[2]{};
        nfds_t nfds = 1;
        pfds[0].fd = fd;
        pfds[0].events = want_write ? POLLOUT : POLLIN;
        pfds[0].revents = 0;
        if (wake_fd >= 0) {
            pfds[1].fd = wake_fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2;
        }
        const int timeout_ms = (rem > 60000) ? 60000 : static_cast<int>(rem);
        const int rc = ::poll(pfds, nfds, timeout_ms);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (rc == 0) return false;
        if (wake_fd >= 0 && (pfds[1].revents & POLLIN) != 0) return false;
        if ((pfds[0].revents & (POLLERR | POLLNVAL)) != 0) return false;
        return true;
    }
}

bool set_nonblocking_and_nosigpipe(int fd) noexcept {
    ensure_sigpipe_ignored();
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    if (::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return false;
#ifdef SO_NOSIGPIPE
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    const int nodelay = 1;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    return true;
}

struct ScpConnTransport {
    int fd = -1;
    int wake_fd = -1;
#ifdef PACS_WITH_TLS
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
#endif
    ~ScpConnTransport() {
#ifdef PACS_WITH_TLS
        if (ssl) {
            (void)SSL_shutdown(ssl);
            SSL_free(ssl);
            ssl = nullptr;
        }
        if (ctx) {
            SSL_CTX_free(ctx);
            ctx = nullptr;
        }
#endif
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }
};

bool scp_write_all(ScpConnTransport& t, const uint8_t* data, std::size_t len, int64_t deadline_ms) noexcept {
    std::size_t sent = 0u;
    while (sent < len) {
        if (now_ms() >= deadline_ms) return false;
#ifdef PACS_WITH_TLS
        if (t.ssl) {
            ERR_clear_error();
            const int n = SSL_write(t.ssl, data + sent, static_cast<int>(len - sent));
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                continue;
            }
            const int err = SSL_get_error(t.ssl, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (!wait_fd_rw(t.fd, err == SSL_ERROR_WANT_WRITE, deadline_ms, t.wake_fd)) return false;
                continue;
            }
            return false;
        }
#endif
        int sflags = 0;
#ifdef MSG_NOSIGNAL
        sflags = MSG_NOSIGNAL;
#endif
        const ssize_t n = ::send(t.fd, data + sent, len - sent, sflags);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!wait_fd_rw(t.fd, true, deadline_ms, t.wake_fd)) return false;
            continue;
        }
        return false;
    }
    return true;
}

bool scp_read_exact(ScpConnTransport& t, uint8_t* dst, std::size_t len, int64_t deadline_ms) noexcept {
    std::size_t got = 0u;
    while (got < len) {
        if (now_ms() >= deadline_ms) return false;
#ifdef PACS_WITH_TLS
        if (t.ssl) {
            ERR_clear_error();
            const int n = SSL_read(t.ssl, dst + got, static_cast<int>(len - got));
            if (n > 0) {
                got += static_cast<std::size_t>(n);
                continue;
            }
            const int err = SSL_get_error(t.ssl, n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (!wait_fd_rw(t.fd, err == SSL_ERROR_WANT_WRITE, deadline_ms, t.wake_fd)) return false;
                continue;
            }
            return false;
        }
#endif
        const ssize_t n = ::recv(t.fd, dst + got, len - got, 0);
        if (n > 0) {
            got += static_cast<std::size_t>(n);
            continue;
        }
        if (n == 0) return false;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!wait_fd_rw(t.fd, false, deadline_ms, t.wake_fd)) return false;
            continue;
        }
        return false;
    }
    return true;
}

enum class ReadPduStatus { Ok, IoError, Oversized };

ReadPduStatus scp_read_full_pdu(ScpConnTransport& t, std::vector<uint8_t>& out_pdu, int64_t deadline_ms) {
    uint8_t hdr[6];
    if (!scp_read_exact(t, hdr, 6u, deadline_ms)) return ReadPduStatus::IoError;
    const uint32_t plen = (static_cast<uint32_t>(hdr[2]) << 24) |
                          (static_cast<uint32_t>(hdr[3]) << 16) |
                          (static_cast<uint32_t>(hdr[4]) << 8) |
                          static_cast<uint32_t>(hdr[5]);
    const uint32_t max_allowed = (hdr[0] == 0x04u) ? kDefaultMaxPduSize : 65536u;
    if (plen > max_allowed) return ReadPduStatus::Oversized;
    out_pdu.resize(6u + static_cast<std::size_t>(plen));
    std::memcpy(out_pdu.data(), hdr, 6u);
    if (plen > 0u) {
        if (!scp_read_exact(t, out_pdu.data() + 6u, plen, deadline_ms)) return ReadPduStatus::IoError;
    }
    return ReadPduStatus::Ok;
}

struct DimseServerSlot {
    std::string ae_title;
    std::string store_dir;
    bool has_store = false;
    bool tls_enabled = false;
    bool require_ae_cert_match = false;
    int listen_fd = -1;
    int wake_pipe[2]{-1, -1};
    int32_t port = 0;
    std::mutex mu;
    std::condition_variable conn_cv;
    bool stop_requested = false;
    int active_conns = 0;
    int32_t received_count = 0;
#ifdef PACS_WITH_TLS
    SSL_CTX* tls_ctx = nullptr;
#endif
    std::thread worker;

    ~DimseServerSlot() {
        stop_and_join();
    }

    bool is_stop_requested() {
        std::lock_guard<std::mutex> lock(mu);
        return stop_requested;
    }

    void stop_and_join() {
        {
            std::lock_guard<std::mutex> lock(mu);
            stop_requested = true;
        }
        if (wake_pipe[1] >= 0) {
            const char x = 'x';
            if (::write(wake_pipe[1], &x, 1) < 0) {}
        }
        if (worker.joinable()) worker.join();
        {
            std::unique_lock<std::mutex> lock(mu);
            conn_cv.wait(lock, [this]() { return active_conns == 0; });
        }
        if (listen_fd >= 0) { ::close(listen_fd); listen_fd = -1; }
        if (wake_pipe[0] >= 0) { ::close(wake_pipe[0]); wake_pipe[0] = -1; }
        if (wake_pipe[1] >= 0) { ::close(wake_pipe[1]); wake_pipe[1] = -1; }
#ifdef PACS_WITH_TLS
        if (tls_ctx) {
            SSL_CTX_free(tls_ctx);
            tls_ctx = nullptr;
        }
#endif
    }
};

struct ServerRegistry {
    struct Inner {
        std::mutex mu;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<DimseServerSlot>, kMaxServers> table;

        ~Inner() {
            std::array<std::shared_ptr<DimseServerSlot>, kMaxServers> remaining{};
            {
                std::lock_guard<std::mutex> lock(mu);
                remaining = table.drain_locked();
            }
            for (auto& server : remaining) {
                if (server) server->stop_and_join();
            }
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
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<DimseServerSlot>, kMaxServers>& table =
        storage.inner.table;

    ~ServerRegistry();
};

std::atomic<bool> g_pacs_server_registry_destroyed{false};

ServerRegistry::~ServerRegistry() {
    const bool quiesced = salus::rt::exit_quiesce_registry().quiesce_all_pools();
    if (g_pacs_server_registry_destroyed.exchange(true, std::memory_order_acq_rel)) return;
    if (!quiesced) return;
    storage.inner.~Inner();
}

ServerRegistry& server_registry() noexcept {
    static ServerRegistry reg;
    return reg;
}

void stop_all_servers_atexit() noexcept {
    if (!salus::rt::exit_quiesce_registry().quiesce_all_pools()) return;
    if (g_pacs_server_registry_destroyed.load(std::memory_order_acquire)) return;
    std::array<std::shared_ptr<DimseServerSlot>, kMaxServers> remaining{};
    {
        auto& reg = server_registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        remaining = reg.table.drain_locked();
    }
    for (auto& server : remaining) {
        if (server) server->stop_and_join();
    }
}

std::shared_ptr<DimseServerSlot> lookup_server(int32_t handle) noexcept {
    if (g_pacs_server_registry_destroyed.load(std::memory_order_acquire)) return {};
    auto& reg = server_registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
}

bool check_assoc_uid_bytes(std::span<const uint8_t> raw) noexcept {
    if (raw.empty() || raw.size() > 64u) return false;
    std::size_t n = raw.size();
    while (n > 0u && (raw[n - 1u] == static_cast<uint8_t>(' ') || raw[n - 1u] == 0u)) {
        --n;
    }
    if (n == 0u) return false;
    for (std::size_t i = 0u; i < n; ++i) {
        if (raw[i] == 0u) return false;
    }
    return is_valid_uid_str(std::string_view(reinterpret_cast<const char*>(raw.data()), n));
}

bool validate_raw_ae_field(std::span<const uint8_t> field) noexcept {
    if (field.size() != 16u) return false;
    bool non_space = false;
    for (const uint8_t b : field) {
        if (b < 0x20u || b == static_cast<uint8_t>('\\') || b >= 0x7Fu) return false;
        if (b != static_cast<uint8_t>(' ')) non_space = true;
    }
    return non_space;
}

bool validate_raw_assoc_rq(std::span<const uint8_t> raw_pdu) noexcept {
    if (raw_pdu.size() < 74u || raw_pdu[0] != 0x01u) return false;
    const uint32_t pdu_len = (static_cast<uint32_t>(raw_pdu[2]) << 24) |
                             (static_cast<uint32_t>(raw_pdu[3]) << 16) |
                             (static_cast<uint32_t>(raw_pdu[4]) << 8) |
                             static_cast<uint32_t>(raw_pdu[5]);
    if (pdu_len != raw_pdu.size() - 6u) return false;
    if (raw_pdu[6] != 0x00u || raw_pdu[7] != 0x01u) return false;
    if (!validate_raw_ae_field(raw_pdu.subspan(10u, 16u)) ||
        !validate_raw_ae_field(raw_pdu.subspan(26u, 16u))) {
        return false;
    }
    std::size_t pos = 74u;
    std::size_t app_ctx_count = 0u;
    std::size_t max_pdu_count = 0u;
    while (pos < raw_pdu.size()) {
        if (raw_pdu.size() - pos < 4u) return false;
        const uint8_t itype = raw_pdu[pos];
        const uint16_t ilen = static_cast<uint16_t>(
            (static_cast<uint16_t>(raw_pdu[pos + 2u]) << 8) | raw_pdu[pos + 3u]);
        pos += 4u;
        if (ilen > raw_pdu.size() - pos) return false;
        const auto item = raw_pdu.subspan(pos, ilen);
        if (itype == 0x10u) {
            ++app_ctx_count;
            if (app_ctx_count != 1u || !check_assoc_uid_bytes(item)) return false;
        } else if (itype == 0x20u) {
            if (ilen < 4u) return false;
            std::size_t spos = 4u;
            std::size_t abs_count = 0u;
            std::size_t ts_count = 0u;
            while (spos < ilen) {
                if (ilen - spos < 4u) return false;
                const uint8_t stype = item[spos];
                const uint16_t slen = static_cast<uint16_t>(
                    (static_cast<uint16_t>(item[spos + 2u]) << 8) | item[spos + 3u]);
                spos += 4u;
                if (slen > ilen - spos) return false;
                const auto sub = item.subspan(spos, slen);
                if (stype == 0x30u) {
                    ++abs_count;
                    if (abs_count != 1u || !check_assoc_uid_bytes(sub)) return false;
                } else if (stype == 0x40u) {
                    ++ts_count;
                    if (!check_assoc_uid_bytes(sub)) return false;
                }
                spos += slen;
            }
            if (spos != ilen || abs_count != 1u || ts_count == 0u) return false;
        } else if (itype == 0x50u) {
            std::size_t spos = 0u;
            while (spos < ilen) {
                if (ilen - spos < 4u) return false;
                const uint8_t stype = item[spos];
                const uint16_t slen = static_cast<uint16_t>(
                    (static_cast<uint16_t>(item[spos + 2u]) << 8) | item[spos + 3u]);
                spos += 4u;
                if (slen > ilen - spos) return false;
                if (stype == 0x51u) {
                    ++max_pdu_count;
                    if (max_pdu_count != 1u || slen != 4u) return false;
                    const uint32_t max_pdu =
                        (static_cast<uint32_t>(item[spos]) << 24) |
                        (static_cast<uint32_t>(item[spos + 1u]) << 16) |
                        (static_cast<uint32_t>(item[spos + 2u]) << 8) |
                        static_cast<uint32_t>(item[spos + 3u]);
                    if (max_pdu > 0u && max_pdu < 16u) return false;
                }
                spos += slen;
            }
            if (spos != ilen) return false;
        }
        pos += ilen;
    }
    return pos == raw_pdu.size() && app_ctx_count == 1u;
}

#ifdef PACS_WITH_TLS
bool peer_cert_matches_ae(SSL* ssl, std::string_view calling_ae) noexcept {
    if (!ssl || calling_ae.empty()) return false;
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    X509* cert = SSL_get1_peer_certificate(ssl);
#else
    X509* cert = SSL_get_peer_certificate(ssl);
#endif
    if (!cert) return false;
    bool matched = false;
    if (GENERAL_NAMES* sans = static_cast<GENERAL_NAMES*>(
            X509_get_ext_d2i(cert, NID_subject_alt_name, nullptr, nullptr))) {
        const int n = sk_GENERAL_NAME_num(sans);
        for (int i = 0; i < n && !matched; ++i) {
            const GENERAL_NAME* gn = sk_GENERAL_NAME_value(sans, i);
            if (!gn) continue;
            const ASN1_STRING* astr = nullptr;
            if (gn->type == GEN_DNS) astr = gn->d.dNSName;
            else if (gn->type == GEN_URI) astr = gn->d.uniformResourceIdentifier;
            if (astr) {
                const unsigned char* data = ASN1_STRING_get0_data(astr);
                const int len = ASN1_STRING_length(astr);
                if (data && len == static_cast<int>(calling_ae.size()) &&
                    std::memchr(data, 0, static_cast<std::size_t>(len)) == nullptr &&
                    std::memcmp(data, calling_ae.data(), calling_ae.size()) == 0) {
                    matched = true;
                }
            }
        }
        GENERAL_NAMES_free(sans);
    }
    if (!matched) {
        if (const X509_NAME* subj = X509_get_subject_name(cert)) {
            int pos = -1;
            while (!matched && (pos = X509_NAME_get_index_by_NID(subj, NID_commonName, pos)) >= 0) {
                const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subj, pos);
                const ASN1_STRING* astr = entry ? X509_NAME_ENTRY_get_data(entry) : nullptr;
                if (astr) {
                    const unsigned char* data = ASN1_STRING_get0_data(astr);
                    const int len = ASN1_STRING_length(astr);
                    if (data && len == static_cast<int>(calling_ae.size()) &&
                        std::memchr(data, 0, static_cast<std::size_t>(len)) == nullptr &&
                        std::memcmp(data, calling_ae.data(), calling_ae.size()) == 0) {
                        matched = true;
                    }
                }
            }
        }
    }
    X509_free(cert);
    return matched;
}
#endif

void scp_handle_connection(const std::shared_ptr<DimseServerSlot>& srv, int cfd) {
    using namespace kcenon::pacs::network;
    using namespace kcenon::pacs::encoding;
    ScpConnTransport tr;
    tr.fd = cfd;
    tr.wake_fd = srv->wake_pipe[0];
    if (!set_nonblocking_and_nosigpipe(cfd)) return;

    const int64_t assoc_deadline = now_ms() + 15000LL;
#ifdef PACS_WITH_TLS
    if (srv->tls_enabled) {
        SSL* ssl = SSL_new(srv->tls_ctx);
        if (!ssl || SSL_set_fd(ssl, cfd) != 1) {
            if (ssl) SSL_free(ssl);
            return;
        }
        tr.ssl = ssl;
        while (true) {
            if (now_ms() >= assoc_deadline) return;
            ERR_clear_error();
            const int rc = SSL_accept(ssl);
            if (rc == 1) break;
            const int err = SSL_get_error(ssl, rc);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (!wait_fd_rw(cfd, err == SSL_ERROR_WANT_WRITE, assoc_deadline, tr.wake_fd)) return;
                continue;
            }
            return;
        }
    }
#endif

    std::vector<uint8_t> raw_pdu;
    const ReadPduStatus rq_st = scp_read_full_pdu(tr, raw_pdu, assoc_deadline);
    if (rq_st != ReadPduStatus::Ok) {
        if (rq_st == ReadPduStatus::Oversized) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::invalid_pdu_parameter);
            (void)scp_write_all(tr, ab.data(), ab.size(), assoc_deadline);
        }
        return;
    }
    if (!validate_raw_assoc_rq(raw_pdu)) {
        const auto ab = pdu_encoder::encode_abort(
            abort_source::service_provider, abort_reason::invalid_pdu_parameter);
        (void)scp_write_all(tr, ab.data(), ab.size(), assoc_deadline);
        return;
    }
    auto dec_rq = pdu_decoder::decode(raw_pdu);
    if (dec_rq.is_err() || !std::holds_alternative<associate_rq>(dec_rq.value())) return;
    const auto& rq = std::get<associate_rq>(dec_rq.value());

    if (trim_uid_str(rq.application_context) != kDicomAppContextUid) {
        const associate_rj rj{
            reject_result::rejected_permanent,
            static_cast<uint8_t>(reject_source::service_user),
            static_cast<uint8_t>(reject_reason_user::application_context_not_supported)};
        const auto bytes = pdu_encoder::encode_associate_rj(rj);
        (void)scp_write_all(tr, bytes.data(), bytes.size(), assoc_deadline);
        return;
    }

    if (rq.called_ae_title != srv->ae_title) {
        const associate_rj rj{
            reject_result::rejected_permanent,
            static_cast<uint8_t>(reject_source::service_user),
            static_cast<uint8_t>(reject_reason_user::called_ae_not_recognized)};
        const auto bytes = pdu_encoder::encode_associate_rj(rj);
        (void)scp_write_all(tr, bytes.data(), bytes.size(), assoc_deadline);
        return;
    }

    if (srv->require_ae_cert_match) {
#ifdef PACS_WITH_TLS
        const bool ok_ae = tr.ssl && peer_cert_matches_ae(tr.ssl, rq.calling_ae_title);
#else
        const bool ok_ae = false;
#endif
        if (!ok_ae) {
            const associate_rj rj{
                reject_result::rejected_permanent,
                static_cast<uint8_t>(reject_source::service_user),
                static_cast<uint8_t>(reject_reason_user::calling_ae_not_recognized)};
            const auto bytes = pdu_encoder::encode_associate_rj(rj);
            (void)scp_write_all(tr, bytes.data(), bytes.size(), assoc_deadline);
            return;
        }
    }

    struct AcceptedPc {
        transfer_syntax ts;
        std::string abstract_syntax;
    };
    std::unordered_map<uint8_t, AcceptedPc> pc_map;
    std::array<bool, 256> seen_pcs{};
    associate_ac ac;
    ac.called_ae_title = rq.called_ae_title;
    ac.calling_ae_title = rq.calling_ae_title;
    ac.application_context = std::string(kDicomAppContextUid);
    ac.user_info.max_pdu_length = kDefaultMaxPduSize;
    ac.user_info.implementation_class_uid = std::string(kSalusImplUid);
    ac.user_info.implementation_version_name = std::string(kSalusImplVer);

    bool any_accepted = false;
    bool has_dup_pc = false;
    for (const auto& pc : rq.presentation_contexts) {
        const std::string norm_abs = trim_uid_str(pc.abstract_syntax);
        if (seen_pcs[pc.id]) has_dup_pc = true;
        const bool valid_pc_id =
            (pc.id != 0u) && ((pc.id & 1u) == 1u) && !seen_pcs[pc.id];
        seen_pcs[pc.id] = true;
        const bool sop_ok = (norm_abs == kDicomVerificationSop) ||
                            (srv->has_store && is_supported_storage_sop(norm_abs));
        bool has_exp = false;
        bool has_imp = false;
        for (const auto& ts_uid : pc.transfer_syntaxes) {
            if (ts_uid == kDicomTsExplicitLe) has_exp = true;
            else if (ts_uid == kDicomTsImplicitLe) has_imp = true;
        }
        if (!valid_pc_id) {
            ac.presentation_contexts.emplace_back(
                pc.id, presentation_context_result::user_rejection, std::string(kDicomTsExplicitLe));
        } else if (!sop_ok) {
            ac.presentation_contexts.emplace_back(
                pc.id, presentation_context_result::abstract_syntax_not_supported, std::string(kDicomTsExplicitLe));
        } else if (has_exp) {
            ac.presentation_contexts.emplace_back(
                pc.id, presentation_context_result::acceptance, std::string(kDicomTsExplicitLe));
            pc_map.emplace(pc.id, AcceptedPc{transfer_syntax::explicit_vr_little_endian, norm_abs});
            any_accepted = true;
        } else if (has_imp) {
            ac.presentation_contexts.emplace_back(
                pc.id, presentation_context_result::acceptance, std::string(kDicomTsImplicitLe));
            pc_map.emplace(pc.id, AcceptedPc{transfer_syntax::implicit_vr_little_endian, norm_abs});
            any_accepted = true;
        } else {
            ac.presentation_contexts.emplace_back(
                pc.id, presentation_context_result::transfer_syntaxes_not_supported, std::string(kDicomTsExplicitLe));
        }
    }

    if (has_dup_pc || !any_accepted) {
        const associate_rj rj{
            reject_result::rejected_permanent,
            static_cast<uint8_t>(reject_source::service_user),
            static_cast<uint8_t>(reject_reason_user::no_reason)};
        const auto bytes = pdu_encoder::encode_associate_rj(rj);
        (void)scp_write_all(tr, bytes.data(), bytes.size(), assoc_deadline);
        return;
    }

    const auto ac_bytes = pdu_encoder::encode_associate_ac(ac);
    if (!scp_write_all(tr, ac_bytes.data(), ac_bytes.size(), assoc_deadline)) return;

    const uint32_t peer_m = rq.user_info.max_pdu_length;
    uint32_t send_pdu_limit =
        (peer_m >= 16u && peer_m < kDefaultMaxPduSize)
            ? peer_m
            : kDefaultMaxPduSize;
    send_pdu_limit &= ~uint32_t{1u};

    detail::dimse_assembler assembler([&](uint8_t pc_id) -> std::optional<transfer_syntax> {
        const auto it = pc_map.find(pc_id);
        return (it != pc_map.end()) ? std::optional<transfer_syntax>(it->second.ts) : std::nullopt;
    });

    std::vector<uint8_t> raw_cmd_bytes;
    std::vector<uint8_t> raw_ds_bytes;
    int64_t rx_deadline = 0;

    while (!srv->is_stop_requested()) {
        if (!assembler.in_progress()) {
            rx_deadline = now_ms() + 15000LL;
        }
        const ReadPduStatus rx_st = scp_read_full_pdu(tr, raw_pdu, rx_deadline);
        if (rx_st != ReadPduStatus::Ok) {
            if (rx_st == ReadPduStatus::Oversized) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::invalid_pdu_parameter);
                (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
            }
            break;
        }
        if (raw_pdu[0] == 0x05u) {
            if (assembler.in_progress() || raw_pdu.size() != 10u ||
                raw_pdu[6] != 0u || raw_pdu[7] != 0u ||
                raw_pdu[8] != 0u || raw_pdu[9] != 0u) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
            } else {
                const auto rp = pdu_encoder::encode_release_rp();
                (void)scp_write_all(tr, rp.data(), rp.size(), rx_deadline);
            }
            break;
        }
        auto dec = pdu_decoder::decode(raw_pdu);
        if (dec.is_err()) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::unexpected_pdu);
            (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
            break;
        }
        auto& var = dec.value();

        if (std::holds_alternative<release_rq_pdu>(var)) {
            if (assembler.in_progress()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
            } else {
                const auto rp = pdu_encoder::encode_release_rp();
                (void)scp_write_all(tr, rp.data(), rp.size(), rx_deadline);
            }
            break;
        }
        if (std::holds_alternative<abort_pdu>(var)) {
            break;
        }
        if (!std::holds_alternative<p_data_tf_pdu>(var)) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::unexpected_pdu);
            (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
            break;
        }

        auto& pdata = std::get<p_data_tf_pdu>(var);
        if (pdata.pdvs.empty()) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::unexpected_pdu);
            (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
            break;
        }
        for (std::size_t idx = 0u; idx < pdata.pdvs.size(); ++idx) {
            auto& pdv = pdata.pdvs[idx];
            if (pc_map.find(pdv.context_id) == pc_map.end()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
                return;
            }
            {
                auto& dst_vec = pdv.is_command ? raw_cmd_bytes : raw_ds_bytes;
                if (pdv.data.size() > kMaxDimseBytes || dst_vec.size() > kMaxDimseBytes - pdv.data.size()) {
                    const auto ab = pdu_encoder::encode_abort(
                        abort_source::service_provider, abort_reason::unexpected_pdu);
                    (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
                    return;
                }
                try {
                    dst_vec.insert(dst_vec.end(), pdv.data.begin(), pdv.data.end());
                } catch (const std::bad_alloc&) {
                    const auto ab = pdu_encoder::encode_abort(
                        abort_source::service_provider, abort_reason::unexpected_pdu);
                    (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
                    return;
                }
            }
            auto msg_res = assembler.add(std::move(pdv));
            if (msg_res.is_err()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
                return;
            }
            if (!msg_res.value().has_value()) continue;
            if (idx + 1u != pdata.pdvs.size()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
                return;
            }
            struct RawClearGuard {
                std::vector<uint8_t>& cmd;
                std::vector<uint8_t>& ds;
                ~RawClearGuard() noexcept {
                    cmd.clear();
                    ds.clear();
                }
            } raw_clear{raw_cmd_bytes, raw_ds_bytes};

            const uint8_t rx_pc = msg_res.value()->first;
            auto& msg = msg_res.value()->second;
            const auto ts_it = pc_map.find(rx_pc);
            if (ts_it == pc_map.end()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), rx_deadline);
                return;
            }
            const transfer_syntax ts = ts_it->second.ts;
            const std::string& pc_abs = ts_it->second.abstract_syntax;

            const auto* cf_el = msg.command_set().get(dimse::tag_command_field);
            const auto* dst_el = msg.command_set().get(dimse::tag_command_data_set_type);
            if (!cf_el || cf_el->raw_data().size() != 2u || !dst_el || dst_el->raw_data().size() != 2u) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), now_ms() + 5000LL);
                return;
            }
            const auto* mid_el = msg.command_set().get(kcenon::pacs::core::dicom_tag{0x0000, 0x0110});
            const bool has_valid_mid = (mid_el && mid_el->raw_data().size() == 2u);
            RawDimseCheck cmd_chk = RawDimseCheck::Ok;
            try {
                cmd_chk = validate_raw_top_level_dimse_bytes(raw_cmd_bytes, false, true);
            } catch (const std::bad_alloc&) {
                cmd_chk = RawDimseCheck::Abort;
            }
            if (cmd_chk == RawDimseCheck::Abort) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), now_ms() + 5000LL);
                return;
            }
            const auto echo_ds_type =
                msg.command_set().get_numeric<uint16_t>(dimse::tag_command_data_set_type);
            if (msg.command() == dimse::command_field::c_echo_rq &&
                !msg.has_dataset() &&
                echo_ds_type &&
                *echo_ds_type == dimse::command_data_set_type_null) {
                if (!has_valid_mid) {
                    const auto ab = pdu_encoder::encode_abort(
                        abort_source::service_provider, abort_reason::unexpected_pdu);
                    (void)scp_write_all(tr, ab.data(), ab.size(), now_ms() + 5000LL);
                    return;
                }
                std::string norm_cls;
                const UidElemState cls_st = inspect_uid_element(
                    msg.command_set(), kcenon::pacs::core::dicom_tag{0x0000, 0x0002}, norm_cls);
                dimse::status_code echo_st = dimse::status_error_cannot_understand;
                try {
                    if (cmd_chk == RawDimseCheck::Ok &&
                        cls_st == UidElemState::ValidUi && is_valid_uid_str(norm_cls)) {
                        if (pc_abs != kDicomVerificationSop || norm_cls != kDicomVerificationSop) {
                            echo_st = dimse::status_refused_sop_class_not_supported;
                        } else {
                            echo_st = dimse::status_success;
                        }
                    }
                } catch (const std::bad_alloc&) {
                    echo_st = dimse::status_refused_out_of_resources;
                }
                const std::string& resp_cls =
                    (cls_st == UidElemState::ValidUi) ? norm_cls : msg.affected_sop_class_uid();
                auto rsp = dimse::make_c_echo_rsp(msg.message_id(), echo_st, resp_cls);
                auto rsp_pdus = detail::encode_dimse_pdus(rx_pc, rsp, ts, send_pdu_limit);
                if (rsp_pdus.is_ok()) {
                    (void)scp_write_all(tr, rsp_pdus.value().data(), rsp_pdus.value().size(), now_ms() + 10000LL);
                }
            } else if (msg.command() == dimse::command_field::c_store_rq && srv->has_store) {
                if (!has_valid_mid) {
                    const auto ab = pdu_encoder::encode_abort(
                        abort_source::service_provider, abort_reason::unexpected_pdu);
                    (void)scp_write_all(tr, ab.data(), ab.size(), now_ms() + 5000LL);
                    return;
                }
                const auto ds_type = msg.command_set().get_numeric<uint16_t>(dimse::tag_command_data_set_type);
                if (!ds_type || *ds_type == dimse::command_data_set_type_null) {
                    const auto ab = pdu_encoder::encode_abort(
                        abort_source::service_provider, abort_reason::unexpected_pdu);
                    (void)scp_write_all(tr, ab.data(), ab.size(), now_ms() + 5000LL);
                    return;
                }
                const auto* prio_el = msg.command_set().get(kcenon::pacs::core::dicom_tag{0x0000, 0x0700});
                const auto prio_val =
                    msg.command_set().get_numeric<uint16_t>(kcenon::pacs::core::dicom_tag{0x0000, 0x0700});
                const bool has_valid_prio =
                    (prio_el && prio_el->raw_data().size() == 2u && prio_val && *prio_val <= 2u);
                const std::string sop_cls = trim_uid_str(msg.affected_sop_class_uid());
                const std::string sop_inst = trim_uid_str(msg.affected_sop_instance_uid());
                dimse::status_code st = dimse::status_error_cannot_understand;
                try {
                    if (cmd_chk != RawDimseCheck::Ok || !has_valid_prio) {
                        st = dimse::status_error_cannot_understand;
                    } else if (is_valid_uid_str(sop_cls) && is_valid_uid_str(sop_inst)) {
                        if (sop_cls != pc_abs || !is_supported_storage_sop(sop_cls)) {
                            st = dimse::status_refused_sop_class_not_supported;
                        } else {
                            const RawDimseCheck ds_chk =
                                raw_ds_bytes.empty()
                                ? RawDimseCheck::Malformed
                                : (!msg.has_dataset() || msg.dataset().is_err())
                                      ? RawDimseCheck::Abort
                                      : validate_raw_top_level_dimse_bytes(
                                            raw_ds_bytes, ts == transfer_syntax::explicit_vr_little_endian, false);
                            if (ds_chk == RawDimseCheck::Abort) {
                                const auto ab = pdu_encoder::encode_abort(
                                    abort_source::service_provider, abort_reason::unexpected_pdu);
                                (void)scp_write_all(tr, ab.data(), ab.size(), now_ms() + 5000LL);
                                return;
                            } else if (ds_chk == RawDimseCheck::Full) {
                                st = dimse::status_refused_out_of_resources;
                            } else if (ds_chk == RawDimseCheck::DupUid) {
                                st = dimse::status_error_dataset_mismatch;
                            } else if (ds_chk == RawDimseCheck::DupTag || ds_chk == RawDimseCheck::Malformed) {
                                st = dimse::status_error_cannot_understand;
                            } else {
                                kcenon::pacs::core::dicom_dataset rx_ds = msg.dataset().value().get();
                                std::string ds_cls;
                                std::string ds_inst;
                                const UidElemState cls_st = inspect_uid_element(
                                    rx_ds, kcenon::pacs::core::dicom_tag{0x0008, 0x0016}, ds_cls);
                                const UidElemState inst_st = inspect_uid_element(
                                    rx_ds, kcenon::pacs::core::dicom_tag{0x0008, 0x0018}, ds_inst);
                                const bool cls_mismatch =
                                    (cls_st == UidElemState::Malformed) ||
                                    (cls_st == UidElemState::ValidUi && ds_cls != sop_cls);
                                const bool inst_mismatch =
                                    (inst_st == UidElemState::Malformed) ||
                                    (inst_st == UidElemState::ValidUi && ds_inst != sop_inst);
                                const std::size_t extra_uid_tags =
                                    ((cls_st == UidElemState::Missing) ? 1u : 0u) +
                                    ((inst_st == UidElemState::Missing) ? 1u : 0u);
                                if (cls_mismatch || inst_mismatch) {
                                    st = dimse::status_error_dataset_mismatch;
                                } else if (rx_ds.size() + extra_uid_tags > kMaxTagsPerDs) {
                                    st = dimse::status_refused_out_of_resources;
                                } else {
                                    if (cls_st == UidElemState::Missing || cls_st == UidElemState::EmptyUi) {
                                        rx_ds.set_string(kcenon::pacs::core::dicom_tag{0x0008, 0x0016}, vr_type::UI, sop_cls);
                                    }
                                    if (inst_st == UidElemState::Missing || inst_st == UidElemState::EmptyUi) {
                                        rx_ds.set_string(kcenon::pacs::core::dicom_tag{0x0008, 0x0018}, vr_type::UI, sop_inst);
                                    }
                                    if (inspect_uid_element(rx_ds, kcenon::pacs::core::dicom_tag{0x0008, 0x0016}, ds_cls) != UidElemState::ValidUi ||
                                        ds_cls != sop_cls ||
                                        inspect_uid_element(rx_ds, kcenon::pacs::core::dicom_tag{0x0008, 0x0018}, ds_inst) != UidElemState::ValidUi ||
                                        ds_inst != sop_inst) {
                                        st = dimse::status_refused_out_of_resources;
                                    } else {
                                        const std::string out_path = srv->store_dir + "/" + sop_inst + ".dcm";
                                        bool conflict = false;
                                        if (write_dataset_part10_to_path(rx_ds, out_path, ts.uid(), false, &conflict) == SALUS_PACS_OK) {
                                            std::lock_guard<std::mutex> lock(srv->mu);
                                            srv->received_count += 1;
                                            st = dimse::status_success;
                                        } else if (conflict) {
                                            st = dimse::status_error_unable_to_process;
                                        } else {
                                            st = dimse::status_refused_out_of_resources;
                                        }
                                    }
                                }
                            }
                        }
                    }
                } catch (const std::bad_alloc&) {
                    st = dimse::status_refused_out_of_resources;
                }
                auto rsp = dimse::make_c_store_rsp(msg.message_id(), sop_cls, sop_inst, st);
                auto rsp_pdus = detail::encode_dimse_pdus(rx_pc, rsp, ts, send_pdu_limit);
                if (rsp_pdus.is_ok()) {
                    (void)scp_write_all(tr, rsp_pdus.value().data(), rsp_pdus.value().size(), now_ms() + 10000LL);
                }
            } else {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), now_ms() + 5000LL);
                return;
            }
        }
    }
}

void scp_accept_loop(std::shared_ptr<DimseServerSlot> srv) {
    while (!srv->is_stop_requested()) {
        struct pollfd pfds[2]{};
        pfds[0].fd = srv->listen_fd;
        pfds[0].events = POLLIN;
        pfds[1].fd = srv->wake_pipe[0];
        pfds[1].events = POLLIN;
        const int rc = ::poll(pfds, 2, 200);
        if (rc <= 0) continue;
        if ((pfds[1].revents & POLLIN) != 0) break;
        if ((pfds[0].revents & POLLIN) != 0) {
            const int cfd = ::accept(srv->listen_fd, nullptr, nullptr);
            if (cfd < 0) continue;
            {
                std::lock_guard<std::mutex> lock(srv->mu);
                if (srv->stop_requested || srv->active_conns >= SALUS_PACS_MAX_SCP_CONCURRENCY) {
                    ::close(cfd);
                    continue;
                }
                srv->active_conns += 1;
            }
            try {
                std::thread([srv, cfd]() noexcept {
                    try {
                        scp_handle_connection(srv, cfd);
                    } catch (...) {
                    }
                    {
                        std::lock_guard<std::mutex> lock(srv->mu);
                        srv->active_conns -= 1;
                    }
                    srv->conn_cv.notify_all();
                }).detach();
            } catch (...) {
                {
                    std::lock_guard<std::mutex> lock(srv->mu);
                    srv->active_conns -= 1;
                }
                srv->conn_cv.notify_all();
                ::close(cfd);
            }
        }
    }
}

int32_t start_scp_common(const char* bind_host, const char* ae_title, int32_t port, const char* store_dir,
                         bool use_tls, bool require_ae_cert_match,
                         const char* cert_pem, const char* key_pem, const char* ca_pem) {
    if (g_pacs_server_registry_destroyed.load(std::memory_order_acquire)) {
        return SALUS_PACS_ERR_IO;
    }
    std::string bare_host;
    if (!parse_bind_host(bind_host, bare_host) ||
        !is_valid_ae(ae_title) || port < 0 || port > 65535) {
        return SALUS_PACS_ERR_INVALID;
    }
    const bool has_store = (store_dir && store_dir[0] != '\0');
    if (has_store) {
        struct stat st{};
        if (std::strlen(store_dir) >= 1024u || ::stat(store_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
            return SALUS_PACS_ERR_INVALID;
        }
    }
    if (require_ae_cert_match && (!use_tls || !ca_pem || !*ca_pem)) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (use_tls) {
#ifndef PACS_WITH_TLS
        (void)cert_pem; (void)key_pem; (void)ca_pem;
        return SALUS_PACS_ERR_IO;
#else
        if (!cert_pem || !*cert_pem || !key_pem || !*key_pem) return SALUS_PACS_ERR_INVALID;
#endif
    }

    try {
        auto srv = std::make_shared<DimseServerSlot>();
        srv->ae_title = ae_title;
        if (has_store) srv->store_dir = store_dir;
        srv->has_store = has_store;
        srv->tls_enabled = use_tls;
        srv->require_ae_cert_match = require_ae_cert_match;

#ifdef PACS_WITH_TLS
        if (use_tls) {
            srv->tls_ctx = SSL_CTX_new(TLS_server_method());
            if (!srv->tls_ctx) return SALUS_PACS_ERR_IO;
            if (SSL_CTX_set_min_proto_version(srv->tls_ctx, TLS1_3_VERSION) != 1 ||
                SSL_CTX_use_certificate_chain_file(srv->tls_ctx, cert_pem) != 1 ||
                SSL_CTX_use_PrivateKey_file(srv->tls_ctx, key_pem, SSL_FILETYPE_PEM) != 1 ||
                SSL_CTX_check_private_key(srv->tls_ctx) != 1) {
                return SALUS_PACS_ERR_INVALID;
            }
            if (ca_pem && *ca_pem) {
                if (SSL_CTX_load_verify_locations(srv->tls_ctx, ca_pem, nullptr) != 1) {
                    return SALUS_PACS_ERR_INVALID;
                }
                SSL_CTX_set_verify(srv->tls_ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
            }
        }
#endif

        ensure_sigpipe_ignored();
        char port_str[16];
        std::snprintf(port_str, sizeof(port_str), "%d", port);
        struct addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        hints.ai_flags = AI_PASSIVE;
        struct addrinfo* res = nullptr;
        if (::getaddrinfo(bare_host.c_str(), port_str, &hints, &res) != 0 || !res) {
            return SALUS_PACS_ERR_IO;
        }
        int lfd = -1;
        for (struct addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
            const int sfd = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (sfd < 0) continue;
            const int yes = 1;
            (void)::setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
            if (::bind(sfd, rp->ai_addr, rp->ai_addrlen) == 0 && ::listen(sfd, 32) == 0) {
                lfd = sfd;
                break;
            }
            ::close(sfd);
        }
        ::freeaddrinfo(res);
        if (lfd < 0) return SALUS_PACS_ERR_IO;
        srv->listen_fd = lfd;

        struct sockaddr_storage bound_addr{};
        socklen_t alen = sizeof(bound_addr);
        if (::getsockname(lfd, reinterpret_cast<struct sockaddr*>(&bound_addr), &alen) != 0) {
            return SALUS_PACS_ERR_IO;
        }
        if (bound_addr.ss_family == AF_INET) {
            srv->port = static_cast<int32_t>(ntohs(reinterpret_cast<const struct sockaddr_in*>(&bound_addr)->sin_port));
        } else if (bound_addr.ss_family == AF_INET6) {
            srv->port = static_cast<int32_t>(ntohs(reinterpret_cast<const struct sockaddr_in6*>(&bound_addr)->sin6_port));
        } else {
            return SALUS_PACS_ERR_IO;
        }

        if (::pipe(srv->wake_pipe) != 0) return SALUS_PACS_ERR_IO;

        int32_t handle = SALUS_PACS_ERR_FULL;
        if (g_pacs_server_registry_destroyed.load(std::memory_order_acquire)) {
            srv->stop_and_join();
            return SALUS_PACS_ERR_IO;
        }
        {
            auto& reg = server_registry();
            std::lock_guard<std::mutex> lock(reg.mu);
            handle = reg.table.alloc_locked(std::shared_ptr<DimseServerSlot>(srv), SALUS_PACS_ERR_FULL);
        }
        if (handle <= 0) {
            srv->stop_and_join();
            return SALUS_PACS_ERR_FULL;
        }

        try {
            srv->worker = std::thread([srv]() { scp_accept_loop(srv); });
        } catch (...) {
            if (!g_pacs_server_registry_destroyed.load(std::memory_order_acquire)) {
                auto& reg = server_registry();
                std::lock_guard<std::mutex> lock(reg.mu);
                std::shared_ptr<DimseServerSlot> dropped;
                (void)reg.table.take_locked(handle, dropped);
            }
            srv->stop_and_join();
            return SALUS_PACS_ERR_IO;
        }
        static std::once_flag s_scp_atexit_once;
        std::call_once(s_scp_atexit_once, []() noexcept {
            (void)std::atexit(stop_all_servers_atexit);
        });
        return handle;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t scu_connect_transport(const char* host,
                                const char* calling_ae,
                                const char* called_ae,
                                int32_t port,
                                bool use_tls,
                                const char* ca_pem,
                                const char* client_cert_pem,
                                const char* client_key_pem,
                                int64_t deadline_ms,
                                ScpConnTransport& out_tr) {
    std::string bare_host;
    if (!host || !*host || !parse_bind_host(host, bare_host) ||
        !is_valid_ae(calling_ae) || !is_valid_ae(called_ae) ||
        port <= 0 || port > 65535) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (use_tls) {
#ifndef PACS_WITH_TLS
        (void)ca_pem; (void)client_cert_pem; (void)client_key_pem;
        return SALUS_PACS_ERR_IO;
#else
        if (!ca_pem || !*ca_pem) return SALUS_PACS_ERR_INVALID;
        const bool has_cert = (client_cert_pem && *client_cert_pem);
        const bool has_key = (client_key_pem && *client_key_pem);
        if (has_cert != has_key) return SALUS_PACS_ERR_INVALID;
#endif
    }

    ensure_sigpipe_ignored();
    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%d", port);
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    struct addrinfo* res = nullptr;
    if (::getaddrinfo(bare_host.c_str(), port_str, &hints, &res) != 0 || !res) {
        return SALUS_PACS_ERR_IO;
    }
    int fd = -1;
    for (struct addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
        const int sfd = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sfd < 0) continue;
        if (!set_nonblocking_and_nosigpipe(sfd)) {
            ::close(sfd);
            continue;
        }
        const int crc = ::connect(sfd, rp->ai_addr, rp->ai_addrlen);
        if (crc == 0) {
            fd = sfd;
            break;
        }
        if (errno == EINPROGRESS) {
            if (wait_fd_rw(sfd, true, deadline_ms)) {
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (::getsockopt(sfd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) {
                    fd = sfd;
                    break;
                }
            }
        }
        ::close(sfd);
    }
    ::freeaddrinfo(res);
    if (fd < 0) return SALUS_PACS_ERR_IO;
    out_tr.fd = fd;

#ifdef PACS_WITH_TLS
    if (use_tls) {
        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) return SALUS_PACS_ERR_IO;
        out_tr.ctx = ctx;
        if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1 ||
            SSL_CTX_load_verify_locations(ctx, ca_pem, nullptr) != 1) {
            return SALUS_PACS_ERR_INVALID;
        }
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        if (client_cert_pem && *client_cert_pem) {
            if (SSL_CTX_use_certificate_chain_file(ctx, client_cert_pem) != 1 ||
                SSL_CTX_use_PrivateKey_file(ctx, client_key_pem, SSL_FILETYPE_PEM) != 1 ||
                SSL_CTX_check_private_key(ctx) != 1) {
                return SALUS_PACS_ERR_INVALID;
            }
        }
        SSL* ssl = SSL_new(ctx);
        if (!ssl || SSL_set_fd(ssl, fd) != 1) {
            if (ssl) SSL_free(ssl);
            return SALUS_PACS_ERR_IO;
        }
        out_tr.ssl = ssl;
        struct in_addr ip4{};
        struct in6_addr ip6{};
        const bool is_ip =
            (::inet_pton(AF_INET, bare_host.c_str(), &ip4) == 1 ||
             ::inet_pton(AF_INET6, bare_host.c_str(), &ip6) == 1);
        if (!is_ip) (void)SSL_set_tlsext_host_name(ssl, bare_host.c_str());
        const int id_ok = is_ip
            ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), bare_host.c_str())
            : X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), bare_host.c_str(), 0);
        if (id_ok != 1) return SALUS_PACS_ERR_INVALID;
        for (;;) {
            if (now_ms() >= deadline_ms) return SALUS_PACS_ERR_IO;
            ERR_clear_error();
            const int rc = SSL_connect(ssl);
            if (rc == 1) break;
            const int err = SSL_get_error(ssl, rc);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (!wait_fd_rw(fd, err == SSL_ERROR_WANT_WRITE, deadline_ms)) return SALUS_PACS_ERR_IO;
                continue;
            }
            return SALUS_PACS_ERR_IO;
        }
    }
#endif
    return SALUS_PACS_OK;
}

bool validate_raw_assoc_ac_pc(std::span<const uint8_t> raw_pdu,
                               uint8_t expected_pc,
                               std::string& out_ts) {
    out_ts.clear();
    if (raw_pdu.size() < 74u || raw_pdu[0] != 0x02u) return false;
    const uint32_t pdu_len = (static_cast<uint32_t>(raw_pdu[2]) << 24) |
                             (static_cast<uint32_t>(raw_pdu[3]) << 16) |
                             (static_cast<uint32_t>(raw_pdu[4]) << 8) |
                             static_cast<uint32_t>(raw_pdu[5]);
    if (6u + static_cast<std::size_t>(pdu_len) != raw_pdu.size()) return false;
    if (raw_pdu[6] != 0x00u || raw_pdu[7] != 0x01u) return false;

    std::size_t pos = 74u;
    std::size_t app_ctx_count = 0u;
    std::size_t total_pc_count = 0u;
    std::size_t expected_pc_count = 0u;
    std::size_t max_pdu_count = 0u;
    bool accepted = false;
    while (pos + 4u <= raw_pdu.size()) {
        const uint8_t itype = raw_pdu[pos];
        const uint16_t ilen = static_cast<uint16_t>(
            (static_cast<uint16_t>(raw_pdu[pos + 2u]) << 8) | raw_pdu[pos + 3u]);
        pos += 4u;
        if (static_cast<std::size_t>(ilen) > raw_pdu.size() - pos) return false;
        const std::span<const uint8_t> item = raw_pdu.subspan(pos, ilen);
        if (itype == 0x10u) {
            ++app_ctx_count;
            if (app_ctx_count != 1u || !check_assoc_uid_bytes(item)) return false;
            std::size_t alen = item.size();
            while (alen > 0u &&
                   (item[alen - 1u] == static_cast<uint8_t>(' ') || item[alen - 1u] == 0u)) {
                --alen;
            }
            if (std::string_view(reinterpret_cast<const char*>(item.data()), alen) !=
                kDicomAppContextUid) {
                return false;
            }
        } else if (itype == 0x50u) {
            std::size_t spos = 0u;
            while (spos + 4u <= static_cast<std::size_t>(ilen)) {
                const uint8_t stype = item[spos];
                const uint16_t slen = static_cast<uint16_t>(
                    (static_cast<uint16_t>(item[spos + 2u]) << 8) | item[spos + 3u]);
                spos += 4u;
                if (static_cast<std::size_t>(slen) > static_cast<std::size_t>(ilen) - spos) {
                    return false;
                }
                if (stype == 0x51u) {
                    ++max_pdu_count;
                    if (max_pdu_count != 1u || slen != 4u) return false;
                    const uint32_t max_pdu =
                        (static_cast<uint32_t>(item[spos]) << 24) |
                        (static_cast<uint32_t>(item[spos + 1u]) << 16) |
                        (static_cast<uint32_t>(item[spos + 2u]) << 8) |
                        static_cast<uint32_t>(item[spos + 3u]);
                    if (max_pdu > 0u && max_pdu < 16u) return false;
                }
                spos += slen;
            }
            if (spos != static_cast<std::size_t>(ilen)) return false;
        } else if (itype == 0x21u) {
            if (ilen < 4u) return false;
            ++total_pc_count;
            const uint8_t pc_id = item[0];
            const uint8_t result = item[2];
            if (pc_id != expected_pc) return false;
            ++expected_pc_count;
            std::size_t spos = 4u;
            std::size_t ts_count = 0u;
            bool ts_valid = true;
            std::string item_ts;
            while (spos + 4u <= static_cast<std::size_t>(ilen)) {
                const uint8_t stype = item[spos];
                const uint16_t slen = static_cast<uint16_t>(
                    (static_cast<uint16_t>(item[spos + 2u]) << 8) | item[spos + 3u]);
                spos += 4u;
                if (static_cast<std::size_t>(slen) > static_cast<std::size_t>(ilen) - spos) {
                    return false;
                }
                if (pc_id == expected_pc && result == 0u && stype == 0x40u) {
                    ++ts_count;
                    if (ts_count != 1u || slen == 0u || slen > 64u) {
                        ts_valid = false;
                    } else {
                        std::size_t tlen = slen;
                        while (tlen > 0u &&
                               (item[spos + tlen - 1u] == static_cast<uint8_t>(' ') ||
                                item[spos + tlen - 1u] == 0u)) {
                            --tlen;
                        }
                        if (tlen == 0u) {
                            ts_valid = false;
                        } else {
                            for (std::size_t k = 0u; k < tlen; ++k) {
                                if (item[spos + k] == 0u) {
                                    ts_valid = false;
                                    break;
                                }
                            }
                            if (ts_valid) {
                                item_ts.assign(
                                    reinterpret_cast<const char*>(item.data() + spos), tlen);
                                if (!is_valid_uid_str(item_ts)) ts_valid = false;
                            }
                        }
                    }
                }
                spos += slen;
            }
            if (spos != static_cast<std::size_t>(ilen)) return false;
            if (pc_id == expected_pc && result == 0u) {
                if (ts_count != 1u || !ts_valid ||
                    (item_ts != kDicomTsExplicitLe && item_ts != kDicomTsImplicitLe)) {
                    return false;
                }
                out_ts = std::move(item_ts);
                accepted = true;
            }
        }
        pos += ilen;
    }
    return pos == raw_pdu.size() && app_ctx_count == 1u &&
           total_pc_count == 1u && expected_pc_count == 1u && accepted;
}

int32_t scu_exchange_dimse(const char* host,
                           int32_t port,
                           const char* calling_ae,
                           const char* called_ae,
                           const std::string& abstract_syntax,
                           const std::string& expected_sop_inst,
                           kcenon::pacs::network::dimse::command_field expected_rsp_cf,
                           const kcenon::pacs::network::dimse::dimse_message& rq_msg,
                           bool use_tls,
                           const char* ca_pem,
                           const char* client_cert_pem,
                           const char* client_key_pem,
                           int32_t timeout_ms) {
    using namespace kcenon::pacs::encoding;
    using namespace kcenon::pacs::network;
    if (timeout_ms <= 0) return SALUS_PACS_ERR_INVALID;
    const int64_t deadline = now_ms() + static_cast<int64_t>(timeout_ms);

    ScpConnTransport tr;
    const int32_t conn_rc = scu_connect_transport(
        host, calling_ae, called_ae, port,
        use_tls, ca_pem, client_cert_pem, client_key_pem, deadline, tr);
    if (conn_rc != SALUS_PACS_OK) return conn_rc;

    associate_rq rq_pdu;
    rq_pdu.calling_ae_title = calling_ae;
    rq_pdu.called_ae_title = called_ae;
    rq_pdu.application_context = std::string(kDicomAppContextUid);
    rq_pdu.presentation_contexts.emplace_back(
        uint8_t{1},
        abstract_syntax,
        std::vector<std::string>{std::string(kDicomTsExplicitLe), std::string(kDicomTsImplicitLe)});
    rq_pdu.user_info.max_pdu_length = kDefaultMaxPduSize;
    rq_pdu.user_info.implementation_class_uid = std::string(kSalusImplUid);
    rq_pdu.user_info.implementation_version_name = std::string(kSalusImplVer);

    const auto rq_bytes = pdu_encoder::encode_associate_rq(rq_pdu);
    if (!scp_write_all(tr, rq_bytes.data(), rq_bytes.size(), deadline)) return SALUS_PACS_ERR_IO;

    std::vector<uint8_t> raw_pdu;
    const ReadPduStatus ac_st = scp_read_full_pdu(tr, raw_pdu, deadline);
    if (ac_st != ReadPduStatus::Ok) {
        if (ac_st == ReadPduStatus::Oversized) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::invalid_pdu_parameter);
            (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
        }
        return SALUS_PACS_ERR_IO;
    }
    std::string raw_ts;
    if (!validate_raw_assoc_ac_pc(raw_pdu, 1u, raw_ts)) return SALUS_PACS_ERR_IO;
    auto dec_ac = pdu_decoder::decode(raw_pdu);
    if (dec_ac.is_err() || !std::holds_alternative<associate_ac>(dec_ac.value())) {
        return SALUS_PACS_ERR_IO;
    }
    const auto& ac = std::get<associate_ac>(dec_ac.value());
    std::optional<transfer_syntax> accepted_ts;
    std::size_t pc1_count = 0u;
    for (const auto& pc : ac.presentation_contexts) {
        if (pc.id == 1u) {
            ++pc1_count;
            if (pc.result == presentation_context_result::acceptance && pc.transfer_syntax == raw_ts) {
                if (pc.transfer_syntax == kDicomTsExplicitLe) {
                    accepted_ts = transfer_syntax::explicit_vr_little_endian;
                } else if (pc.transfer_syntax == kDicomTsImplicitLe) {
                    accepted_ts = transfer_syntax::implicit_vr_little_endian;
                }
            }
        }
    }
    if (ac.presentation_contexts.size() != 1u || pc1_count != 1u || !accepted_ts.has_value()) {
        return SALUS_PACS_ERR_IO;
    }

    uint32_t send_pdu_limit =
        (ac.user_info.max_pdu_length >= 16u && ac.user_info.max_pdu_length < kDefaultMaxPduSize)
            ? ac.user_info.max_pdu_length
            : kDefaultMaxPduSize;
    send_pdu_limit &= ~uint32_t{1u};
    auto tx_pdus = detail::encode_dimse_pdus(uint8_t{1}, rq_msg, *accepted_ts, send_pdu_limit);
    if (tx_pdus.is_err() ||
        !scp_write_all(tr, tx_pdus.value().data(), tx_pdus.value().size(), deadline)) {
        return SALUS_PACS_ERR_IO;
    }

    detail::dimse_assembler assembler([&](uint8_t pc_id) -> std::optional<transfer_syntax> {
        return (pc_id == 1u) ? accepted_ts : std::nullopt;
    });
    std::vector<uint8_t> raw_cmd_bytes;

    for (;;) {
        const ReadPduStatus rx_st = scp_read_full_pdu(tr, raw_pdu, deadline);
        if (rx_st != ReadPduStatus::Ok) {
            if (rx_st == ReadPduStatus::Oversized) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::invalid_pdu_parameter);
                (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
            }
            return SALUS_PACS_ERR_IO;
        }
        auto dec = pdu_decoder::decode(raw_pdu);
        if (dec.is_err()) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::unexpected_pdu);
            (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
            return SALUS_PACS_ERR_IO;
        }
        auto& var = dec.value();
        if (std::holds_alternative<abort_pdu>(var)) return SALUS_PACS_ERR_IO;
        if (!std::holds_alternative<p_data_tf_pdu>(var)) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::unexpected_pdu);
            (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
            return SALUS_PACS_ERR_IO;
        }
        auto& pdata = std::get<p_data_tf_pdu>(var);
        if (pdata.pdvs.empty()) {
            const auto ab = pdu_encoder::encode_abort(
                abort_source::service_provider, abort_reason::unexpected_pdu);
            (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
            return SALUS_PACS_ERR_IO;
        }
        for (std::size_t idx = 0u; idx < pdata.pdvs.size(); ++idx) {
            auto& pdv = pdata.pdvs[idx];
            if (pdv.context_id != 1u || !pdv.is_command ||
                pdv.data.size() > detail::max_command_set_length ||
                raw_cmd_bytes.size() > detail::max_command_set_length - pdv.data.size()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
                return SALUS_PACS_ERR_IO;
            }
            raw_cmd_bytes.insert(raw_cmd_bytes.end(), pdv.data.begin(), pdv.data.end());
            auto msg_res = assembler.add(std::move(pdv));
            if (msg_res.is_err()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
                return SALUS_PACS_ERR_IO;
            }
            if (!msg_res.value().has_value()) continue;
            if (idx + 1u != pdata.pdvs.size()) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
                return SALUS_PACS_ERR_IO;
            }

            const uint8_t rx_pc = msg_res.value()->first;
            const auto& msg = msg_res.value()->second;
            if (rx_pc != 1u || msg.has_dataset() ||
                validate_raw_top_level_dimse_bytes(raw_cmd_bytes, false, true) != RawDimseCheck::Ok) {
                const auto ab = pdu_encoder::encode_abort(
                    abort_source::service_provider, abort_reason::unexpected_pdu);
                (void)scp_write_all(tr, ab.data(), ab.size(), deadline);
                return SALUS_PACS_ERR_IO;
            }
            const auto& cs = msg.command_set();
            const auto* cf_el = cs.get(dimse::tag_command_field);
            const auto* mid_el = cs.get(kcenon::pacs::core::dicom_tag{0x0000, 0x0120});
            const auto* dst_el = cs.get(dimse::tag_command_data_set_type);
            const auto* st_el = cs.get(kcenon::pacs::core::dicom_tag{0x0000, 0x0900});
            bool ok = (cf_el && cf_el->raw_data().size() == 2u &&
                       mid_el && mid_el->raw_data().size() == 2u &&
                       dst_el && dst_el->raw_data().size() == 2u &&
                       st_el && st_el->raw_data().size() == 2u &&
                       msg.command() == expected_rsp_cf &&
                       msg.message_id_responded_to() == rq_msg.message_id() &&
                       msg.status() == dimse::status_success);
            if (ok) {
                std::string rsp_uid;
                if (cs.get(kcenon::pacs::core::dicom_tag{0x0000, 0x0002})) {
                    if (inspect_uid_element(cs, kcenon::pacs::core::dicom_tag{0x0000, 0x0002}, rsp_uid) != UidElemState::ValidUi ||
                        rsp_uid != abstract_syntax) {
                        ok = false;
                    }
                }
                if (ok && !expected_sop_inst.empty() && cs.get(kcenon::pacs::core::dicom_tag{0x0000, 0x1000})) {
                    if (inspect_uid_element(cs, kcenon::pacs::core::dicom_tag{0x0000, 0x1000}, rsp_uid) != UidElemState::ValidUi ||
                        rsp_uid != expected_sop_inst) {
                        ok = false;
                    }
                }
            }
            const auto rel_rq = pdu_encoder::encode_release_rq();
            if (scp_write_all(tr, rel_rq.data(), rel_rq.size(), deadline)) {
                (void)scp_read_full_pdu(tr, raw_pdu, deadline);
            }
            return ok ? SALUS_PACS_OK : SALUS_PACS_ERR_IO;
        }
    }
}

int32_t scu_c_echo_impl(const char* host, int32_t port,
                        const char* calling_ae, const char* called_ae,
                        bool use_tls, const char* ca_pem,
                        const char* client_cert_pem, const char* client_key_pem,
                        int32_t timeout_ms) {
    if (!host || !*host || !is_valid_ae(calling_ae) || !is_valid_ae(called_ae) ||
        port <= 0 || port > 65535 || timeout_ms <= 0) {
        return SALUS_PACS_ERR_INVALID;
    }
    try {
        using namespace kcenon::pacs::network;
        auto rq = dimse::make_c_echo_rq(1, kDicomVerificationSop);
        return scu_exchange_dimse(
            host, port, calling_ae, called_ae,
            std::string(kDicomVerificationSop), std::string{},
            dimse::command_field::c_echo_rsp, rq,
            use_tls, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t scu_c_store_impl(const char* host, int32_t port,
                         const char* calling_ae, const char* called_ae,
                         int32_t dataset_handle,
                         bool use_tls, const char* ca_pem,
                         const char* client_cert_pem, const char* client_key_pem,
                         int32_t timeout_ms) {
    if (!host || !*host || !is_valid_ae(calling_ae) || !is_valid_ae(called_ae) ||
        port <= 0 || port > 65535 || timeout_ms <= 0) {
        return SALUS_PACS_ERR_INVALID;
    }
    auto slot = lookup_slot(dataset_handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;

    try {
        using namespace kcenon::pacs::core;
        using namespace kcenon::pacs::network;

        std::string sop_class;
        std::string sop_inst;
        dicom_dataset tx_ds;
        {
            std::lock_guard<std::mutex> lock(slot->mu);
            sop_class = raw_string_trimmed(slot->ds, dicom_tag{0x0008, 0x0016});
            if (sop_class.empty()) sop_class = std::string(kDicomCtStorageSop);
            sop_inst = raw_string_trimmed(slot->ds, dicom_tag{0x0008, 0x0018});
            if (sop_inst.empty()) {
                std::array<uint8_t, 32> uid_key{};
                if (!get_uid_hmac_key(uid_key)) return SALUS_PACS_ERR_IO;
                char seed_buf[64];
                std::snprintf(seed_buf, sizeof(seed_buf), "%p:%llu",
                              static_cast<const void*>(&slot->ds),
                              static_cast<unsigned long long>(slot->uid_gen));
                sop_inst = hmac_remap_uid(uid_key, "cstore-default", seed_buf);
                salus_sha256_wipe(uid_key.data(), uid_key.size());
            }
            if (!is_valid_uid_str(sop_class) || !is_valid_uid_str(sop_inst)) {
                return SALUS_PACS_ERR_INVALID;
            }
            for (const auto& [t, el] : slot->ds) {
                if (t.group() == 0x0002u) continue;
                tx_ds.insert(el);
            }
            if (raw_string_trimmed(tx_ds, dicom_tag{0x0008, 0x0016}).empty()) {
                tx_ds.set_string(dicom_tag{0x0008, 0x0016},
                                 kcenon::pacs::encoding::vr_type::UI, sop_class);
            }
            if (raw_string_trimmed(tx_ds, dicom_tag{0x0008, 0x0018}).empty()) {
                tx_ds.set_string(dicom_tag{0x0008, 0x0018},
                                 kcenon::pacs::encoding::vr_type::UI, sop_inst);
            }
        }

        auto rq = dimse::make_c_store_rq(1, sop_class, sop_inst, dimse::priority_medium);
        rq.set_dataset(std::move(tx_ds));
        return scu_exchange_dimse(
            host, port, calling_ae, called_ae,
            sop_class, sop_inst,
            dimse::command_field::c_store_rsp, rq,
            use_tls, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

} // namespace

extern "C" {

const char* salus_rt_pacs_backend_name(void) {
    return "kcenon::pacs+pacs_bridge";
}

int32_t salus_rt_dicom_new(void) {
    if (g_pacs_registry_destroyed.load(std::memory_order_acquire)) return SALUS_PACS_ERR_IO;
    try {
        auto slot = std::make_shared<PacsSlot>();
        slot->uid_gen = g_next_pacs_uid_gen.fetch_add(1u, std::memory_order_relaxed);
        slot->ds.set_string(
            kcenon::pacs::core::dicom_tag{0x0008, 0x0005},
            kcenon::pacs::encoding::vr_type::CS,
            "ISO_IR 192");

        if (g_pacs_registry_destroyed.load(std::memory_order_acquire)) return SALUS_PACS_ERR_IO;
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return alloc_pacs_slot_locked(reg, std::move(slot));
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_set_tag(int32_t handle, const char* tag_hex, const char* vr, const char* value) {
    if (!tag_hex || !vr || !value) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    kcenon::pacs::encoding::vr_type vtype{};
    if (!parse_tag_hex(tag_hex, tag) || !parse_string_vr(vr, vtype)) {
        return SALUS_PACS_ERR_INVALID;
    }
    const std::size_t vlen = std::strlen(value);
    if (vlen > max_bytes_for_tag(tag)) return SALUS_PACS_ERR_INVALID;
    if (!salus_is_long_vr(vtype) && vlen > 65534u) return SALUS_PACS_ERR_INVALID;

    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!slot->ds.contains(tag) && slot->ds.size() >= kMaxTagsPerDs) return SALUS_PACS_ERR_FULL;
        slot->ds.set_string(tag, vtype, std::string_view(value, vlen));
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_INVALID;
    }
}

const char* salus_rt_dicom_get_tag(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return "";
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return "";
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem || !salus_is_string_vr(elem->vr())) return "";
        std::string val;
        if (decode_element_utf8(slot->ds, nullptr, *elem, val) != SALUS_PACS_OK) return "";
        static thread_local std::string tls_val;
        tls_val = std::move(val);
        return tls_val.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_dicom_tag_state(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_TAG_ABSENT;
        if (elem->is_sequence()) {
            return (elem->sequence_item_count() == 0u) ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
        }
        if (salus_is_string_vr(elem->vr())) {
            std::string utf8;
            const int32_t dec_rc = decode_element_utf8(slot->ds, nullptr, *elem, utf8);
            if (dec_rc != SALUS_PACS_OK) return dec_rc;
            return utf8.empty() ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
        }
        return elem->raw_data().empty() ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_get_tag_str_status(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_TAG_ABSENT;
        if (!salus_is_string_vr(elem->vr())) return SALUS_PACS_ERR_INVALID;
        std::string utf8;
        const int32_t dec_rc = decode_element_utf8(slot->ds, nullptr, *elem, utf8);
        if (dec_rc != SALUS_PACS_OK) return dec_rc;
        return utf8.empty() ? SALUS_TAG_EMPTY : SALUS_TAG_VALUE;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

const char* salus_rt_dicom_get_tag_vr(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return "";
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return "";
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return "";
        const std::string_view sv = kcenon::pacs::encoding::to_string(elem->vr());
        if (sv == "??") return "";
        static thread_local std::string tls_vr;
        tls_vr.assign(sv.data(), sv.size());
        return tls_vr.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_dicom_get_tag_len(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_PACS_ERR_NOT_FOUND;
        if (elem->is_sequence()) return 0;
        return static_cast<int32_t>(trimmed_raw_span(*elem).size());
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_set_tag_u16(int32_t handle, const char* tag_hex, int32_t value) {
    if (value < 0 || value > 65535) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    uint8_t b[2];
    write_u16_le(b, static_cast<uint16_t>(value));
    std::lock_guard<std::mutex> lock(slot->mu);
    return insert_binary_element_locked(slot->ds, tag, kcenon::pacs::encoding::vr_type::US, b);
}

int32_t salus_rt_dicom_set_tag_u32(int32_t handle, const char* tag_hex, int64_t value) {
    if (value < 0 || value > 4294967295LL) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    uint8_t b[4];
    write_u32_le(b, static_cast<uint32_t>(value));
    std::lock_guard<std::mutex> lock(slot->mu);
    return insert_binary_element_locked(slot->ds, tag, kcenon::pacs::encoding::vr_type::UL, b);
}

int32_t salus_rt_dicom_set_tag_i16(int32_t handle, const char* tag_hex, int32_t value) {
    if (value < -32768 || value > 32767) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    uint8_t b[2];
    write_u16_le(b, static_cast<uint16_t>(static_cast<int16_t>(value)));
    std::lock_guard<std::mutex> lock(slot->mu);
    return insert_binary_element_locked(slot->ds, tag, kcenon::pacs::encoding::vr_type::SS, b);
}

int32_t salus_rt_dicom_set_tag_i32(int32_t handle, const char* tag_hex, int32_t value) {
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    uint8_t b[4];
    write_u32_le(b, static_cast<uint32_t>(value));
    std::lock_guard<std::mutex> lock(slot->mu);
    return insert_binary_element_locked(slot->ds, tag, kcenon::pacs::encoding::vr_type::SL, b);
}

int32_t salus_rt_dicom_set_tag_f32(int32_t handle, const char* tag_hex, double value) {
    if (!std::isfinite(value)) return SALUS_PACS_ERR_INVALID;
    const float fv = static_cast<float>(value);
    if (!std::isfinite(fv)) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    uint32_t bits = 0;
    std::memcpy(&bits, &fv, 4u);
    uint8_t b[4];
    write_u32_le(b, bits);
    std::lock_guard<std::mutex> lock(slot->mu);
    return insert_binary_element_locked(slot->ds, tag, kcenon::pacs::encoding::vr_type::FL, b);
}

int32_t salus_rt_dicom_set_tag_f64(int32_t handle, const char* tag_hex, double value) {
    if (!std::isfinite(value)) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    uint64_t bits = 0;
    std::memcpy(&bits, &value, 8u);
    uint8_t b[8];
    write_u64_le(b, bits);
    std::lock_guard<std::mutex> lock(slot->mu);
    return insert_binary_element_locked(slot->ds, tag, kcenon::pacs::encoding::vr_type::FD, b);
}

int32_t salus_rt_dicom_set_tag_at(int32_t handle, const char* tag_hex, const char* target_tag_hex) {
    kcenon::pacs::core::dicom_tag tag{0, 0};
    kcenon::pacs::core::dicom_tag target{0, 0};
    if (!parse_tag_hex(tag_hex, tag) || !parse_tag_hex(target_tag_hex, target)) {
        return SALUS_PACS_ERR_INVALID;
    }
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    uint8_t b[4];
    write_u16_le(b, target.group());
    write_u16_le(b + 2, target.element());
    std::lock_guard<std::mutex> lock(slot->mu);
    return insert_binary_element_locked(slot->ds, tag, kcenon::pacs::encoding::vr_type::AT, b);
}

int32_t salus_rt_dicom_set_tag_bytes_hex(int32_t handle, const char* tag_hex,
                                         const char* vr, const char* hex_bytes) {
    if (!tag_hex || !vr || !hex_bytes) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    kcenon::pacs::encoding::vr_type vtype{};
    if (!parse_tag_hex(tag_hex, tag) || !parse_binary_vr(vr, vtype)) return SALUS_PACS_ERR_INVALID;
    const std::size_t hlen = std::strlen(hex_bytes);
    if ((hlen % 2u) != 0u) return SALUS_PACS_ERR_INVALID;
    const std::size_t nbytes = hlen / 2u;
    if (nbytes > max_bytes_for_tag(tag) || !valid_binary_len_for_vr(vtype, nbytes)) {
        return SALUS_PACS_ERR_INVALID;
    }
    try {
        std::vector<uint8_t> buf(nbytes);
        for (std::size_t i = 0; i < nbytes; ++i) {
            const int hi = hex_val(static_cast<unsigned char>(hex_bytes[i * 2u]));
            const int lo = hex_val(static_cast<unsigned char>(hex_bytes[i * 2u + 1u]));
            if (hi < 0 || lo < 0) return SALUS_PACS_ERR_INVALID;
            buf[i] = static_cast<uint8_t>((hi << 4) | lo);
        }
        auto slot = lookup_slot(handle);
        if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
        std::lock_guard<std::mutex> lock(slot->mu);
        return insert_binary_element_locked(slot->ds, tag, vtype, buf);
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_set_tag_bytes_from_file(int32_t handle, const char* tag_hex,
                                               const char* vr, const char* raw_path) {
    if (!tag_hex || !vr || !raw_path || !*raw_path) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    kcenon::pacs::encoding::vr_type vtype{};
    if (!parse_tag_hex(tag_hex, tag) || !parse_binary_vr(vr, vtype)) return SALUS_PACS_ERR_INVALID;

    struct stat st{};
    if (::stat(raw_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        return SALUS_PACS_ERR_IO;
    }
    const std::size_t fsize = static_cast<std::size_t>(st.st_size);
    if (fsize > max_bytes_for_tag(tag) || (!salus_is_long_vr(vtype) && fsize > 65534u)) {
        return SALUS_PACS_ERR_INVALID;
    }
    if (!valid_binary_len_for_vr(vtype, fsize)) return SALUS_PACS_ERR_INVALID;

    try {
        std::vector<uint8_t> buf(fsize);
        std::FILE* fp = std::fopen(raw_path, "rb");
        if (!fp) return SALUS_PACS_ERR_IO;
        std::size_t got = 0u;
        while (got < fsize) {
            const std::size_t n = std::fread(buf.data() + got, 1u, fsize - got, fp);
            if (n == 0u) {
                std::fclose(fp);
                return SALUS_PACS_ERR_IO;
            }
            got += n;
        }
        std::fclose(fp);
        auto slot = lookup_slot(handle);
        if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
        std::lock_guard<std::mutex> lock(slot->mu);
        return insert_binary_element_locked(slot->ds, tag, vtype, buf);
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_get_tag_u16(int32_t handle, const char* tag_hex) {
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    std::lock_guard<std::mutex> lock(slot->mu);
    const auto* elem = slot->ds.get(tag);
    if (!elem) return SALUS_PACS_ERR_NOT_FOUND;
    const auto sp = elem->raw_data();
    if (elem->vr() != kcenon::pacs::encoding::vr_type::US || sp.size() < 2u || (sp.size() % 2u) != 0u) {
        return SALUS_PACS_ERR_INVALID;
    }
    return static_cast<int32_t>(read_u16_le(sp.data()));
}

namespace {
thread_local int64_t g_tls_last_i64 = 0;
thread_local double g_tls_last_f64 = 0.0;
thread_local std::string g_tls_last_str;
} // namespace

int32_t salus_rt_dicom_fetch_tag_i64(int32_t handle, const char* tag_hex) {
    g_tls_last_i64 = 0;
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_PACS_ERR_NOT_FOUND;
        const auto sp = elem->raw_data();
        using kcenon::pacs::encoding::vr_type;
        if (elem->vr() == vr_type::US && sp.size() >= 2u && (sp.size() % 2u) == 0u) {
            g_tls_last_i64 = static_cast<int64_t>(read_u16_le(sp.data()));
            return SALUS_PACS_OK;
        }
        if (elem->vr() == vr_type::SS && sp.size() >= 2u && (sp.size() % 2u) == 0u) {
            g_tls_last_i64 = static_cast<int64_t>(static_cast<int16_t>(read_u16_le(sp.data())));
            return SALUS_PACS_OK;
        }
        if (elem->vr() == vr_type::UL && sp.size() >= 4u && (sp.size() % 4u) == 0u) {
            g_tls_last_i64 = static_cast<int64_t>(read_u32_le(sp.data()));
            return SALUS_PACS_OK;
        }
        if (elem->vr() == vr_type::SL && sp.size() >= 4u && (sp.size() % 4u) == 0u) {
            g_tls_last_i64 = static_cast<int64_t>(static_cast<int32_t>(read_u32_le(sp.data())));
            return SALUS_PACS_OK;
        }
        return SALUS_PACS_ERR_INVALID;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int64_t salus_rt_dicom_last_i64(void) {
    return g_tls_last_i64;
}

int64_t salus_rt_dicom_get_tag_i64(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_i64(handle, tag_hex) != SALUS_PACS_OK) return 0;
    return g_tls_last_i64;
}

int32_t salus_rt_dicom_fetch_tag_f64(int32_t handle, const char* tag_hex) {
    g_tls_last_f64 = 0.0;
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_PACS_ERR_NOT_FOUND;
        const auto sp = elem->raw_data();
        using kcenon::pacs::encoding::vr_type;
        if (elem->vr() == vr_type::FL && sp.size() >= 4u && (sp.size() % 4u) == 0u) {
            const uint32_t bits = read_u32_le(sp.data());
            float f = 0.0f;
            std::memcpy(&f, &bits, 4u);
            if (!std::isfinite(f)) return SALUS_PACS_ERR_INVALID;
            g_tls_last_f64 = static_cast<double>(f);
            return SALUS_PACS_OK;
        }
        if (elem->vr() == vr_type::FD && sp.size() >= 8u && (sp.size() % 8u) == 0u) {
            const uint64_t bits = read_u64_le(sp.data());
            double d = 0.0;
            std::memcpy(&d, &bits, 8u);
            if (!std::isfinite(d)) return SALUS_PACS_ERR_INVALID;
            g_tls_last_f64 = d;
            return SALUS_PACS_OK;
        }
        return SALUS_PACS_ERR_INVALID;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

double salus_rt_dicom_last_f64(void) {
    return g_tls_last_f64;
}

double salus_rt_dicom_get_tag_f64(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_f64(handle, tag_hex) != SALUS_PACS_OK) return 0.0;
    return g_tls_last_f64;
}

const char* salus_rt_dicom_last_str(void) {
    return g_tls_last_str.c_str();
}

int32_t salus_rt_dicom_fetch_tag_at(int32_t handle, const char* tag_hex) {
    g_tls_last_str.clear();
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_PACS_ERR_NOT_FOUND;
        const auto sp = elem->raw_data();
        if (elem->vr() != kcenon::pacs::encoding::vr_type::AT || sp.size() < 4u || (sp.size() % 4u) != 0u) {
            return SALUS_PACS_ERR_INVALID;
        }
        char buf[9];
        std::snprintf(buf, sizeof(buf), "%04X%04X",
                      static_cast<unsigned>(read_u16_le(sp.data())),
                      static_cast<unsigned>(read_u16_le(sp.data() + 2)));
        g_tls_last_str.assign(buf, 8u);
        return SALUS_PACS_OK;
    } catch (...) {
        g_tls_last_str.clear();
        return SALUS_PACS_ERR_IO;
    }
}

const char* salus_rt_dicom_get_tag_at(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_at(handle, tag_hex) != SALUS_PACS_OK) return "";
    return g_tls_last_str.c_str();
}

int32_t salus_rt_dicom_fetch_tag_bytes_hex(int32_t handle, const char* tag_hex) {
    g_tls_last_str.clear();
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_PACS_ERR_NOT_FOUND;
        if (elem->is_sequence()) return SALUS_PACS_ERR_INVALID;
        const auto sp = trimmed_raw_span(*elem);
        if (sp.size() > (1024u * 1024u)) return SALUS_PACS_ERR_INVALID;
        if (sp.empty()) return SALUS_PACS_OK;
        static constexpr char kHex[] = "0123456789abcdef";
        g_tls_last_str.resize(sp.size() * 2u);
        for (std::size_t i = 0; i < sp.size(); ++i) {
            const uint8_t b = sp[i];
            g_tls_last_str[i * 2u] = kHex[(b >> 4) & 0x0Fu];
            g_tls_last_str[i * 2u + 1u] = kHex[b & 0x0Fu];
        }
        return SALUS_PACS_OK;
    } catch (...) {
        g_tls_last_str.clear();
        return SALUS_PACS_ERR_IO;
    }
}

const char* salus_rt_dicom_get_tag_bytes_hex(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_bytes_hex(handle, tag_hex) != SALUS_PACS_OK) return "";
    return g_tls_last_str.c_str();
}

int32_t salus_rt_dicom_fetch_tag_sha256(int32_t handle, const char* tag_hex) {
    g_tls_last_str.clear();
    if (!tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* elem = slot->ds.get(tag);
        if (!elem) return SALUS_PACS_ERR_NOT_FOUND;
        if (elem->is_sequence()) return SALUS_PACS_ERR_INVALID;
        const auto sp = trimmed_raw_span(*elem);
        uint8_t digest[32];
        salus_sha256_oneshot(sp.data(), sp.size(), digest);
        char hex[65];
        salus_sha256_to_hex(digest, 32u, hex);
        g_tls_last_str.assign(hex, 64u);
        return SALUS_PACS_OK;
    } catch (...) {
        g_tls_last_str.clear();
        return SALUS_PACS_ERR_IO;
    }
}

const char* salus_rt_dicom_get_tag_sha256(int32_t handle, const char* tag_hex) {
    if (salus_rt_dicom_fetch_tag_sha256(handle, tag_hex) != SALUS_PACS_OK) return "";
    return g_tls_last_str.c_str();
}

int32_t salus_rt_dicom_seq_count(int32_t handle, const char* seq_tag_hex) {
    if (!seq_tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(seq_tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    std::lock_guard<std::mutex> lock(slot->mu);
    const auto* elem = slot->ds.get(tag);
    if (!elem) return 0;
    if (!elem->is_sequence()) return SALUS_PACS_ERR_INVALID;
    return static_cast<int32_t>(elem->sequence_item_count());
}

int32_t salus_rt_dicom_seq_add_item(int32_t handle, const char* seq_tag_hex) {
    if (!seq_tag_hex) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag tag{0, 0};
    if (!parse_tag_hex(seq_tag_hex, tag)) return SALUS_PACS_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* existing = slot->ds.get(tag);
        if (existing) {
            if (!existing->is_sequence()) return SALUS_PACS_ERR_INVALID;
        } else if (slot->ds.size() >= kMaxTagsPerDs) {
            return SALUS_PACS_ERR_FULL;
        }
        auto& items = slot->ds.get_or_create_sequence(tag);
        if (items.size() >= kMaxSqItems) return SALUS_PACS_ERR_FULL;
        items.emplace_back();
        return static_cast<int32_t>(items.size() - 1u);
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_seq_set_tag(int32_t handle, const char* seq_tag_hex, int32_t item_idx,
                                   const char* item_tag_hex, const char* vr, const char* value) {
    if (!seq_tag_hex || !item_tag_hex || !vr || !value || item_idx < 0) return SALUS_PACS_ERR_INVALID;
    kcenon::pacs::core::dicom_tag sq_tag{0, 0};
    kcenon::pacs::core::dicom_tag item_tag{0, 0};
    kcenon::pacs::encoding::vr_type vtype{};
    if (!parse_tag_hex(seq_tag_hex, sq_tag) ||
        !parse_tag_hex(item_tag_hex, item_tag) ||
        !parse_string_vr(vr, vtype)) {
        return SALUS_PACS_ERR_INVALID;
    }
    const std::size_t vlen = std::strlen(value);
    if (vlen > max_bytes_for_tag(item_tag)) return SALUS_PACS_ERR_INVALID;
    if (!salus_is_long_vr(vtype) && vlen > 65534u) return SALUS_PACS_ERR_INVALID;

    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        auto* items = slot->ds.get_sequence(sq_tag);
        if (!items || static_cast<std::size_t>(item_idx) >= items->size()) {
            return SALUS_PACS_ERR_NOT_FOUND;
        }
        auto& item_ds = (*items)[static_cast<std::size_t>(item_idx)];
        if (!item_ds.contains(item_tag) && item_ds.size() >= kMaxTagsPerDs) return SALUS_PACS_ERR_FULL;
        item_ds.set_string(item_tag, vtype, std::string_view(value, vlen));
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

const char* salus_rt_dicom_seq_get_tag(int32_t handle, const char* seq_tag_hex, int32_t item_idx,
                                       const char* item_tag_hex) {
    if (!seq_tag_hex || !item_tag_hex || item_idx < 0) return "";
    kcenon::pacs::core::dicom_tag sq_tag{0, 0};
    kcenon::pacs::core::dicom_tag item_tag{0, 0};
    if (!parse_tag_hex(seq_tag_hex, sq_tag) || !parse_tag_hex(item_tag_hex, item_tag)) return "";
    auto slot = lookup_slot(handle);
    if (!slot) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        const auto* items = slot->ds.get_sequence(sq_tag);
        if (!items || static_cast<std::size_t>(item_idx) >= items->size()) return "";
        const auto& item_ds = (*items)[static_cast<std::size_t>(item_idx)];
        const auto* elem = item_ds.get(item_tag);
        if (!elem || !salus_is_string_vr(elem->vr())) return "";
        std::string utf8;
        if (decode_element_utf8(slot->ds, &item_ds, *elem, utf8) != SALUS_PACS_OK) return "";
        static thread_local std::string tls_sq_val;
        tls_sq_val = std::move(utf8);
        return tls_sq_val.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_rt_dicom_write_part10_ts(int32_t handle, const char* path, const char* transfer_syntax_uid) {
    if (!path || !*path || !transfer_syntax_uid) return SALUS_PACS_ERR_INVALID;
    if (std::string_view(transfer_syntax_uid) != kDicomTsExplicitLe &&
        std::string_view(transfer_syntax_uid) != kDicomTsImplicitLe) {
        return SALUS_PACS_ERR_INVALID;
    }
    auto slot = lookup_slot(handle);
    if (!slot) return SALUS_PACS_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        return write_dataset_part10_to_path(slot->ds, path, transfer_syntax_uid);
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_write_part10(int32_t handle, const char* path) {
    return salus_rt_dicom_write_part10_ts(handle, path, "1.2.840.10008.1.2.1");
}

int32_t salus_rt_dicom_read_part10(const char* path) {
    if (g_pacs_registry_destroyed.load(std::memory_order_acquire)) return SALUS_PACS_ERR_IO;
    if (!path || !*path) return SALUS_PACS_ERR_INVALID;
    struct stat st{};
    if (::stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        return SALUS_PACS_ERR_IO;
    }
    const std::size_t fsize = static_cast<std::size_t>(st.st_size);
    if (fsize < 132u || fsize > (kMaxPixelValBytes + 4u * 1024u * 1024u)) {
        return SALUS_PACS_ERR_BAD_DICM;
    }
    try {
        std::vector<uint8_t> raw(fsize);
        std::FILE* fp = std::fopen(path, "rb");
        if (!fp) return SALUS_PACS_ERR_IO;
        std::size_t got = 0u;
        while (got < fsize) {
            const std::size_t n = std::fread(raw.data() + got, 1u, fsize - got, fp);
            if (n == 0u) {
                std::fclose(fp);
                return SALUS_PACS_ERR_BAD_DICM;
            }
            got += n;
        }
        std::fclose(fp);

        const int32_t strict_rc = validate_part10_strict(raw);
        if (strict_rc != SALUS_PACS_OK) return strict_rc;

        auto res = kcenon::pacs::core::dicom_file::from_bytes(raw);
        if (res.is_err()) return SALUS_PACS_ERR_BAD_DICM;

        auto slot = std::make_shared<PacsSlot>();
        slot->uid_gen = g_next_pacs_uid_gen.fetch_add(1u, std::memory_order_relaxed);
        slot->ds = res.value().dataset();

        if (g_pacs_registry_destroyed.load(std::memory_order_acquire)) return SALUS_PACS_ERR_IO;
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return alloc_pacs_slot_locked(reg, std::move(slot));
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

        const auto* burned_elem = slot->ds.get(dicom_tag{0x0028, 0x0301});
        if (!burned_elem || burned_elem->vr() != vr_type::CS ||
            !is_strict_no_cs(raw_string_trimmed(slot->ds, dicom_tag{0x0028, 0x0301}))) {
            return SALUS_PACS_ERR_INVALID;
        }
        std::array<uint8_t, 32> uid_key{};
        if (!get_uid_hmac_key(uid_key)) return SALUS_PACS_ERR_IO;

        kcenon::pacs::core::dicom_dataset clean;
        const int32_t rc = scrub_dataset_ps315(slot->ds, clean, false, 0, uid_key);
        salus_sha256_wipe(uid_key.data(), uid_key.size());
        if (rc != SALUS_PACS_OK) return rc;

        clean.set_string(dicom_tag{0x0012, 0x0062}, vr_type::CS, "YES");
        clean.set_string(dicom_tag{0x0012, 0x0063}, vr_type::LO, "PS3.15-Basic-Profile");
        slot->ds = std::move(clean);
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_free(int32_t handle) {
    if (g_pacs_registry_destroyed.load(std::memory_order_acquire)) return SALUS_PACS_ERR_NOT_FOUND;
    std::shared_ptr<PacsSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_PACS_ERR_NOT_FOUND;
    }
    return SALUS_PACS_OK;
}

int32_t salus_rt_bridge_hl7_orm_to_mwl(const char* hl7_orm, int32_t dst_dicom_handle) {
    if (!hl7_orm) return SALUS_PACS_ERR_INVALID;
    return hl7_orm_to_mwl_impl(std::string_view(hl7_orm), dst_dicom_handle, false);
}

int32_t salus_rt_bridge_hl7_orm_hex_to_mwl(const char* hl7_orm_hex, int32_t dst_dicom_handle) {
    if (!hl7_orm_hex) return SALUS_PACS_ERR_INVALID;
    const std::size_t hlen = std::strlen(hl7_orm_hex);
    if (hlen < 18u || (hlen % 2u) != 0u || hlen > (1024u * 1024u)) return SALUS_PACS_ERR_INVALID;
    try {
        const std::size_t n = hlen / 2u;
        std::string raw(n, '\0');
        for (std::size_t i = 0; i < n; ++i) {
            const int hi = hex_val(static_cast<unsigned char>(hl7_orm_hex[i * 2u]));
            const int lo = hex_val(static_cast<unsigned char>(hl7_orm_hex[i * 2u + 1u]));
            if (hi < 0 || lo < 0) return SALUS_PACS_ERR_INVALID;
            const uint8_t b = static_cast<uint8_t>((hi << 4) | lo);
            if (b == 0x00u) return SALUS_PACS_ERR_INVALID;
            raw[i] = static_cast<char>(b);
        }
        return hl7_orm_to_mwl_impl(raw, dst_dicom_handle, true);
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dimse_echo_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port) {
    return start_scp_common(bind_host, ae_title, port, "", false, false, nullptr, nullptr, nullptr);
}

int32_t salus_rt_dimse_echo_scp_start(const char* ae_title, int32_t port) {
    return start_scp_common("127.0.0.1", ae_title, port, "", false, false, nullptr, nullptr, nullptr);
}

int32_t salus_rt_dimse_store_scp_start_bind(const char* bind_host, const char* ae_title, int32_t port,
                                            const char* store_dir) {
    return start_scp_common(bind_host, ae_title, port, store_dir, false, false, nullptr, nullptr, nullptr);
}

int32_t salus_rt_dimse_store_scp_start(const char* ae_title, int32_t port, const char* store_dir) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, false, false, nullptr, nullptr, nullptr);
}

int32_t salus_rt_dimse_store_scp_start_tls_bind(const char* bind_host, const char* ae_title, int32_t port,
                                                const char* store_dir,
                                                const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common(bind_host, ae_title, port, store_dir, true, false, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_store_scp_start_tls(const char* ae_title, int32_t port, const char* store_dir,
                                           const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, true, false, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_store_scp_start_mtls_ae_bind(const char* bind_host, const char* ae_title, int32_t port,
                                                    const char* store_dir,
                                                    const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common(bind_host, ae_title, port, store_dir, true, true, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_store_scp_start_mtls_ae(const char* ae_title, int32_t port, const char* store_dir,
                                               const char* cert_pem, const char* key_pem, const char* ca_pem) {
    return start_scp_common("127.0.0.1", ae_title, port, store_dir, true, true, cert_pem, key_pem, ca_pem);
}

int32_t salus_rt_dimse_scp_port(int32_t server_handle) {
    auto srv = lookup_server(server_handle);
    return srv ? srv->port : SALUS_PACS_ERR_NOT_FOUND;
}

int32_t salus_rt_dimse_scp_received_count(int32_t server_handle) {
    auto srv = lookup_server(server_handle);
    if (!srv) return SALUS_PACS_ERR_NOT_FOUND;
    std::lock_guard<std::mutex> lock(srv->mu);
    return srv->received_count;
}

int32_t salus_rt_dimse_scp_stop(int32_t server_handle) {
    if (g_pacs_server_registry_destroyed.load(std::memory_order_acquire)) {
        return SALUS_PACS_ERR_NOT_FOUND;
    }
    try {
        std::shared_ptr<DimseServerSlot> server;
        {
            auto& reg = server_registry();
            std::lock_guard<std::mutex> lock(reg.mu);
            if (!reg.table.take_locked(server_handle, server)) return SALUS_PACS_ERR_NOT_FOUND;
        }
        server->stop_and_join();
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle) {
    return salus_rt_dimse_scp_stop(server_handle);
}

int32_t salus_rt_dimse_c_echo(const char* host, int32_t port,
                              const char* calling_ae, const char* called_ae,
                              int32_t timeout_ms) {
    return scu_c_echo_impl(host, port, calling_ae, called_ae, false, nullptr, nullptr, nullptr, timeout_ms);
}

int32_t salus_rt_dimse_c_echo_tls(const char* host, int32_t port,
                                  const char* calling_ae, const char* called_ae,
                                  const char* ca_pem, const char* client_cert_pem,
                                  const char* client_key_pem, int32_t timeout_ms) {
    return scu_c_echo_impl(host, port, calling_ae, called_ae, true, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
}

int32_t salus_rt_dimse_c_store(const char* host, int32_t port,
                               const char* calling_ae, const char* called_ae,
                               int32_t dataset_handle, int32_t timeout_ms) {
    return scu_c_store_impl(host, port, calling_ae, called_ae, dataset_handle, false, nullptr, nullptr, nullptr, timeout_ms);
}

int32_t salus_rt_dimse_c_store_tls(const char* host, int32_t port,
                                   const char* calling_ae, const char* called_ae,
                                   int32_t dataset_handle,
                                   const char* ca_pem, const char* client_cert_pem,
                                   const char* client_key_pem, int32_t timeout_ms) {
    return scu_c_store_impl(host, port, calling_ae, called_ae, dataset_handle, true, ca_pem, client_cert_pem, client_key_pem, timeout_ms);
}

/* --- CL-75: Process-isolated sandboxed DICOM frame decoder (kcenon::pacs backend) --- */

static int kcenon_write_all_fd(int fd, const void* buf, std::size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(buf);
    std::size_t sent = 0u;
    while (sent < len) {
        const ssize_t w = ::write(fd, p + sent, len - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        sent += static_cast<std::size_t>(w);
    }
    return 0;
}

static int kcenon_read_all_fd(int fd, void* buf, std::size_t len) noexcept {
    auto* p = static_cast<uint8_t*>(buf);
    std::size_t got = 0u;
    while (got < len) {
        const ssize_t r = ::read(fd, p + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += static_cast<std::size_t>(r);
    }
    return 0;
}

static int64_t kcenon_monotonic_ms() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

static int kcenon_read_timed_fd(int fd, void* buf, std::size_t len, int64_t deadline_ms,
                                int* out_timed_out) noexcept {
    auto* p = static_cast<uint8_t*>(buf);
    std::size_t got = 0u;
    *out_timed_out = 0;
    while (got < len) {
        const int64_t rem = deadline_ms - kcenon_monotonic_ms();
        if (rem <= 0) {
            *out_timed_out = 1;
            return -1;
        }
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, static_cast<int>(rem > 30000 ? 30000 : rem));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) {
            *out_timed_out = 1;
            return -1;
        }
        const ssize_t r = ::read(fd, p + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += static_cast<std::size_t>(r);
    }
    return 0;
}

struct KcenonSandboxedFrameReply {
    int32_t status;
    int64_t child_pid;
    uint32_t payload_len;
};

static void kcenon_sandbox_child_main(int in_fd, int out_fd, int32_t frame_idx, int32_t fault_mode) {
    if (::dup2(in_fd, STDIN_FILENO) < 0 || ::dup2(out_fd, STDOUT_FILENO) < 0) {
        ::_exit(126);
    }
    long max_fd = ::sysconf(_SC_OPEN_MAX);
    if (max_fd < 64 || max_fd > 4096) max_fd = 1024;
    for (int fd = 2; fd < static_cast<int>(max_fd); ++fd) {
        (void)::close(fd);
    }
    (void)std::signal(SIGABRT, SIG_DFL);
    (void)std::signal(SIGSEGV, SIG_DFL);
    (void)std::signal(SIGPIPE, SIG_DFL);
    if (::chdir("/var/empty") != 0 && ::chdir("/") != 0) {
        ::_exit(126);
    }
    struct rlimit rl_zero{0, 0};
    struct rlimit rl_cpu{2, 2};
    struct rlimit rl_nofile{2, 2};
    (void)::setrlimit(RLIMIT_CORE, &rl_zero);
    (void)::setrlimit(RLIMIT_FSIZE, &rl_zero);
    (void)::setrlimit(RLIMIT_CPU, &rl_cpu);
    (void)::setrlimit(RLIMIT_NOFILE, &rl_nofile);
#if defined(__linux__)
    (void)::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif

    KcenonSandboxedFrameReply rep{};
    rep.child_pid = static_cast<int64_t>(::getpid());

    if (fault_mode == 1) {
        (void)std::raise(SIGABRT);
        ::_exit(134);
    }
    if (fault_mode == 2) {
        const int probe = ::open("/etc/hosts", O_RDONLY);
        if (probe >= 0) {
            (void)::close(probe);
            rep.status = SALUS_PACS_ERR_IO;
        } else {
            rep.status = SALUS_PACS_ERR_SANDBOX;
        }
        (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        ::_exit(0);
    }
    if (fault_mode == 3) {
        for (;;) {
            (void)::pause();
        }
    }

    try {
        uint32_t raw_len = 0u;
        if (kcenon_read_all_fd(STDIN_FILENO, &raw_len, sizeof(raw_len)) != 0 ||
            raw_len < 132u || raw_len > kMaxTagValBytes) {
            rep.status = SALUS_PACS_ERR_BAD_DICM;
            (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
            ::_exit(0);
        }
        std::vector<uint8_t> raw(raw_len);
        if (kcenon_read_all_fd(STDIN_FILENO, raw.data(), raw_len) != 0) {
            rep.status = SALUS_PACS_ERR_IO;
            (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
            ::_exit(0);
        }
        const int32_t strict_rc = validate_part10_strict(raw);
        if (strict_rc != SALUS_PACS_OK) {
            rep.status = strict_rc;
            (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
            ::_exit(0);
        }
        auto res = kcenon::pacs::core::dicom_file::from_bytes(raw);
        if (res.is_err()) {
            rep.status = SALUS_PACS_ERR_BAD_DICM;
            (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
            ::_exit(0);
        }
        const auto& ds = res.value().dataset();
        using kcenon::pacs::core::dicom_tag;
        auto read_u16_tag = [&](uint16_t g, uint16_t e) -> int32_t {
            const auto* el = ds.get(dicom_tag{g, e});
            if (!el || el->raw_data().size() < 2u) return -1;
            const auto sp = el->raw_data();
            return static_cast<int32_t>(static_cast<uint16_t>(sp[0]) | (static_cast<uint16_t>(sp[1]) << 8));
        };
        const int32_t rows = read_u16_tag(0x0028, 0x0010);
        const int32_t cols = read_u16_tag(0x0028, 0x0011);
        const int32_t bits = read_u16_tag(0x0028, 0x0100);
        int32_t nframes = 1;
        const std::string nf_s = raw_string_trimmed(ds, dicom_tag{0x0028, 0x0008});
        if (!nf_s.empty()) {
            const long parsed_nf = std::strtol(nf_s.c_str(), nullptr, 10);
            if (parsed_nf < 1 || parsed_nf > 65535) {
                rep.status = SALUS_PACS_ERR_BAD_DICM;
                (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
                ::_exit(0);
            }
            nframes = static_cast<int32_t>(parsed_nf);
        }
        if (rows <= 0 || cols <= 0 || (bits != 8 && bits != 16) || frame_idx < 0 || frame_idx >= nframes) {
            rep.status = SALUS_PACS_ERR_INVALID;
            (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
            ::_exit(0);
        }
        const std::size_t frame_bytes = static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols) *
                                        static_cast<std::size_t>(bits / 8);
        const std::size_t offset = static_cast<std::size_t>(frame_idx) * frame_bytes;
        const auto* pix = ds.get(dicom_tag{0x7FE0, 0x0010});
        if (!pix || offset + frame_bytes > pix->raw_data().size() || frame_bytes > kMaxTagValBytes) {
            rep.status = SALUS_PACS_ERR_BAD_DICM;
            (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
            ::_exit(0);
        }
        rep.status = SALUS_PACS_OK;
        rep.payload_len = static_cast<uint32_t>(frame_bytes);
        (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        (void)kcenon_write_all_fd(STDOUT_FILENO, pix->raw_data().data() + offset, frame_bytes);
        ::_exit(0);
    } catch (...) {
        rep.status = SALUS_PACS_ERR_BAD_DICM;
        (void)kcenon_write_all_fd(STDOUT_FILENO, &rep, sizeof(rep));
        ::_exit(0);
    }
}

int32_t salus_rt_dicom_decode_frame_sandboxed(const char* dcm_path, int32_t frame_idx,
                                              int32_t timeout_ms, int32_t fault_mode) {
    if (!dcm_path || !*dcm_path || frame_idx < 0 ||
        timeout_ms < 10 || timeout_ms > 30000 || fault_mode < 0 || fault_mode > 3) {
        return SALUS_PACS_ERR_INVALID;
    }
    try {
        std::vector<uint8_t> raw;
        if (fault_mode == 0) {
            struct stat st{};
            if (::stat(dcm_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 132 ||
                static_cast<std::size_t>(st.st_size) > kMaxTagValBytes) {
                return SALUS_PACS_ERR_IO;
            }
            raw.resize(static_cast<std::size_t>(st.st_size));
            std::FILE* fp = std::fopen(dcm_path, "rb");
            if (!fp) return SALUS_PACS_ERR_IO;
            const std::size_t got = std::fread(raw.data(), 1u, raw.size(), fp);
            std::fclose(fp);
            if (got != raw.size()) return SALUS_PACS_ERR_IO;
        }
        int in_pipe[2] = {-1, -1};
        int out_pipe[2] = {-1, -1};
        if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0) {
            if (in_pipe[0] >= 0) ::close(in_pipe[0]);
            if (in_pipe[1] >= 0) ::close(in_pipe[1]);
            if (out_pipe[0] >= 0) ::close(out_pipe[0]);
            if (out_pipe[1] >= 0) ::close(out_pipe[1]);
            return SALUS_PACS_ERR_IO;
        }
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            return SALUS_PACS_ERR_IO;
        }
        if (pid == 0) {
            ::close(in_pipe[1]);
            ::close(out_pipe[0]);
            kcenon_sandbox_child_main(in_pipe[0], out_pipe[1], frame_idx, fault_mode);
            ::_exit(127);
        }
        ::close(in_pipe[0]);
        ::close(out_pipe[1]);
        if (fault_mode == 0) {
            const uint32_t len32 = static_cast<uint32_t>(raw.size());
            (void)kcenon_write_all_fd(in_pipe[1], &len32, sizeof(len32));
            (void)kcenon_write_all_fd(in_pipe[1], raw.data(), raw.size());
        }
        ::close(in_pipe[1]);

        g_tls_last_i64 = static_cast<int64_t>(pid);
        const int64_t deadline = kcenon_monotonic_ms() + static_cast<int64_t>(timeout_ms);
        KcenonSandboxedFrameReply rep{};
        int timed_out = 0;
        const int got_hdr = kcenon_read_timed_fd(out_pipe[0], &rep, sizeof(rep), deadline, &timed_out);
        if (timed_out) {
            (void)::kill(pid, SIGKILL);
            int wst = 0;
            (void)::waitpid(pid, &wst, 0);
            ::close(out_pipe[0]);
            g_tls_last_str = "SANDBOX_TIMEOUT";
            return SALUS_PACS_ERR_SANDBOX;
        }
        std::vector<uint8_t> payload;
        if (got_hdr == 0 && rep.status == SALUS_PACS_OK && rep.payload_len > 0u) {
            if (rep.payload_len > kMaxTagValBytes) {
                (void)::kill(pid, SIGKILL);
                int wst = 0;
                (void)::waitpid(pid, &wst, 0);
                ::close(out_pipe[0]);
                return SALUS_PACS_ERR_BAD_DICM;
            }
            payload.resize(rep.payload_len);
            if (kcenon_read_timed_fd(out_pipe[0], payload.data(), payload.size(), deadline, &timed_out) != 0) {
                (void)::kill(pid, SIGKILL);
                int wst = 0;
                (void)::waitpid(pid, &wst, 0);
                ::close(out_pipe[0]);
                return timed_out ? SALUS_PACS_ERR_SANDBOX : SALUS_PACS_ERR_IO;
            }
        }
        ::close(out_pipe[0]);

        int wstatus = 0;
        while (::waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {}
        if (WIFSIGNALED(wstatus)) {
            g_tls_last_str = "SANDBOX_CHILD_CRASHED";
            return SALUS_PACS_ERR_SANDBOX;
        }
        if (got_hdr != 0) return SALUS_PACS_ERR_SANDBOX;
        if (rep.child_pid > 0) g_tls_last_i64 = rep.child_pid;
        if (rep.status == SALUS_PACS_ERR_SANDBOX) {
            g_tls_last_str = "SANDBOX_ACCESS_DENIED";
            return SALUS_PACS_ERR_SANDBOX;
        }
        if (rep.status != SALUS_PACS_OK || !WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
            return rep.status != SALUS_PACS_OK ? rep.status : SALUS_PACS_ERR_BAD_DICM;
        }
        static constexpr char kHexDigits[] = "0123456789abcdef";
        std::string hex_out;
        hex_out.resize(payload.size() * 2u);
        for (std::size_t i = 0u; i < payload.size(); ++i) {
            const uint8_t b = payload[i];
            hex_out[i * 2u] = kHexDigits[b >> 4];
            hex_out[i * 2u + 1u] = kHexDigits[b & 0x0Fu];
        }
        g_tls_last_str = std::move(hex_out);
        return static_cast<int32_t>(payload.size());
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

/* --- CL-68: Deterministic non-contracted IEEE-754 CPU measurement kernels --- */

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

int32_t salus_rt_pacs_det_roi_mean_hu(const char* le16_hex, int32_t signed_rep,
                                      double slope, double intercept) {
    if (!le16_hex || (signed_rep != 0 && signed_rep != 1) ||
        !std::isfinite(slope) || !std::isfinite(intercept)) {
        return SALUS_PACS_ERR_INVALID;
    }
    const std::size_t hlen = std::strlen(le16_hex);
    if (hlen < 4u || (hlen % 4u) != 0u || hlen > (4u * 1024u * 1024u)) {
        return SALUS_PACS_ERR_INVALID;
    }
    const std::size_t n = hlen / 4u;
    volatile double acc = 0.0;
    for (std::size_t i = 0u; i < n; ++i) {
        const int b0h = hex_val(static_cast<unsigned char>(le16_hex[i * 4u]));
        const int b0l = hex_val(static_cast<unsigned char>(le16_hex[i * 4u + 1u]));
        const int b1h = hex_val(static_cast<unsigned char>(le16_hex[i * 4u + 2u]));
        const int b1l = hex_val(static_cast<unsigned char>(le16_hex[i * 4u + 3u]));
        if (b0h < 0 || b0l < 0 || b1h < 0 || b1l < 0) return SALUS_PACS_ERR_INVALID;
        const uint16_t raw_u16 = static_cast<uint16_t>(
            static_cast<uint16_t>((b0h << 4) | b0l) |
            (static_cast<uint16_t>((b1h << 4) | b1l) << 8));
        const double sample = signed_rep ? static_cast<double>(static_cast<int16_t>(raw_u16))
                                         : static_cast<double>(raw_u16);
        volatile double prod = sample * slope;
        volatile double hu = prod + intercept;
        volatile double next_acc = acc + hu;
        acc = next_acc;
    }
    volatile double mean = acc / static_cast<double>(n);
    const double result = mean;
    if (!std::isfinite(result)) return SALUS_PACS_ERR_INVALID;
    g_tls_last_f64 = result;
    return SALUS_PACS_OK;
}

static double det_sqrt_f64(double x) {
    uint64_t bits = 0ULL;
    std::memcpy(&bits, &x, sizeof(bits));
    if ((bits & 0x7fffffffffffffffULL) == 0ULL) return x;
    if ((bits >> 63) != 0ULL || ((bits >> 52) & 0x7ffULL) == 0x7ffULL) return x;
    int exp = static_cast<int>((bits >> 52) & 0x7ffULL);
    uint64_t sig = bits & 0x000fffffffffffffULL;
    if (exp == 0) {
        exp = 1;
        while ((sig & (1ULL << 52)) == 0ULL) {
            sig <<= 1;
            --exp;
        }
    } else {
        sig |= (1ULL << 52);
    }
    exp -= 1023;
    if (exp & 1) {
        sig <<= 1;
        --exp;
    }
    uint64_t q = 0ULL;
    uint64_t rem = 0ULL;
    for (int i = 53; i >= 0; --i) {
        const uint64_t two = (2 * i >= 54) ? ((sig >> (2 * i - 54)) & 3ULL) : 0ULL;
        rem = (rem << 2) | two;
        const uint64_t cand = (q << 2) | 1ULL;
        if (rem >= cand) {
            rem -= cand;
            q = (q << 1) | 1ULL;
        } else {
            q <<= 1;
        }
    }
    uint64_t mant = q >> 1;
    if ((q & 1ULL) != 0ULL && (rem != 0ULL || (mant & 1ULL) != 0ULL)) {
        ++mant;
    }
    int out_exp = (exp / 2) + 1023;
    if (mant == (1ULL << 53)) {
        mant >>= 1;
        ++out_exp;
    }
    const uint64_t out_bits = (static_cast<uint64_t>(out_exp) << 52) | (mant & 0x000fffffffffffffULL);
    double out = 0.0;
    std::memcpy(&out, &out_bits, sizeof(out));
    return out;
}

int32_t salus_rt_pacs_det_distance3_mm(double ax, double ay, double az,
                                       double bx, double by, double bz) {
    if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(az) ||
        !std::isfinite(bx) || !std::isfinite(by) || !std::isfinite(bz)) {
        return SALUS_PACS_ERR_INVALID;
    }
    volatile double dx = bx - ax;
    volatile double dy = by - ay;
    volatile double dz = bz - az;
    volatile double sx = dx * dx;
    volatile double sy = dy * dy;
    volatile double sz = dz * dz;
    volatile double sxy = sx + sy;
    volatile double sum = sxy + sz;
    const double dist = det_sqrt_f64(static_cast<double>(sum));
    if (!std::isfinite(dist)) return SALUS_PACS_ERR_INVALID;
    g_tls_last_f64 = dist;
    return SALUS_PACS_OK;
}

} // extern "C"

#endif /* SALUS_USE_KCENON_PACS */
