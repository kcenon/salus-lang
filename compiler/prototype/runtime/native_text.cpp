#include "native_text.hpp"
#include "i32.hpp"
#include "scalar_io.hpp"
#include "../../../runtime/abi/salus_rt_sha256.h"
#include "../../../runtime/abi/salus_rt_crypto.h"
#include "third_party/monocypher/monocypher.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#if defined(_WIN32)
#error "Salus native runtime targets POSIX hosts only (see docs/adr/adr-013-posix-v1-platform-policy.md)"
#endif
#if !defined(__APPLE__)
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif
#endif

namespace {

using salus::native::FormatKind;
using salus::native::Text;
static_assert(alignof(Text) >= std::atomic_ref<std::uint64_t>::required_alignment);

// 모든 동적 텍스트 헤더는 자신의 바이트를 소유하는 빌더의 기반이다.
struct Builder : Text {
    std::string storage;
    Builder() : Text{1, nullptr, 0} { sync(); }
    explicit Builder(std::string text) : Text{1, nullptr, 0}, storage(std::move(text)) { sync(); }
    void sync() {
        bytes = storage.data();
        size = static_cast<std::int64_t>(storage.size());
    }
};

// 방출기는 타입이 있는 LLVM 슬롯의 주소를 전달한다. 원본에 C++ 유효 타입이나
// 정렬을 강제하지 않고 그 표현을 복사한다.
template<class T>
T read_slot(const void* address) {
    T value;
    std::memcpy(&value, address, sizeof(value));
    return value;
}

// 텍스트 헤더의 빌린 뷰이다. 빈 텍스트는 null일 수 있는 포인터에 대한 뷰를
// 절대 만들지 않는다. 비어 있지 않은 텍스트는 반드시 바이트를 가진다.
std::string_view view(const Text* text) {
    if (!text || text->size < 0) std::abort();
    if (text->size == 0) return {};
    if (!text->bytes) std::abort();
    return std::string_view(text->bytes, static_cast<std::size_t>(text->size));
}

} // namespace

salus::native::Text* salus::native::make_text(std::string bytes) { return new Builder(std::move(bytes)); }

