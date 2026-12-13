#include "analysis.hpp"
#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 16384) return 0;
    std::string_view src(reinterpret_cast<const char*>(data), size);

    try {
        auto program = salus::parse(src);
        try {
            salus::check(program, /*require_main=*/false);
        } catch (const salus::Diagnostic&) {
        }
        std::vector<salus::Diagnostic> diags;
        salus::detail::collect_diagnostics(program, /*require_main=*/false, 16, diags);
    } catch (const salus::Diagnostic&) {
    }

    return 0;
}
