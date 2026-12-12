#pragma once

#include <cstdint>
#include <string>
#include <type_traits>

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

enum class FormatKind : std::int32_t { Text = 0, I32 = 1, F64 = 2, Bool = 3, Point = 4, Affine = 5, Range = 6, U8 = 7, U16 = 8, U32 = 9, I64 = 10, F32 = 11, U64 = 12 };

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
}