extern "C" {

void salus_write_range(const void* slot) {
    std::cout << read_slot<salus::I32Range>(slot).text() << '\n';
}

void salus_text_retain(Text* text) {
    if (!text) return;
    std::atomic_ref count(text->references); // LLVM 헤더 ABI를 유지하며, 불멸 리터럴에는 절대 쓰지 않는다.
    if (count.load(std::memory_order_relaxed) != 0) count.fetch_add(1, std::memory_order_relaxed);
}

void salus_text_release(Text* text) {
    if (!text) return;
    std::atomic_ref count(text->references);
    if (count.load(std::memory_order_relaxed) != 0 && count.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete static_cast<Builder*>(text);
}

Text* salus_format_new() { return new Builder(); }

// LLVM이 전달한 종류 태그에 맞춰 슬롯을 읽는다. 같은 원문을 엔진마다 일관된 수치·단위·좌표 문자열로 표시하는 경계다.
void salus_format_append(Text* output, std::int32_t kind, const void* source_slot,
                         const char* label, std::int64_t size) {
    if (!output || std::atomic_ref(output->references).load(std::memory_order_relaxed) == 0) std::abort();
    auto* builder = static_cast<Builder*>(output);
    const auto name = size ? std::string_view(label, static_cast<std::size_t>(size)) : std::string_view{};
    std::string& result = builder->storage;
    switch (static_cast<FormatKind>(kind)) {
    case FormatKind::Text: {
        result += view(read_slot<const Text*>(source_slot));
        break;
    }
    case FormatKind::I32:
        result += std::to_string(read_slot<std::int32_t>(source_slot));
        if (!name.empty()) { result += ' '; result += name; }
        break;
    case FormatKind::I8:
        result += std::to_string(read_slot<std::int8_t>(source_slot));
        break;
    case FormatKind::I16:
        result += std::to_string(read_slot<std::int16_t>(source_slot));
        break;
    case FormatKind::Char:
        result += salus::encode_utf8_scalar(read_slot<std::uint32_t>(source_slot));
        break;
    case FormatKind::U8:
        result += std::to_string(read_slot<std::uint8_t>(source_slot));
        break;
    case FormatKind::U16:
        result += std::to_string(read_slot<std::uint16_t>(source_slot));
        break;
    case FormatKind::U32:
        result += std::to_string(read_slot<std::uint32_t>(source_slot));
        break;
    case FormatKind::U64:
        result += std::to_string(read_slot<std::uint64_t>(source_slot));
        break;
    case FormatKind::I64:
        result += std::to_string(read_slot<std::int64_t>(source_slot));
        if (!name.empty()) { result += ' '; result += name; }
        break;
    case FormatKind::Range:
        result += read_slot<salus::I32Range>(source_slot).text();
        break;
    case FormatKind::F32:
        result += salus::format_float32(read_slot<float>(source_slot));
        if (!name.empty()) { result += ' '; result += name; }
        break;
    case FormatKind::F64:
        result += salus::format_number(read_slot<double>(source_slot));
        if (!name.empty()) {
            result += ' ';
            result += name;
        }
        break;
    case FormatKind::Bool:
        result += (read_slot<unsigned char>(source_slot) & 1u) ? "true" : "false";
        break;
    case FormatKind::Point:
        result += salus::format_point(name, read_slot<std::array<double, 3>>(source_slot));
        break;
    case FormatKind::Affine:
        result += name;
        break;
    default:
        std::abort();
    }
    builder->sync();
}

// 구분자와 번호로 찾은 필드를 네이티브 텍스트 값으로 돌려준다. 반환값이 원본 버퍼보다 오래 살아도 내용을 쓸 수 있어야 한다.
Text* salus_text_field(const Text* value, const Text* separator, std::int32_t index) {
    const std::string_view source = view(value);
    const std::string_view split = view(separator);
    // 반환하기 전에 복사한다: 필드는 빌린 인수 바이트를 참조한다.
    return new Builder(std::string(salus::text_field(source, split, index)));
}

std::int32_t salus_text_field_count(const Text* value, const Text* separator) {
    const std::string_view source = view(value);
    const std::string_view split = view(separator);
    return salus::text_field_count(source, split);
}

std::int32_t salus_text_byte_len(const Text* value) {
    return salus::text_byte_len(view(value));
}

std::int32_t salus_text_contains_only(const Text* value, const Text* alphabet) {
    const std::string_view source = view(value);
    const std::string_view allowed = view(alphabet);
    return salus::text_contains_only(source, allowed) ? 1 : 0;
}

Text* salus_text_trim(const Text* value) {
    return new Builder(std::string(salus::text_trim(view(value))));
}

std::int32_t salus_text_contains(const Text* value, const Text* needle) {
    return salus::text_contains(view(value), view(needle)) ? 1 : 0;
}

std::int32_t salus_text_starts_with(const Text* value, const Text* prefix) {
    return salus::text_starts_with(view(value), view(prefix)) ? 1 : 0;
}

std::int32_t salus_text_ends_with(const Text* value, const Text* suffix) {
    return salus::text_ends_with(view(value), view(suffix)) ? 1 : 0;
}

Text* salus_text_replace(const Text* value, const Text* from, const Text* to) {
    return new Builder(salus::text_replace(view(value), view(from), view(to)));
}

std::int32_t salus_text_byte_at(const Text* value, std::int32_t index) {
    return salus::text_byte_at(view(value), index);
}

Text* salus_text_slice(const Text* value, std::int32_t start, std::int32_t end) {
    return new Builder(salus::text_slice(view(value), start, end));
}

std::int32_t salus_text_index_of(const Text* value, const Text* needle) {
    return salus::text_index_of(view(value), view(needle));
}

std::int32_t salus_text_parse_int_ok(const Text* value, std::int32_t scalar_kind) {
    return salus::text_parse_int_ok(view(value), scalar_kind) ? 1 : 0;
}

std::int64_t salus_text_parse_int_value(const Text* value, std::int32_t scalar_kind) {
    return salus::text_parse_int_value(view(value), scalar_kind);
}

std::int32_t salus_text_valid_code(const Text* value, std::int32_t system) {
    return salus::native::is_valid_terminology_code(view(value), system) ? 1 : 0;
}

char* salus_text_cstr_alloc(const Text* value) {
    const std::string_view sv = view(value);
    char* copy = new char[sv.size() + 1];
    if (!sv.empty()) std::memcpy(copy, sv.data(), sv.size());
    copy[sv.size()] = '\0';
    return copy;
}

void salus_text_cstr_free(char* ptr) {
    delete[] ptr;
}

Text* salus_text_from_cstr(const char* value) {
    if (!value) return new Builder(std::string{});
    const std::string_view sv(value);
    if (!salus::valid_utf8(sv)) return nullptr;
    return new Builder(std::string(sv));
}

const char* salus_rt_crypto_blake2b_hex_n(const char* data, std::int64_t len) {
    static thread_local char hex[65];
    static constexpr char kHex[] = "0123456789abcdef";
    const char* input = data ? data : "";
    const std::size_t n = len > 0 ? static_cast<std::size_t>(len) : 0u;
    std::uint8_t digest[32];
    crypto_blake2b(digest, sizeof(digest), reinterpret_cast<const std::uint8_t*>(input), n);
    for (std::size_t i = 0; i < 32; ++i) {
        hex[i * 2] = kHex[(digest[i] >> 4) & 0x0F];
        hex[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    crypto_wipe(digest, sizeof(digest));
    hex[64] = '\0';
    return hex;
}

const char* salus_rt_crypto_blake2b_hex(const char* data) {
    const char* input = data ? data : "";
    return salus_rt_crypto_blake2b_hex_n(input, static_cast<std::int64_t>(std::strlen(input)));
}

const char* salus_rt_crypto_hmac_blake2b_hex_n(const char* key, std::int64_t key_len,
                                               const char* data, std::int64_t data_len) {
    static thread_local char hex[65];
    static constexpr char kHex[] = "0123456789abcdef";
    const char* k = key ? key : "";
    const char* d = data ? data : "";
    std::uint8_t hashed_key[64] = {};
    const std::uint8_t* kptr = reinterpret_cast<const std::uint8_t*>(k);
    std::size_t klen = key_len > 0 ? static_cast<std::size_t>(key_len) : 0u;
    const std::size_t dlen = data_len > 0 ? static_cast<std::size_t>(data_len) : 0u;
    if (klen > sizeof(hashed_key)) {
        crypto_blake2b(hashed_key, sizeof(hashed_key), kptr, klen);
        kptr = hashed_key;
        klen = sizeof(hashed_key);
    }
    std::uint8_t mac[32];
    crypto_blake2b_keyed(mac, sizeof(mac),
                         kptr, klen,
                         reinterpret_cast<const std::uint8_t*>(d), dlen);
    crypto_wipe(hashed_key, sizeof(hashed_key));
    for (std::size_t i = 0; i < 32; ++i) {
        hex[i * 2] = kHex[(mac[i] >> 4) & 0x0F];
        hex[i * 2 + 1] = kHex[mac[i] & 0x0F];
    }
    crypto_wipe(mac, sizeof(mac));
    hex[64] = '\0';
    return hex;
}

const char* salus_rt_crypto_hmac_blake2b_hex(const char* key, const char* data) {
    const char* k = key ? key : "";
    const char* d = data ? data : "";
    return salus_rt_crypto_hmac_blake2b_hex_n(
        k, static_cast<std::int64_t>(std::strlen(k)),
        d, static_cast<std::int64_t>(std::strlen(d)));
}

std::int32_t salus_rt_crypto_ct_eq_n(const char* a, std::int64_t len_a,
                                     const char* b, std::int64_t len_b) {
    const char* sa = a ? a : "";
    const char* sb = b ? b : "";
    const std::size_t la = len_a > 0 ? static_cast<std::size_t>(len_a) : 0u;
    const std::size_t lb = len_b > 0 ? static_cast<std::size_t>(len_b) : 0u;
    if (la != lb) return 0;
    volatile std::uint8_t diff = 0;
    for (std::size_t i = 0; i < la; ++i) {
        diff = static_cast<std::uint8_t>(diff | (static_cast<std::uint8_t>(sa[i]) ^ static_cast<std::uint8_t>(sb[i])));
    }
    return diff == 0 ? 1 : 0;
}

std::int32_t salus_rt_crypto_ct_eq(const char* a, const char* b) {
    const char* sa = a ? a : "";
    const char* sb = b ? b : "";
    return salus_rt_crypto_ct_eq_n(
        sa, static_cast<std::int64_t>(std::strlen(sa)),
        sb, static_cast<std::int64_t>(std::strlen(sb)));
}

} // extern "C"

namespace {

void os_random_bytes(std::uint8_t* dst, std::size_t n) {
#if defined(__APPLE__)
    arc4random_buf(dst, n);
#elif defined(__linux__)
    std::size_t got = 0;
    while (got < n) {
        const ssize_t r = ::getrandom(dst + got, n - got, 0);
        if (r > 0) {
            got += static_cast<std::size_t>(r);
        } else if (r < 0 && errno == EINTR) {
            continue;
        } else {
            std::abort(); // fail-closed: never return zero-filled CSPRNG bytes
        }
    }
#else
    const int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) std::abort();
    std::size_t got = 0;
    while (got < n) {
        const ssize_t r = ::read(fd, dst + got, n - got);
        if (r > 0) {
            got += static_cast<std::size_t>(r);
        } else if (r < 0 && errno == EINTR) {
            continue;
        } else {
            ::close(fd);
            std::abort(); // fail-closed: never return zero-filled CSPRNG bytes
        }
    }
    ::close(fd);
#endif
}

} // namespace

extern "C" {

const char* salus_rt_crypto_sha256_hex_n(const char* data, std::int64_t len) {
    static thread_local char hex[65];
    const char* s = data ? data : "";
    const std::size_t n = len > 0 ? static_cast<std::size_t>(len) : 0u;
    std::uint8_t digest[32];
    salus_sha256_oneshot(reinterpret_cast<const std::uint8_t*>(s), n, digest);
    salus_sha256_to_hex(digest, sizeof(digest), hex);
    crypto_wipe(digest, sizeof(digest));
    return hex;
}

const char* salus_rt_crypto_sha256_hex(const char* data) {
    const char* s = data ? data : "";
    return salus_rt_crypto_sha256_hex_n(s, static_cast<std::int64_t>(std::strlen(s)));
}

const char* salus_rt_crypto_hmac_sha256_hex_n(const char* key, std::int64_t key_len,
                                              const char* data, std::int64_t data_len) {
    static thread_local char hex[65];
    const char* k = key ? key : "";
    const char* d = data ? data : "";
    const std::size_t klen = key_len > 0 ? static_cast<std::size_t>(key_len) : 0u;
    const std::size_t dlen = data_len > 0 ? static_cast<std::size_t>(data_len) : 0u;
    std::uint8_t mac[32];
    salus_hmac_sha256(reinterpret_cast<const std::uint8_t*>(k), klen,
                      reinterpret_cast<const std::uint8_t*>(d), dlen, mac);
    salus_sha256_to_hex(mac, sizeof(mac), hex);
    crypto_wipe(mac, sizeof(mac));
    return hex;
}

const char* salus_rt_crypto_hmac_sha256_hex(const char* key, const char* data) {
    const char* k = key ? key : "";
    const char* d = data ? data : "";
    return salus_rt_crypto_hmac_sha256_hex_n(
        k, static_cast<std::int64_t>(std::strlen(k)),
        d, static_cast<std::int64_t>(std::strlen(d)));
}

const char* salus_rt_crypto_random_hex(std::int32_t num_bytes) {
    static thread_local char hex[257];
    static constexpr char kHex[] = "0123456789abcdef";
    const std::size_t n = num_bytes <= 0 ? 0u : (num_bytes > 128 ? 128u : static_cast<std::size_t>(num_bytes));
    std::uint8_t buf[128] = {};
    if (n > 0) os_random_bytes(buf, n);
    for (std::size_t i = 0; i < n; ++i) {
        hex[i * 2] = kHex[(buf[i] >> 4) & 0x0F];
        hex[i * 2 + 1] = kHex[buf[i] & 0x0F];
    }
    crypto_wipe(buf, sizeof(buf));
    hex[n * 2] = '\0';
    return hex;
}

const char* salus_rt_crypto_uuid_v4() {
    static thread_local char out[37];
    static constexpr char kHex[] = "0123456789abcdef";
    std::uint8_t b[16] = {};
    os_random_bytes(b, sizeof(b));
    b[6] = static_cast<std::uint8_t>((b[6] & 0x0Fu) | 0x40u); // version 4
    b[8] = static_cast<std::uint8_t>((b[8] & 0x3Fu) | 0x80u); // RFC 4122 variant
    std::size_t pos = 0;
    for (std::size_t i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out[pos++] = '-';
        out[pos++] = kHex[(b[i] >> 4) & 0x0F];
        out[pos++] = kHex[b[i] & 0x0F];
    }
    crypto_wipe(b, sizeof(b));
    out[36] = '\0';
    return out;
}

static bool aead_decode_key_nonce(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    std::uint8_t key[32], std::uint8_t nonce[24]) {
    if (key_len < 0 || nonce_len < 0) return false;
    const std::size_t kl = static_cast<std::size_t>(key_len);
    const std::size_t nl = static_cast<std::size_t>(nonce_len);
    return key_hex && nonce_hex &&
           salus_sha256_from_hex(key_hex, kl, key, 32u) != 0 &&
           salus_sha256_from_hex(nonce_hex, nl, nonce, 24u) != 0;
}

static void wipe_and_clear_string(std::string& s) noexcept {
    if (!s.empty()) {
        crypto_wipe(s.data(), s.size());
        s.clear();
    }
}

struct WipeBufGuard {
    void* ptr = nullptr;
    std::size_t len = 0;
    ~WipeBufGuard() noexcept {
        if (ptr && len > 0u) crypto_wipe(ptr, len);
    }
};

struct WipeStrGuard {
    std::string& s;
    bool active = true;
    ~WipeStrGuard() noexcept {
        if (active) wipe_and_clear_string(s);
    }
};

static void aead_seal_into(
    const std::uint8_t key[32], const std::uint8_t nonce[24],
    const char* ad, std::size_t al,
    const std::uint8_t* pt, std::size_t plen,
    std::string& out_hex) {
    if ((al > 0u && !ad) || (plen > 0u && !pt)) {
        wipe_and_clear_string(out_hex);
        return;
    }
    std::string raw(16u + plen, '\0');
    WipeStrGuard raw_guard{raw};
    std::uint8_t mac[16]{};
    WipeBufGuard mac_guard{mac, sizeof(mac)};
    std::uint8_t dummy = 0u;
    const std::uint8_t* ad_ptr = (al > 0u) ? reinterpret_cast<const std::uint8_t*>(ad) : &dummy;
    const std::uint8_t* pt_ptr = (plen > 0u) ? pt : &dummy;
    std::uint8_t* ct_ptr = plen > 0u ? reinterpret_cast<std::uint8_t*>(raw.data() + 16u) : &dummy;
    crypto_aead_lock(ct_ptr, mac, key, nonce, ad_ptr, al, pt_ptr, plen);
    std::memcpy(raw.data(), mac, 16u);
    out_hex.assign((16u + plen) * 2u, '\0');
    salus_sha256_to_hex(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size(), out_hex.data());
}

static const char* aead_open_into(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* sealed_hex, std::int64_t sealed_len,
    std::string& pt_out) {
    constexpr std::size_t kMaxBytes = 16u * 1024u * 1024u;
    std::uint8_t key[32]{};
    WipeBufGuard key_guard{key, sizeof(key)};
    std::uint8_t nonce[24]{};
    WipeBufGuard nonce_guard{nonce, sizeof(nonce)};
    WipeStrGuard pt_guard{pt_out};
    if (ad_len < 0 || sealed_len < 32) {
        return "invalid_input";
    }
    const std::size_t al = static_cast<std::size_t>(ad_len);
    const std::size_t sl = static_cast<std::size_t>(sealed_len);
    if (al > kMaxBytes || (al > 0u && !ad) ||
        !aead_decode_key_nonce(key_hex, key_len, nonce_hex, nonce_len, key, nonce) ||
        !sealed_hex || sl < 32u || (sl % 2u != 0u) || (sl / 2u) > 16u + kMaxBytes) {
        return "invalid_input";
    }
    const std::size_t raw_len = sl / 2u;
    std::string raw(raw_len, '\0');
    WipeStrGuard raw_guard{raw};
    if (salus_sha256_from_hex(sealed_hex, sl, reinterpret_cast<std::uint8_t*>(raw.data()), raw_len) == 0) {
        return "invalid_input";
    }
    const std::size_t plen = raw_len - 16u;
    pt_out.assign(plen, '\0');
    std::uint8_t dummy = 0u;
    const std::uint8_t* ad_ptr = (al > 0u) ? reinterpret_cast<const std::uint8_t*>(ad) : &dummy;
    const std::uint8_t* ct_ptr = plen > 0u ? reinterpret_cast<const std::uint8_t*>(raw.data() + 16u) : &dummy;
    std::uint8_t* pt_ptr = plen > 0u ? reinterpret_cast<std::uint8_t*>(pt_out.data()) : &dummy;
    const int ok = crypto_aead_unlock(
        pt_ptr, reinterpret_cast<const std::uint8_t*>(raw.data()), key, nonce, ad_ptr, al, ct_ptr, plen);
    if (ok != 0) {
        return "auth_failed";
    }
    pt_guard.active = false;
    return nullptr;
}

const char* salus_rt_crypto_aead_seal_bytes_hex_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* pt_hex, std::int64_t pt_hex_len) {
    static thread_local std::string result;
    wipe_and_clear_string(result);
    constexpr std::size_t kMaxBytes = 16u * 1024u * 1024u;
    std::uint8_t key[32]{};
    WipeBufGuard key_guard{key, sizeof(key)};
    std::uint8_t nonce[24]{};
    WipeBufGuard nonce_guard{nonce, sizeof(nonce)};
    std::string pt;
    WipeStrGuard pt_guard{pt};
    try {
        if (ad_len < 0 || pt_hex_len < 0) return "";
        const std::size_t al = static_cast<std::size_t>(ad_len);
        const std::size_t phl = static_cast<std::size_t>(pt_hex_len);
        if (al > kMaxBytes || (al > 0u && !ad) ||
            !aead_decode_key_nonce(key_hex, key_len, nonce_hex, nonce_len, key, nonce) ||
            (phl > 0u && !pt_hex) || (phl % 2u != 0u) || (phl / 2u) > kMaxBytes) {
            return "";
        }
        const std::size_t plen = phl / 2u;
        pt.assign(plen, '\0');
        if (plen > 0u && salus_sha256_from_hex(pt_hex, phl, reinterpret_cast<std::uint8_t*>(pt.data()), plen) == 0) {
            return "";
        }
        aead_seal_into(key, nonce, ad, al, reinterpret_cast<const std::uint8_t*>(pt.data()), plen, result);
        return result.c_str();
    } catch (...) {
        wipe_and_clear_string(result);
        return "";
    }
}

const char* salus_rt_crypto_aead_seal_hex_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* pt, std::int64_t pt_len) {
    static thread_local std::string result;
    wipe_and_clear_string(result);
    constexpr std::size_t kMaxBytes = 16u * 1024u * 1024u;
    std::uint8_t key[32]{};
    WipeBufGuard key_guard{key, sizeof(key)};
    std::uint8_t nonce[24]{};
    WipeBufGuard nonce_guard{nonce, sizeof(nonce)};
    try {
        if (ad_len < 0 || pt_len < 0) return "";
        const std::size_t al = static_cast<std::size_t>(ad_len);
        const std::size_t plen = static_cast<std::size_t>(pt_len);
        if (al > kMaxBytes || (al > 0u && !ad) ||
            !aead_decode_key_nonce(key_hex, key_len, nonce_hex, nonce_len, key, nonce) ||
            plen > kMaxBytes || (plen > 0u && !pt)) {
            return "";
        }
        aead_seal_into(key, nonce, ad, al, reinterpret_cast<const std::uint8_t*>(pt), plen, result);
        return result.c_str();
    } catch (...) {
        wipe_and_clear_string(result);
        return "";
    }
}

const char* salus_rt_crypto_aead_open_bytes_hex_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* sealed_hex, std::int64_t sealed_len) {
    static thread_local std::string result;
    wipe_and_clear_string(result);
    std::string pt;
    WipeStrGuard pt_guard{pt};
    try {
        if (const char* err = aead_open_into(
                key_hex, key_len, nonce_hex, nonce_len, ad, ad_len, sealed_hex, sealed_len, pt)) {
            result = std::string("0:") + err;
            return result.c_str();
        }
        result.resize(2u + pt.size() * 2u);
        result[0] = '1';
        result[1] = ':';
        salus_sha256_to_hex(reinterpret_cast<const std::uint8_t*>(pt.data()), pt.size(), result.data() + 2u);
        return result.c_str();
    } catch (...) {
        wipe_and_clear_string(result);
        return "0:oom";
    }
}

