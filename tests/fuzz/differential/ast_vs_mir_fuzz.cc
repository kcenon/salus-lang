#include "mir.hpp"
#include "syntax.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

// Differential oracle: generates valid Salus arithmetic/control-flow/match programs from fuzz bytes
// and asserts zero divergence between AST interpreter (salus::execute) and MIR interpreter (salus::mir::run).
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 4) return 0;

    int32_t a = static_cast<int32_t>(data[0] % 50) - 25;
    int32_t b = static_cast<int32_t>(data[1] % 20) + 1;
    int32_t n = static_cast<int32_t>(data[2] % 12);
    int32_t sel = static_cast<int32_t>(data[3] % 3);

    std::string src =
        "module diff.ast_mir;\n"
        "fn step(x: i32, y: i32) -> i32 {\n"
        "    if x < 0 { -x + y } else { (x * 3) / y }\n"
        "}\n"
        "fn main() {\n"
        "    var acc: i32 = " + std::to_string(a) + ";\n"
        "    for i in 0.." + std::to_string(n) + " {\n"
        "        acc = acc + step(i, " + std::to_string(b) + ");\n"
        "    }\n"
        "    let out: i32 = match " + std::to_string(sel) + " {\n"
        "        0 => acc + 1,\n"
        "        1 => acc - 1,\n"
        "        _ => acc * 2,\n"
        "    };\n"
        "    io::println(out);\n"
        "}\n";

    auto program = salus::parse(src);
    salus::check(program, /*require_main=*/true);

    std::ostringstream ast_out, ast_audit;
    salus::execute(program, ast_out, ast_audit);

    auto mod = salus::mir::lower(program, /*debug=*/false);
    std::ostringstream mir_out, mir_audit;
    salus::mir::run(mod, mir_out, mir_audit);

    assert(ast_out.str() == mir_out.str());
    assert(ast_audit.str() == mir_audit.str());
    return 0;
}
