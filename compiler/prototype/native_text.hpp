#pragma once

#include <cstdint>
#include <type_traits>

namespace salus::native {

// The single LLVM `ptr` value of str, Phi and PatientId points at this header.
// Read-only LLVM literals carry references == 0 and are never freed; dynamic
// text produced by the format builder, io::read_line or text::field starts at 1.
struct Text {
    std::uint64_t references;
    const char* bytes;
    std::int64_t size;
};
static_assert(std::is_standard_layout_v<Text>);

enum class FormatKind : std::int32_t { Text = 0, I32 = 1, F64 = 2, Bool = 3, Point = 4, Affine = 5, Range = 6 };

} // namespace salus::native

extern "C" {
void salus_text_retain(salus::native::Text* text);
void salus_text_release(salus::native::Text* text);
salus::native::Text* salus_format_new();
void salus_format_append(salus::native::Text* output, std::int32_t kind, const void* source_slot,
                         const char* label, std::int64_t size);

// io::read_line(): flushes program stdout, then reads one UTF-8 line from
// standard input. Returns an owned dynamic text (empty at end of input), or
// null when the line cannot be read; the caller raises the panic.
salus::native::Text* salus_read_line();
// text::field(value, separator, index): an owned dynamic copy of the field.
salus::native::Text* salus_text_field(const salus::native::Text* value, const salus::native::Text* separator,
                                      std::int32_t index);
// Borrowed operands, scalar results (contains_only yields 0 or 1).
std::int32_t salus_text_field_count(const salus::native::Text* value, const salus::native::Text* separator);
std::int32_t salus_text_byte_len(const salus::native::Text* value);
std::int32_t salus_text_contains_only(const salus::native::Text* value, const salus::native::Text* alphabet);
}
