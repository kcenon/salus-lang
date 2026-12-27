#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

namespace salus::native {
struct Array;
struct Object;
} // namespace salus::native

namespace salus::native {

// str, Phi, PatientId의 단일 LLVM `ptr` 값은 이 헤더를 가리킨다.
// 읽기 전용 LLVM 리터럴은 references == 0을 가지며 해제되지 않는다. 형식 빌더, io::read_line 또는
// text::field가 만든 동적 텍스트는 1에서 시작한다.
// LLVM 호출과 네이티브 런타임이 공유하는 헤더다. 필드 배치가 달라지면 생성된 코드도 함께 바뀌어야 한다.
struct Text {
    std::uint64_t references;
    const char* bytes;
    std::int64_t size;
};
static_assert(std::is_standard_layout_v<Text>);
Text* make_text(std::string bytes);
bool is_valid_terminology_code(std::string_view code, std::int32_t system);

enum class FormatKind : std::int32_t { Text = 0, I32 = 1, F64 = 2, Bool = 3, Point = 4, Affine = 5, Range = 6, U8 = 7, U16 = 8, U32 = 9, I64 = 10, F32 = 11, U64 = 12, I8 = 13, I16 = 14, Char = 15 };

enum class CryptoArgKind { Text, I64, I32 };

struct BuiltinCryptoArg {
    CryptoArgKind kind = CryptoArgKind::Text;
    const std::string* text = nullptr;
    std::int64_t i64 = 0;
    std::int32_t i32 = 0;
};

struct BuiltinCryptoResult {
    bool is_i32 = false;
    std::string text{};
    std::int32_t i32 = 0;
};

bool try_call_builtin_crypto_extern(std::string_view name,
                                    CryptoArgKind expected_result,
                                    const BuiltinCryptoArg* args,
                                    std::size_t argc,
                                    BuiltinCryptoResult& out);

} // namespace salus::native

extern "C" {
void salus_text_retain(salus::native::Text* text);
void salus_text_release(salus::native::Text* text);
salus::native::Text* salus_format_new();
void salus_format_append(salus::native::Text* output, std::int32_t kind, const void* source_slot,
                         const char* label, std::int64_t size);

// io::read_line(): 프로그램 stdout을 플러시한 뒤 표준 입력에서 UTF-8 한 줄을 읽는다.
// 소유한 동적 텍스트를 반환하며(입력 끝에서는 빈 텍스트),
// 줄을 읽을 수 없으면 null을 반환한다. 패닉은 호출자가 일으킨다.
salus::native::Text* salus_read_line();
// text::field(value, separator, index): 필드의 소유된 동적 복사본이다.
salus::native::Text* salus_text_field(const salus::native::Text* value, const salus::native::Text* separator,
                                      std::int32_t index);
// 피연산자는 빌리고 결과는 스칼라다(contains_only는 0 또는 1을 낸다).
std::int32_t salus_text_field_count(const salus::native::Text* value, const salus::native::Text* separator);
std::int32_t salus_text_byte_len(const salus::native::Text* value);
std::int32_t salus_text_contains_only(const salus::native::Text* value, const salus::native::Text* alphabet);
std::int32_t salus_text_parse_int_ok(const salus::native::Text* value, std::int32_t scalar_kind);
std::int64_t salus_text_parse_int_value(const salus::native::Text* value, std::int32_t scalar_kind);
std::int32_t salus_text_valid_code(const salus::native::Text* value, std::int32_t system);

const char* salus_rt_crypto_blake2b_hex_n(const char* data, std::int64_t len);
const char* salus_rt_crypto_hmac_blake2b_hex_n(const char* key, std::int64_t key_len,
                                               const char* data, std::int64_t data_len);
std::int32_t salus_rt_crypto_ct_eq_n(const char* a, std::int64_t len_a,
                                     const char* b, std::int64_t len_b);
const char* salus_rt_crypto_sha256_hex_n(const char* data, std::int64_t len);
const char* salus_rt_crypto_hmac_sha256_hex_n(const char* key, std::int64_t key_len,
                                              const char* data, std::int64_t data_len);
const char* salus_rt_crypto_random_hex(std::int32_t num_bytes);
const char* salus_rt_crypto_uuid_v4();
const char* salus_rt_crypto_aead_seal_hex_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* pt, std::int64_t pt_len);
const char* salus_rt_crypto_aead_open_str_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* sealed_hex, std::int64_t sealed_len);
const char* salus_rt_crypto_aead_seal_bytes_hex_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* pt_hex, std::int64_t pt_hex_len);
const char* salus_rt_crypto_aead_open_bytes_hex_n(
    const char* key_hex, std::int64_t key_len,
    const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len,
    const char* sealed_hex, std::int64_t sealed_len);