const char* salus_rt_crypto_aead_open_str_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* sealed_hex, std::int64_t sealed_len) {
    static thread_local std::string result;
    wipe_and_clear_string(result);
    std::string pt;
    WipeStrGuard pt_guard{pt};
    try {
        if (const char* err = aead_open_into(
                key_hex, key_len, nonce_hex, nonce_len, ad, ad_len, sealed_hex, sealed_len, pt)) {
            result = std::string("0:") + err;
            return result.c_str();
        }
        const bool has_nul = (!pt.empty() && std::memchr(pt.data(), '\0', pt.size()) != nullptr);
        if (has_nul || !salus::valid_utf8(pt)) {
            result = "0:invalid_utf8";
            return result.c_str();
        }
        result = "1:";
        result.append(pt);
        return result.c_str();
    } catch (...) {
        wipe_and_clear_string(result);
        return "0:oom";
    }
}

} // extern "C"

namespace salus::native {

namespace {

bool ascii_digit_ch(char c) { return c >= '0' && c <= '9'; }

bool valid_loinc(std::string_view code) {
    if (code.size() < 3 || code[code.size() - 2] != '-' || !ascii_digit_ch(code.back())) return false;
    const auto body = code.substr(0, code.size() - 2);
    for (char c : body) if (!ascii_digit_ch(c)) return false;
    int remainder = code.back() - '0';
    bool double_digit = true;
    for (auto it = body.rbegin(); it != body.rend(); ++it) {
        int digit = *it - '0';
        if (double_digit) {
            digit *= 2;
            if (digit > 9) digit -= 9;
        }
        remainder = (remainder + digit) % 10;
        double_digit = !double_digit;
    }
    return remainder == 0;
}

bool valid_snomed(std::string_view code) {
    if (code.size() < 6 || code.size() > 18) return false;
    for (char c : code) if (!ascii_digit_ch(c)) return false;
    if (code.front() == '0') return false;
    const auto partition = code.substr(code.size() - 3, 2);
    if (partition != "00" && partition != "10") return false;
    if (partition == "10" && code.size() < 11) return false;
    static constexpr int multiply[10][10] = {
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9},
        {1, 2, 3, 4, 0, 6, 7, 8, 9, 5},
        {2, 3, 4, 0, 1, 7, 8, 9, 5, 6},
        {3, 4, 0, 1, 2, 8, 9, 5, 6, 7},
        {4, 0, 1, 2, 3, 9, 5, 6, 7, 8},
        {5, 9, 8, 7, 6, 0, 4, 3, 2, 1},
        {6, 5, 9, 8, 7, 1, 0, 4, 3, 2},
        {7, 6, 5, 9, 8, 2, 1, 0, 4, 3},
        {8, 7, 6, 5, 9, 3, 2, 1, 0, 4},
        {9, 8, 7, 6, 5, 4, 3, 2, 1, 0},
    };
    static constexpr int perm[8][10] = {
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9},
        {1, 5, 7, 6, 2, 8, 3, 0, 9, 4},
        {5, 8, 0, 3, 7, 9, 6, 1, 4, 2},
        {8, 9, 1, 6, 0, 4, 3, 5, 2, 7},
        {9, 4, 5, 3, 1, 2, 6, 8, 7, 0},
        {4, 2, 8, 6, 5, 7, 3, 9, 0, 1},
        {2, 7, 9, 3, 8, 0, 6, 4, 1, 5},
        {7, 0, 4, 6, 9, 1, 3, 2, 5, 8},
    };
    int check = 0;
    std::size_t offset = 0;
    for (auto it = code.rbegin(); it != code.rend(); ++it, ++offset) {
        check = multiply[check][perm[offset % 8][*it - '0']];
    }
    return check == 0;
}

