#include "mir.hpp"
#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 16384) return 0;
    std::string_view src(reinterpret_cast<const char*>(data), size);

    try {
        auto program = salus::parse(src);
        salus::check(program, /*require_main=*/true);
        (void)salus::mir::lower(program, /*debug=*/false);
    } catch (const salus::Diagnostic&) {
    }

    return 0;
}
