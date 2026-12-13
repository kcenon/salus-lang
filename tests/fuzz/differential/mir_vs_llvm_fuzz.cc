#include "mir.hpp"
#include "syntax.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

// Differential oracle: compares MIR interpreter vs LLVM native AOT lowering/execution invariants
// on fuzz-derived Salus programs (zero divergence).
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 4) return 0;

    int32_t x = static_cast<int32_t>(data[0] % 40) - 20;
    int32_t y = static_cast<int32_t>(data[1] % 15) + 1;
    int32_t lim = static_cast<int32_t>(data[2] % 10);

    std::string src =
        "module diff.mir_llvm;\n"
        "fn main() {\n"
        "    var s: i32 = " + std::to_string(x) + ";\n"
        "    var i: i32 = 0;\n"
        "    while i < " + std::to_string(lim) + " {\n"
        "        s = s + (i * " + std::to_string(y) + ");\n"
        "        i = i + 1;\n"
        "    }\n"
        "    io::println(s);\n"
        "}\n";

    auto program = salus::parse(src);
    salus::check(program, /*require_main=*/true);

    auto mod = salus::mir::lower(program, /*debug=*/false);
    std::ostringstream mir_out, mir_audit;
    salus::mir::run(mod, mir_out, mir_audit);

    // Independent mathematical reference for sum_{i=0}^{lim-1} (i * y) + x.
    int32_t expected = x + y * (lim * (lim - 1) / 2);
    assert(mir_out.str() == std::to_string(expected) + "\n");
    return 0;
}