bool valid_kcd(std::string_view code) {
    const auto size = code.size();
    if (size < 3 || size > 7 || code[0] < 'A' || code[0] > 'Z' ||
        !ascii_digit_ch(code[1]) || !ascii_digit_ch(code[2])) return false;
    if (size == 3) return true;
    if (size < 5 || code[3] != '.') return false;
    for (char c : code.substr(4)) if (!ascii_digit_ch(c)) return false;
    return true;
}

bool match_crypto_sig(salus::native::CryptoArgKind actual_res,
                      salus::native::CryptoArgKind expected_res,
                      const salus::native::BuiltinCryptoArg* args,
                      std::size_t argc,
                      std::initializer_list<salus::native::CryptoArgKind> expected_params) {
    if (actual_res != expected_res || argc != expected_params.size()) return false;
    if (argc > 0 && args == nullptr) return false;
    std::size_t i = 0;
    for (const auto expected : expected_params) {
        if (args[i].kind != expected) return false;
        if (expected == salus::native::CryptoArgKind::Text && args[i].text == nullptr) return false;
        ++i;
    }
    return true;
}

std::int64_t clamp_crypto_len(const std::string& s, std::int64_t n) {
    const std::int64_t avail = static_cast<std::int64_t>(s.size());
    if (n <= 0) return 0;
    return n > avail ? avail : n;
}