// Pinned heap Secret<T> runtime primitives (CL-43).
salus::native::Object* salus_secret_from_text(salus::native::Text* text, std::int32_t wipe_source);
salus::native::Object* salus_secret_from_bytes(salus::native::Object* bytes_obj);
salus::native::Object* salus_secret_from_u8_array(salus::native::Array* arr, std::int32_t len);
salus::native::Object* salus_secret_from_raw(void* staging_ptr, std::int64_t len);
std::int32_t salus_secret_ct_eq(const salus::native::Object* a, const salus::native::Object* b);
std::int32_t salus_secret_byte_len(const salus::native::Object* secret);
std::int32_t salus_secret_try_mlock(salus::native::Object* secret);

// Wiped C-string marshaling for Secret<str>, Secret<Bytes>, PatientId, and crypto FFI keys.
char* salus_secret_cstr_alloc(const salus::native::Object* secret);
char* salus_text_secret_cstr_alloc(const salus::native::Text* value);
std::int64_t salus_secret_cstr_len(const char* ptr);
std::int32_t salus_secret_cstr_has_nul(const char* ptr);
void salus_secret_cstr_free(char* ptr);

// Quarantine inspection hooks for -O3 release wipe verification tests (inactive by default).
void salus_rt_secret_quarantine_begin();
std::uint64_t salus_rt_secret_quarantine_count();
std::uint64_t salus_rt_secret_quarantine_last_addr();
std::int64_t salus_rt_secret_quarantine_last_size();
std::int32_t salus_rt_secret_quarantine_any_nonzero();
void salus_rt_secret_quarantine_end();
std::uint64_t salus_rt_secret_cstr_wipe_count();
std::int32_t salus_rt_secret_cstr_quarantine_any_nonzero();

// Normalized PatientId runtime primitives.
salus::native::Text* salus_patient_id_normalize(const salus::native::Text* raw);
std::int32_t salus_patient_id_ct_eq(const salus::native::Text* a, const salus::native::Text* b);
std::int32_t salus_patient_id_is_empty(const salus::native::Text* a);

// Zeroized-FFI crypto wrappers taking wiped Secret/PatientId C-string buffers.
const char* salus_rt_crypto_hmac_blake2b_secret(const char* key_cstr, const char* data, std::int64_t data_len);
const char* salus_rt_crypto_hmac_blake2b_bytes_secret(const char* key_cstr, const char* data, std::int64_t data_len);
const char* salus_rt_crypto_hmac_sha256_secret(const char* key_cstr, const char* data, std::int64_t data_len);
const char* salus_rt_crypto_hmac_sha256_bytes_secret(const char* key_cstr, const char* data, std::int64_t data_len);
const char* salus_rt_crypto_aead_seal_hex_secret(
    const char* key_cstr, const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len, const char* pt, std::int64_t pt_len);
const char* salus_rt_crypto_aead_open_str_secret(
    const char* key_cstr, const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len, const char* sealed_hex, std::int64_t sealed_len);
const char* salus_rt_crypto_aead_seal_bytes_hex_secret(
    const char* key_cstr, const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len, const char* pt_hex, std::int64_t pt_hex_len);
const char* salus_rt_crypto_aead_open_bytes_hex_secret(
    const char* key_cstr, const char* nonce_hex, std::int64_t nonce_len,
    const char* ad, std::int64_t ad_len, const char* sealed_hex, std::int64_t sealed_len);
const char* salus_rt_crypto_pseudonymize_pid_secret(const char* key_cstr, const char* pid_cstr);
}
