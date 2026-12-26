#pragma once

#include "native_text.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

namespace salus::native {

// 이 태그는 참조를 셀로 이전하는 LLVM 호출에 포함된다.
enum class ArrayElement : std::int32_t { Scalar = 0, NestedArray = 1, SharedText = 2 };
enum class OwnedChild : std::int32_t { Scalar = 0, Owned = 1, SharedArray = 2, SharedText = 3 };

// 생성된 LLVM은 이 주소에서 정적으로 검사된 타입을 로드하고 저장한다.
// 텍스트 값(str, Phi, PatientId)은 Text 헤더를 가리키는 단일 ptr이다.
// LLVM이 고른 슬롯 타입에 맞춰 같은 저장 공간을 해석한다. 참조인 자식의 소유권 처리는 바깥의 요소·필드 태그가 결정한다.
union Cell {
    void* child = nullptr;
    Text* text;
    std::array<double, 3> point; // 배열, 필드, 태스크 캡처 안의 인라인 LLVM [3 x double]이다.
    std::array<std::int64_t, 3> range; // 확장된 배타적 끝값을 가진 인라인 [3 x i64]이다.
    double number;
    std::int32_t integer;
    bool boolean;

    void* handle() const {
        void* value;
        std::memcpy(&value, this, sizeof(value));
        return value;
    }
};

struct Array;
inline std::size_t add_capture_bytes(std::size_t a, std::size_t b) {
    const auto limit = std::numeric_limits<std::size_t>::max();
    return b > limit - a ? limit : a + b;
}
inline std::size_t capture_bytes(const Text* text) {
    return text ? add_capture_bytes(sizeof(Text), static_cast<std::size_t>(text->size)) : 0;
}
std::size_t capture_bytes(Array* array);
} // namespace salus::native

extern "C" salus::native::Array* salus_array_new(std::int32_t physical_count, std::int32_t element);
extern "C" void* salus_array_at(salus::native::Array* array, std::int32_t index);
extern "C" void salus_array_retain(salus::native::Array* array);
extern "C" void salus_array_release(salus::native::Array* array);
extern "C" salus::native::Array* salus_array_clone(salus::native::Array* array, std::int32_t logical_length);
extern "C" salus::native::Array* salus_array_for_write(salus::native::Array* array, std::int32_t logical_length,
                                                       std::int32_t reuse);
extern "C" void* salus_array_slice_data(salus::native::Array* array, std::int32_t offset, std::int32_t length);
extern "C" std::int32_t salus_array_slice_stride(salus::native::Array* array);
