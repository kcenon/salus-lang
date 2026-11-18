#pragma once

#include "native_text.hpp"

#include <array>
#include <cstdint>
#include <cstring>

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
} // namespace salus::native

extern "C" void salus_array_retain(salus::native::Array* array);
extern "C" void salus_array_release(salus::native::Array* array);
