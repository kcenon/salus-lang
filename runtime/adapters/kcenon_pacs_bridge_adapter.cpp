/* Opt-in kcenon::pacs (pacs_system) + pacs_bridge backend for runtime/abi/salus_rt_pacs.h.
 *
 * Tracks kcenon/pacs_system and kcenon/pacs_bridge 'main' branches by default
 * via runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF.
 *
 * Implements DICOM Part 10 Explicit VR Little Endian I/O, ISO_IR 192 UTF-8 Korean
 * tag preservation, PS3.15 Basic Profile de-identification, and HL7 ORM^O01 -> MWL
 * workflow bridging directly on top of kcenon::pacs::core::dicom_dataset and
 * kcenon::pacs::core::dicom_file with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_pacs.h"
#include "kcenon_handle_registry.hpp"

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
#include <array>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

struct Sha256State {
    uint32_t h[8];
    uint64_t bitlen;
    uint8_t buf[64];
    std::size_t buflen;
};

constexpr uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

void sha256_transform(Sha256State& st, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
               (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = st.h[0], b = st.h[1], c = st.h[2], d = st.h[3];
    uint32_t e = st.h[4], f = st.h[5], g = st.h[6], h = st.h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + kSha256K[i] + w[i];
        uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st.h[0] += a; st.h[1] += b; st.h[2] += c; st.h[3] += d;
    st.h[4] += e; st.h[5] += f; st.h[6] += g; st.h[7] += h;
}

void sha256_init(Sha256State& st) {
    st.h[0] = 0x6a09e667u; st.h[1] = 0xbb67ae85u; st.h[2] = 0x3c6ef372u; st.h[3] = 0xa54ff53au;
    st.h[4] = 0x510e527fu; st.h[5] = 0x9b05688cu; st.h[6] = 0x1f83d9abu; st.h[7] = 0x5be0cd19u;
    st.bitlen = 0;
    st.buflen = 0;
}

void sha256_update(Sha256State& st, const uint8_t* data, std::size_t len) {
    for (std::size_t i = 0; i < len; ++i) {
        st.buf[st.buflen++] = data[i];
        if (st.buflen == 64u) {
            sha256_transform(st, st.buf);
            st.bitlen += 512u;
            st.buflen = 0;
        }
    }
}

void sha256_final(Sha256State& st, uint8_t out[32]) {
    st.bitlen += static_cast<uint64_t>(st.buflen) * 8u;
    st.buf[st.buflen++] = 0x80u;
    if (st.buflen > 56u) {
        while (st.buflen < 64u) st.buf[st.buflen++] = 0;
        sha256_transform(st, st.buf);
        st.buflen = 0;
    }
    while (st.buflen < 56u) st.buf[st.buflen++] = 0;
    for (int i = 7; i >= 0; --i) st.buf[56 + (7 - i)] = static_cast<uint8_t>((st.bitlen >> (i * 8)) & 0xFFu);
    sha256_transform(st, st.buf);
    for (int i = 0; i < 8; ++i) {
        out[i * 4] = static_cast<uint8_t>((st.h[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<uint8_t>((st.h[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<uint8_t>((st.h[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = static_cast<uint8_t>(st.h[i] & 0xFFu);
    }
}

bool get_uid_hmac_key(std::array<uint8_t, 32>& out_key) {
    if (const char* env_key = std::getenv("SALUS_DEID_HMAC_KEY"); env_key && env_key[0] != '\0') {
        Sha256State st{};
        sha256_init(st);
        constexpr char dom[] = "salus-deid-key-v1";
        sha256_update(st, reinterpret_cast<const uint8_t*>(dom), sizeof(dom) - 1u);
        sha256_update(st, reinterpret_cast<const uint8_t*>(env_key), std::strlen(env_key));
        sha256_final(st, out_key.data());
        return true;
    }
    static std::mutex mu;
    static bool ready = false;
    static std::array<uint8_t, 32> key{};
    std::lock_guard<std::mutex> lock(mu);
    if (!ready) {
        int fd = ::open("/dev/urandom", O_RDONLY);
        if (fd < 0) return false;
        std::size_t got = 0;
        while (got < key.size()) {
            ssize_t n = ::read(fd, key.data() + got, key.size() - got);
            if (n <= 0) { ::close(fd); return false; }
            got += static_cast<std::size_t>(n);
        }
        ::close(fd);
        ready = true;
    }
    out_key = key;
    return true;
}

std::string hmac_remap_patient_id(const std::array<uint8_t, 32>& key, std::string_view input) {
    uint8_t ipad[64], opad[64];
    for (std::size_t i = 0; i < 64u; ++i) {
        uint8_t kb = (i < 32u) ? key[i] : 0u;
        ipad[i] = static_cast<uint8_t>(kb ^ 0x36u);
        opad[i] = static_cast<uint8_t>(kb ^ 0x5cu);
    }
    uint8_t inner[32], mac[32];
    Sha256State st{};
    sha256_init(st);
    sha256_update(st, ipad, 64u);
    constexpr std::string_view dom = "salus-patient-id";
    sha256_update(st, reinterpret_cast<const uint8_t*>(dom.data()), dom.size());
    const uint8_t sep = 0x1fu;
    sha256_update(st, &sep, 1u);
    sha256_update(st, reinterpret_cast<const uint8_t*>(input.data()), input.size());
    sha256_final(st, inner);
    sha256_init(st);
    sha256_update(st, opad, 64u);
    sha256_update(st, inner, 32u);
    sha256_final(st, mac);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "PAT-%02x%02x%02x%02x%02x%02x%02x%02x",
                  static_cast<unsigned>(mac[0]), static_cast<unsigned>(mac[1]),
                  static_cast<unsigned>(mac[2]), static_cast<unsigned>(mac[3]),
                  static_cast<unsigned>(mac[4]), static_cast<unsigned>(mac[5]),
                  static_cast<unsigned>(mac[6]), static_cast<unsigned>(mac[7]));
    return std::string(buf);
}

std::string hmac_remap_uid(const std::array<uint8_t, 32>& key, std::string_view domain, std::string_view input) {
    uint8_t ipad[64], opad[64];
    for (std::size_t i = 0; i < 64u; ++i) {
        uint8_t kb = (i < 32u) ? key[i] : 0u;
        ipad[i] = static_cast<uint8_t>(kb ^ 0x36u);
        opad[i] = static_cast<uint8_t>(kb ^ 0x5cu);
    }
    uint8_t inner[32], mac[32];
    Sha256State st{};
    sha256_init(st);
    sha256_update(st, ipad, 64u);
    sha256_update(st, reinterpret_cast<const uint8_t*>(domain.data()), domain.size());
    const uint8_t sep = 0x1fu;
    sha256_update(st, &sep, 1u);
    sha256_update(st, reinterpret_cast<const uint8_t*>(input.data()), input.size());
    sha256_final(st, inner);
    sha256_init(st);
    sha256_update(st, opad, 64u);
    sha256_update(st, inner, 32u);
    sha256_final(st, mac);
    uint64_t hi = 0, lo = 0;
    for (int i = 0; i < 8; ++i) {
        hi = (hi << 8) | uint64_t(mac[i]);
        lo = (lo << 8) | uint64_t(mac[8 + i]);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "2.25.%llu%010llu",
                  static_cast<unsigned long long>(hi % 1000000000000000ULL),
                  static_cast<unsigned long long>(lo % 10000000000ULL));
    return std::string(buf);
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

constexpr std::size_t kMaxDatasets = SALUS_PACS_MAX_DATASETS;
constexpr std::size_t kMaxServers = 16;

struct ServerRegistry {
    std::mutex mu;
    salus::kcenon_rt::GenSlotTable<std::unique_ptr<kcenon::pacs::network::dicom_server>, kMaxServers> table;
};

ServerRegistry& server_registry() noexcept {
    static auto* const reg = new ServerRegistry();
    return *reg;
}

struct PacsSlot {
    std::mutex mu;
    kcenon::pacs::core::dicom_dataset ds;
    std::string last_val;
};

struct PacsRegistry {
    std::mutex mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<PacsSlot>, kMaxDatasets> table;
};

PacsRegistry& registry() noexcept {
    static auto* const state = new PacsRegistry();
    return *state;
}

int32_t alloc_pacs_slot_locked(PacsRegistry& reg, std::shared_ptr<PacsSlot> slot) noexcept {
    return reg.table.alloc_locked(std::move(slot), SALUS_PACS_ERR_FULL);
}

std::shared_ptr<PacsSlot> lookup_slot(int32_t handle) noexcept {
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

bool has_non_ascii_bytes(const std::string& s) noexcept {
    for (unsigned char c : s) {
        if (c >= 0x80u) return true;
    }
    return false;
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
        return alloc_pacs_slot_locked(reg, std::move(slot));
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
        const auto* elem = slot->ds.get(tag);
        if (!elem || !salus_is_string_vr(elem->vr())) return "";
        std::string val = slot->ds.get_string(tag, "");
        if (!is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(val.data()), val.size())) {
            return "";
        }
        static thread_local std::string tls_val;
        tls_val = std::move(val);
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
        // Atomic 0600 write directly to mkstemp fd (zero close-and-reopen TOCTOU),
        // followed by fsync(fd), rename, and parent directory fsync.
        const auto bytes = file.to_bytes();
        if (bytes.empty()) return SALUS_PACS_ERR_IO;

        const std::string dst(path);
        const std::size_t slash = dst.rfind('/');
        std::string tmp_path = (slash == std::string::npos)
                                   ? std::string(".salus-kdcm-XXXXXX")
                                   : (dst.substr(0, slash + 1) + ".salus-kdcm-XXXXXX");
        int tmp_fd = ::mkstemp(tmp_path.data());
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

        if (::rename(tmp_path.c_str(), dst.c_str()) != 0) {
            return SALUS_PACS_ERR_IO;
        }
        cleanup.armed = false;

        const std::string parent_dir =
            (slash == std::string::npos) ? "." : ((slash == 0) ? "/" : dst.substr(0, slash));
        const int dir_fd = ::open(parent_dir.c_str(), O_RDONLY | O_DIRECTORY);
        if (dir_fd >= 0) {
            (void)::fsync(dir_fd);
            ::close(dir_fd);
        }
        return SALUS_PACS_OK;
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
        // Require explicit Burned-In Annotation (0028,0301) CS equal to trimmed "NO" (CL-57).
        const auto* burned_elem = slot->ds.get(dicom_tag{0x0028, 0x0301});
        if (!burned_elem || burned_elem->vr() != vr_type::CS ||
            !is_strict_no_cs(slot->ds.get_string(dicom_tag{0x0028, 0x0301}, ""))) {
            return SALUS_PACS_ERR_INVALID;
        }
        std::array<uint8_t, 32> uid_key{};
        if (!get_uid_hmac_key(uid_key)) {
            return SALUS_PACS_ERR_IO;
        }
        // Build a strict allow-listed clean dataset verifying expected VR/max-len/printable-ASCII
        // and rejecting SQ/UN elements so metadata tags cannot smuggle PHI or control sequences.
        kcenon::pacs::core::dicom_dataset clean;
        const auto has_bad_ctl = [](std::string_view v) {
            for (unsigned char c : v) {
                if (c < 0x20u || c == 0x7Fu) return true;
            }
            return false;
        };
        const auto copy_safe_tag = [&](uint16_t g, uint16_t e, vr_type req_vr, std::size_t max_len, bool allow_us_or_pixel = false) {
            const dicom_tag tag{g, e};
            const auto* elem = slot->ds.get(tag);
            if (!elem) return;
            const auto vr = elem->vr();
            if (vr == vr_type::SQ || vr == vr_type::UN) return;
            if (g == 0x7FE0 && e == 0x0010) {
                if (vr == vr_type::OB || vr == vr_type::OW) clean.insert(*elem);
                return;
            }
            if (allow_us_or_pixel && vr == vr_type::US) {
                clean.insert(*elem);
                return;
            }
            const bool vr_ok = (vr == req_vr) ||
                               (allow_us_or_pixel && vr == vr_type::IS) ||
                               (g == 0x0028 && e == 0x1054 && vr == vr_type::CS);
            if (!vr_ok) return;
            const std::string val = slot->ds.get_string(tag, "");
            if (val.size() > max_len || has_bad_ctl(val)) return;
            clean.insert(*elem);
        };
        static constexpr struct { uint16_t g; uint16_t e; vr_type vr; std::size_t max_len; bool allow_us; } kSafeTags[] = {
            {0x0008, 0x0005, vr_type::CS, 64, false}, // SpecificCharacterSet
            {0x0008, 0x0008, vr_type::CS, 64, false}, // ImageType
            {0x0008, 0x0016, vr_type::UI, 64, false}, // SOPClassUID
            {0x0008, 0x0060, vr_type::CS, 16, false}, // Modality
            {0x0008, 0x0064, vr_type::CS, 16, false}, // ConversionType
            {0x0018, 0x0015, vr_type::CS, 16, false}, // BodyPartExamined
            {0x0018, 0x0050, vr_type::DS, 32, false}, // SliceThickness
            {0x0018, 0x0060, vr_type::DS, 32, false}, // KVP
            {0x0018, 0x0088, vr_type::DS, 32, false}, // SpacingBetweenSlices
            {0x0020, 0x0011, vr_type::IS, 16, false}, // SeriesNumber
            {0x0020, 0x0013, vr_type::IS, 16, false}, // InstanceNumber
            {0x0020, 0x0032, vr_type::DS, 128, false}, // ImagePositionPatient
            {0x0020, 0x0037, vr_type::DS, 128, false}, // ImageOrientationPatient
            {0x0020, 0x1041, vr_type::DS, 128, false}, // SliceLocation
            {0x0028, 0x0002, vr_type::US, 12, true}, // SamplesPerPixel
            {0x0028, 0x0004, vr_type::CS, 16, false}, // PhotometricInterpretation
            {0x0028, 0x0006, vr_type::US, 12, true}, // PlanarConfiguration
            {0x0028, 0x0008, vr_type::IS, 12, false}, // NumberOfFrames
            {0x0028, 0x0010, vr_type::US, 12, true}, // Rows
            {0x0028, 0x0011, vr_type::US, 12, true}, // Columns
            {0x0028, 0x0030, vr_type::DS, 32, false}, // PixelSpacing
            {0x0028, 0x0100, vr_type::US, 12, true}, // BitsAllocated
            {0x0028, 0x0101, vr_type::US, 12, true}, // BitsStored
            {0x0028, 0x0102, vr_type::US, 12, true}, // HighBit
            {0x0028, 0x0103, vr_type::US, 12, true}, // PixelRepresentation
            {0x0028, 0x0301, vr_type::CS, 16, false}, // BurnedInAnnotation
            {0x0028, 0x1050, vr_type::DS, 32, false}, // WindowCenter
            {0x0028, 0x1051, vr_type::DS, 32, false}, // WindowWidth
            {0x0028, 0x1052, vr_type::DS, 32, false}, // RescaleIntercept
            {0x0028, 0x1053, vr_type::DS, 32, false}, // RescaleSlope
            {0x0028, 0x1054, vr_type::LO, 64, false}, // RescaleType
            {0x7FE0, 0x0010, vr_type::OW, 0, true}, // PixelData
        };
        for (const auto& s : kSafeTags) {
            copy_safe_tag(s.g, s.e, s.vr, s.max_len, s.allow_us);
        }

        // Remap PS3.15 U-action UIDs via HMAC-SHA-256 keyed by CSPRNG or SALUS_DEID_HMAC_KEY.
        static constexpr struct { uint16_t g; uint16_t e; const char* domain; } kUidTags[] = {
            {0x0020, 0x000D, "salus-study-uid"},
            {0x0020, 0x000E, "salus-series-uid"},
            {0x0008, 0x0018, "salus-sop-uid"},
            {0x0020, 0x0052, "salus-for-uid"},
            {0x0008, 0x0014, "salus-creator-uid"},
            {0x0020, 0x0200, "salus-sync-for-uid"},
            {0x0008, 0x3010, "salus-irrad-uid"},
            {0x0028, 0x1199, "salus-pal-uid"},
            {0x0028, 0x1214, "salus-lpal-uid"},
        };
        for (const auto& u : kUidTags) {
            const auto* elem = slot->ds.get(dicom_tag{u.g, u.e});
            if (!elem || elem->vr() != vr_type::UI) continue;
            const std::string orig = slot->ds.get_string(dicom_tag{u.g, u.e}, "");
            if (!orig.empty()) {
                clean.set_string(dicom_tag{u.g, u.e}, vr_type::UI, hmac_remap_uid(uid_key, u.domain, orig));
            }
        }

        const std::string orig_pat_id = slot->ds.get_string(dicom_tag{0x0010, 0x0020}, "");
        const std::string pseudo_pat_id = orig_pat_id.empty()
            ? std::string("ANON-ID")
            : hmac_remap_patient_id(uid_key, orig_pat_id);
        clean.set_string(dicom_tag{0x0010, 0x0010}, vr_type::PN, "ANONYMIZED");
        clean.set_string(dicom_tag{0x0010, 0x0020}, vr_type::LO, pseudo_pat_id);
        clean.set_string(dicom_tag{0x0012, 0x0062}, vr_type::CS, "YES");
        clean.set_string(dicom_tag{0x0012, 0x0063}, vr_type::LO, "PS3.15-Basic-Profile");
        slot->ds = std::move(clean);
        return SALUS_PACS_OK;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dicom_free(int32_t handle) {
    std::shared_ptr<PacsSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_PACS_ERR_NOT_FOUND;
    }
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

        // Enforce MSH at offset 0 with strict MSH-1/MSH-2 delimiters, single PID/OBR,
        // MSH-18 charset, and strict active-order allowlist across all ORC segments.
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
                dicom_charset = "ISO 2022 IR 149";
                require_ascii = true;
            } else if (msh18 == "8859/1" || msh18 == "ISO-8859-1") {
                dicom_charset = "ISO_IR 100";
                require_ascii = true;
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
                    std::size_t p1 = seg.find(field_sep, 4);
                    const std::string ctrl = trim_ascii(first_component(
                        seg.substr(4, (p1 == std::string::npos ? seg.size() : p1) - 4), comp_sep));
                    if (!is_active_orc1(ctrl)) {
                        return SALUS_PACS_ERR_INVALID;
                    }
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
                        field++;
                        cur = nxt + 1;
                    }
                    if (!is_active_orc5(orc5)) return SALUS_PACS_ERR_INVALID;
                }
                pos = end + 1;
            }
            if (pid_count != 1 || obr_count != 1) return SALUS_PACS_ERR_INVALID;
        }

        // Extract fields directly from parsed HL7 segments so upstream mapper defaults
        // (OBR-2 accession fallback and fabricated "OT" modality) cannot bypass fail-closed policy.
        // Map HL7 XPN (1:Family^2:Given^3:Middle^4:Suffix^5:Prefix^6:Degree^7:Type)
        // to DICOM PS3.5 PN (Family^Given^Middle^Prefix^Suffix, max 5 components).
        const std::string pid_id = std::string(parsed.value().get_value("PID.3.1"));
        std::string pid_name;
        {
            const std::array<std::string, 5> comps = {
                std::string(parsed.value().get_value("PID.5.1")),
                std::string(parsed.value().get_value("PID.5.2")),
                std::string(parsed.value().get_value("PID.5.3")),
                std::string(parsed.value().get_value("PID.5.5")), // Prefix (XPN.5 -> PN.4)
                std::string(parsed.value().get_value("PID.5.4")), // Suffix (XPN.4 -> PN.5)
            };
            // Fail closed if any unescaped component contains '^' (component shift/>5 components)
            // or '=' (DICOM PN alphabetic/ideographic/phonetic component group separator).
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
        const std::string accession = std::string(parsed.value().get_value("OBR.3.1"));
        const std::string modality = std::string(parsed.value().get_value("OBR.24.1"));
        const std::string proc_desc = std::string(parsed.value().get_value("OBR.4.1"));

        if (pid_id.empty() || pid_name.empty() || accession.empty()) return SALUS_PACS_ERR_INVALID;
        if (pid_id.size() > 64 || pid_name.size() > 64 || accession.size() > 16 ||
            modality.size() > 16 || proc_desc.size() > 64) {
            return SALUS_PACS_ERR_INVALID;
        }
        const auto has_bad_chars = [](const std::string& s) {
            for (unsigned char c : s) {
                if (c == '\\' || c < 0x20 || c == 0x7F) return true;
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

        int32_t h = SALUS_PACS_ERR_FULL;
        {
            auto& reg = server_registry();
            std::lock_guard<std::mutex> lock(reg.mu);
            h = reg.table.alloc_locked(std::move(server), SALUS_PACS_ERR_FULL);
        }
        if (h > 0) return h;
        if (server) server->stop(std::chrono::seconds{2});
        return SALUS_PACS_ERR_FULL;
    } catch (...) {
        return SALUS_PACS_ERR_IO;
    }
}

int32_t salus_rt_dimse_echo_scp_stop(int32_t server_handle) {
    try {
        std::unique_ptr<kcenon::pacs::network::dicom_server> server;
        {
            auto& reg = server_registry();
            std::lock_guard<std::mutex> lock(reg.mu);
            if (!reg.table.take_locked(server_handle, server)) return SALUS_PACS_ERR_NOT_FOUND;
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
