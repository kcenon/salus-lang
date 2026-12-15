#include "native_text.hpp"
#include "i32.hpp"
#include "task_runtime.hpp"
#include "scalar_io.hpp"
#include "third_party/monocypher/monocypher.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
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

Text* salus_read_line() {
    // 입력을 기다리며 블록하기 전에 대기 중인 프롬프트를 표시한다.
    std::cout.flush();
    std::string line;
    if (!salus::read_text_line(salus::coop::StackTasks::input(), line)) return nullptr;
    return salus::native::make_text(std::move(line));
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

// Self-contained FIPS 180-4 SHA-256 (zero external dependencies).
void sha256_raw(const std::uint8_t* data, std::size_t len, std::uint8_t out[32]) {
    static constexpr std::uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    const auto rotr = [](std::uint32_t x, unsigned n) -> std::uint32_t {
        return (x >> n) | (x << (32u - n));
    };
    std::uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    const auto compress = [&](const std::uint8_t block[64]) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
        crypto_wipe(w, sizeof(w));
    };
    std::size_t off = 0;
    while (off + 64 <= len) {
        compress(data + off);
        off += 64;
    }
    std::uint8_t tail[128] = {};
    const std::size_t rem = len - off;
    if (rem > 0) std::memcpy(tail, data + off, rem);
    tail[rem] = 0x80u;
    const std::size_t total = rem < 56 ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(len) * 8u;
    for (int i = 0; i < 8; ++i) {
        tail[total - 8 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((bits >> (56 - i * 8)) & 0xFFu);
    }
    compress(tail);
    if (total == 128) compress(tail + 64);
    for (int i = 0; i < 8; ++i) {
        out[i * 4]     = static_cast<std::uint8_t>((h[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<std::uint8_t>((h[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<std::uint8_t>((h[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = static_cast<std::uint8_t>(h[i] & 0xFFu);
    }
    crypto_wipe(tail, sizeof(tail));
    crypto_wipe(h, sizeof(h));
}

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
    static constexpr char kHex[] = "0123456789abcdef";
    const char* s = data ? data : "";
    const std::size_t n = len > 0 ? static_cast<std::size_t>(len) : 0u;
    std::uint8_t digest[32];
    sha256_raw(reinterpret_cast<const std::uint8_t*>(s), n, digest);
    for (std::size_t i = 0; i < 32; ++i) {
        hex[i * 2] = kHex[(digest[i] >> 4) & 0x0F];
        hex[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    crypto_wipe(digest, sizeof(digest));
    hex[64] = '\0';
    return hex;
}

const char* salus_rt_crypto_sha256_hex(const char* data) {
    const char* s = data ? data : "";
    return salus_rt_crypto_sha256_hex_n(s, static_cast<std::int64_t>(std::strlen(s)));
}

const char* salus_rt_crypto_hmac_sha256_hex_n(const char* key, std::int64_t key_len,
                                              const char* data, std::int64_t data_len) {
    static thread_local char hex[65];
    static constexpr char kHex[] = "0123456789abcdef";
    const char* k = key ? key : "";
    const char* d = data ? data : "";
    const std::size_t klen = key_len > 0 ? static_cast<std::size_t>(key_len) : 0u;
    const std::size_t dlen = data_len > 0 ? static_cast<std::size_t>(data_len) : 0u;
    std::uint8_t kblock[64] = {};
    if (klen > 64) {
        sha256_raw(reinterpret_cast<const std::uint8_t*>(k), klen, kblock);
    } else if (klen > 0) {
        std::memcpy(kblock, k, klen);
    }
    std::string inner(64 + dlen, '\0');
    for (std::size_t i = 0; i < 64; ++i) inner[i] = static_cast<char>(kblock[i] ^ 0x36u);
    if (dlen > 0) std::memcpy(inner.data() + 64, d, dlen);
    std::uint8_t inner_hash[32];
    sha256_raw(reinterpret_cast<const std::uint8_t*>(inner.data()), inner.size(), inner_hash);
    std::uint8_t outer[96];
    for (std::size_t i = 0; i < 64; ++i) outer[i] = static_cast<std::uint8_t>(kblock[i] ^ 0x5cu);
    std::memcpy(outer + 64, inner_hash, 32);
    std::uint8_t mac[32];
    sha256_raw(outer, sizeof(outer), mac);
    crypto_wipe(kblock, sizeof(kblock));
    crypto_wipe(inner.data(), inner.size());
    crypto_wipe(inner_hash, sizeof(inner_hash));
    crypto_wipe(outer, sizeof(outer));
    for (std::size_t i = 0; i < 32; ++i) {
        hex[i * 2] = kHex[(mac[i] >> 4) & 0x0F];
        hex[i * 2 + 1] = kHex[mac[i] & 0x0F];
    }
    crypto_wipe(mac, sizeof(mac));
    hex[64] = '\0';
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

} // namespace

bool is_valid_terminology_code(std::string_view code, std::int32_t system) {
    if (system == 0) return valid_loinc(code);
    if (system == 1) return valid_snomed(code);
    if (system == 2) return valid_kcd(code);
    return false;
}

} // namespace salus::native
