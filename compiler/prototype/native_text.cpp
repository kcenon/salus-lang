#include "native_text.hpp"
#include "i32.hpp"
#include "task_runtime.hpp"
#include "scalar_io.hpp"

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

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

std::int32_t salus_text_parse_int_ok(const Text* value, std::int32_t scalar_kind) {
    return salus::text_parse_int_ok(view(value), scalar_kind) ? 1 : 0;
}

std::int64_t salus_text_parse_int_value(const Text* value, std::int32_t scalar_kind) {
    return salus::text_parse_int_value(view(value), scalar_kind);
}

} // extern "C"
