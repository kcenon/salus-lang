#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace salus::native {

struct Text { const char* bytes; std::int64_t size; };

// Generated LLVM loads and stores a statically checked type at this address.
union Cell {
    void* child = nullptr;
    Text text;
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
