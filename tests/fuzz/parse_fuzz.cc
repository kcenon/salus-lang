#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 16384) return 0;
    std::string_view src(reinterpret_cast<const char*>(data), size);

    try {
        (void)salus::parse(src);
    } catch (const salus::Diagnostic&) {
    }

    try {
        std::vector<salus::Diagnostic> diags;
        (void)salus::parse_for_check(src, diags, 16);
    } catch (const salus::Diagnostic&) {
    }

    return 0;
}