void set_crypto_text(salus::native::BuiltinCryptoResult& out, const char* s) {
    out.is_i32 = false;
    out.text = s ? s : "";
}

} // namespace

bool is_valid_terminology_code(std::string_view code, std::int32_t system) {
    if (system == 0) return valid_loinc(code);
    if (system == 1) return valid_snomed(code);
    if (system == 2) return valid_kcd(code);
    return false;
}

bool try_call_builtin_crypto_extern(std::string_view name,
                                    CryptoArgKind expected_result,
                                    const BuiltinCryptoArg* args,
                                    std::size_t argc,
                                    BuiltinCryptoResult& out) {
    using K = CryptoArgKind;
    if (name == "salus_rt_crypto_blake2b_hex_n") {
        if (!match_crypto_sig(expected_result, K::Text, args, argc, {K::Text, K::I64})) return false;
        const std::string& data = *args[0].text;
        set_crypto_text(out, salus_rt_crypto_blake2b_hex_n(data.data(), clamp_crypto_len(data, args[1].i64)));
        return true;
    }
    if (name == "salus_rt_crypto_hmac_blake2b_hex_n") {
        if (!match_crypto_sig(expected_result, K::Text, args, argc, {K::Text, K::I64, K::Text, K::I64})) return false;
        const std::string& key = *args[0].text;
        const std::string& data = *args[2].text;
        set_crypto_text(out, salus_rt_crypto_hmac_blake2b_hex_n(
            key.data(), clamp_crypto_len(key, args[1].i64),
            data.data(), clamp_crypto_len(data, args[3].i64)));
        return true;
    }
    if (name == "salus_rt_crypto_ct_eq_n") {
        if (!match_crypto_sig(expected_result, K::I32, args, argc, {K::Text, K::I64, K::Text, K::I64})) return false;
        const std::string& a = *args[0].text;
        const std::string& b = *args[2].text;
        out.is_i32 = true;
        out.i32 = salus_rt_crypto_ct_eq_n(
            a.data(), clamp_crypto_len(a, args[1].i64),
            b.data(), clamp_crypto_len(b, args[3].i64));
        return true;
    }
    if (name == "salus_rt_crypto_sha256_hex_n") {
        if (!match_crypto_sig(expected_result, K::Text, args, argc, {K::Text, K::I64})) return false;
        const std::string& data = *args[0].text;
        set_crypto_text(out, salus_rt_crypto_sha256_hex_n(data.data(), clamp_crypto_len(data, args[1].i64)));
        return true;
    }
    if (name == "salus_rt_crypto_hmac_sha256_hex_n") {
        if (!match_crypto_sig(expected_result, K::Text, args, argc, {K::Text, K::I64, K::Text, K::I64})) return false;
        const std::string& key = *args[0].text;
        const std::string& data = *args[2].text;
        set_crypto_text(out, salus_rt_crypto_hmac_sha256_hex_n(
            key.data(), clamp_crypto_len(key, args[1].i64),
            data.data(), clamp_crypto_len(data, args[3].i64)));
        return true;
    }
    if (name == "salus_rt_crypto_random_hex") {
        if (!match_crypto_sig(expected_result, K::Text, args, argc, {K::I32})) return false;
        set_crypto_text(out, salus_rt_crypto_random_hex(args[0].i32));
        return true;
    }
    if (name == "salus_rt_crypto_uuid_v4") {
        if (!match_crypto_sig(expected_result, K::Text, args, argc, {})) return false;
        set_crypto_text(out, salus_rt_crypto_uuid_v4());
        return true;
    }
    if (name == "salus_rt_crypto_aead_seal_hex_n" ||
        name == "salus_rt_crypto_aead_open_str_n" ||
        name == "salus_rt_crypto_aead_seal_bytes_hex_n" ||
        name == "salus_rt_crypto_aead_open_bytes_hex_n") {
        if (!match_crypto_sig(expected_result, K::Text, args, argc,
                              {K::Text, K::I64, K::Text, K::I64, K::Text, K::I64, K::Text, K::I64})) {
            return false;
        }
        const std::string& k = *args[0].text;
        const std::string& n = *args[2].text;
        const std::string& ad = *args[4].text;
        const std::string& p = *args[6].text;
        const auto valid_aead_len = [](const std::string& s, std::int64_t len) -> bool {
            return len >= 0 && static_cast<std::uint64_t>(len) <= static_cast<std::uint64_t>(s.size());
        };
        if (!valid_aead_len(k, args[1].i64) || !valid_aead_len(n, args[3].i64) ||
            !valid_aead_len(ad, args[5].i64) || !valid_aead_len(p, args[7].i64)) {
            const bool is_open = (name == "salus_rt_crypto_aead_open_str_n" ||
                                  name == "salus_rt_crypto_aead_open_bytes_hex_n");
            set_crypto_text(out, is_open ? "0:invalid_input" : "");
            return true;
        }
        const auto kl = args[1].i64;
        const auto nl = args[3].i64;
        const auto al = args[5].i64;
        const auto pl = args[7].i64;
        if (name == "salus_rt_crypto_aead_seal_hex_n") {
            set_crypto_text(out, salus_rt_crypto_aead_seal_hex_n(
                k.data(), kl, n.data(), nl, ad.data(), al, p.data(), pl));
        } else if (name == "salus_rt_crypto_aead_open_str_n") {
            set_crypto_text(out, salus_rt_crypto_aead_open_str_n(
                k.data(), kl, n.data(), nl, ad.data(), al, p.data(), pl));
        } else if (name == "salus_rt_crypto_aead_seal_bytes_hex_n") {
            set_crypto_text(out, salus_rt_crypto_aead_seal_bytes_hex_n(
                k.data(), kl, n.data(), nl, ad.data(), al, p.data(), pl));
        } else {
            set_crypto_text(out, salus_rt_crypto_aead_open_bytes_hex_n(
                k.data(), kl, n.data(), nl, ad.data(), al, p.data(), pl));
        }
        return true;
    }
    return false;
}

} // namespace salus::native
