#pragma once

#include <cstdint>
#include <type_traits>

namespace salus::native {

// The single LLVM `ptr` value of str, Phi and PatientId points at this header.
// Read-only LLVM literals carry references == 0 and are never freed; dynamic
// text produced by the format builder starts at 1.
struct Text {
    std::uint64_t references;
    const char* bytes;
    std::int64_t size;
};
static_assert(std::is_standard_layout_v<Text>);

enum class FormatKind : std::int32_t { Text = 0, I32 = 1, F64 = 2, Bool = 3, Point = 4, Affine = 5 };

} // namespace salus::native

extern "C" {
void salus_text_retain(salus::native::Text* text);
void salus_text_release(salus::native::Text* text);
salus::native::Text* salus_format_new();
void salus_format_append(salus::native::Text* output, std::int32_t kind, const void* source_slot,
                         const char* label, std::int64_t size);
}
