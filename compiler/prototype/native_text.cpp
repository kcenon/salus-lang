#include "native_text.hpp"
#include "scalar_io.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

namespace {

using salus::native::FormatKind;
using salus::native::Text;

// Every dynamic text header is the base of a builder that owns its bytes.
struct Builder : Text {
    std::string storage;
    Builder() : Text{1, nullptr, 0} { sync(); }
    void sync() {
        bytes = storage.data();
        size = static_cast<std::int64_t>(storage.size());
    }
};

// The emitter passes the address of a typed LLVM slot; copy its representation
// without imposing a C++ effective type or alignment on the source.
template<class T>
T read_slot(const void* address) {
    T value;
    std::memcpy(&value, address, sizeof(value));
    return value;
}

} // namespace

extern "C" {

void salus_text_retain(Text* text) {
    if (text && text->references != 0) ++text->references;
}

void salus_text_release(Text* text) {
    if (!text || text->references == 0) return; // Null or immortal literal.
    if (--text->references == 0) delete static_cast<Builder*>(text);
}

Text* salus_format_new() { return new Builder(); }

void salus_format_append(Text* output, std::int32_t kind, const void* source_slot,
                         const char* label, std::int64_t size) {
    if (!output || output->references == 0) std::abort(); // Only builders are appendable.
    auto* builder = static_cast<Builder*>(output);
    const auto name = size ? std::string_view(label, static_cast<std::size_t>(size)) : std::string_view{};
    std::string& result = builder->storage;
    switch (static_cast<FormatKind>(kind)) {
    case FormatKind::Text: {
        const Text& source = *read_slot<const Text*>(source_slot);
        result.append(source.bytes, static_cast<std::size_t>(source.size));
        break;
    }
    case FormatKind::I32:
        result += std::to_string(read_slot<std::int32_t>(source_slot));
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

} // extern "C"
