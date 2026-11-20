#pragma once

#include "native_text.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

namespace salus::native {

// These tags are embedded in LLVM calls that transfer references into cells.
enum class ArrayElement : std::int32_t { Scalar = 0, NestedArray = 1, SharedText = 2 };
enum class OwnedChild : std::int32_t { Scalar = 0, Owned = 1, SharedArray = 2, SharedText = 3 };

// Generated LLVM loads and stores a statically checked type at this address.
// Text values (str, Phi, PatientId) are a single ptr to a Text header.
union Cell {
    void* child = nullptr;
    Text* text;
    std::array<double, 3> point; // The inline LLVM [3 x double] in arrays, fields and task captures.
    std::array<std::int64_t, 3> range; // Inline [3 x i64] with a widened exclusive stop.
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

extern "C" void salus_array_retain(salus::native::Array* array);
extern "C" void salus_array_release(salus::native::Array* array);
