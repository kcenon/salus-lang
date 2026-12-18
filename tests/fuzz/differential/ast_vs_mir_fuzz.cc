#include "mir.hpp"
#include "syntax.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

// Differential oracle: generates Salus programs covering i32 (/ and %), i64, u32 bitwise/shifts,
// arrays, loops, match, and contracts from fuzz bytes and asserts identical behavior (outputs,
// audit trail, or matching Diagnostic code) between the AST interpreter and MIR VM.
namespace {

struct EngineResult {
    bool panicked = false;
    std::string diag_code;
    std::string out;
    std::string audit;
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 8) return 0;

    int32_t a = static_cast<int32_t>(data[0] % 80) - 40;
    int32_t mag = static_cast<int32_t>(data[1] % 16) + 1;
    // Every 16th pattern permits a zero divisor or out-of-bounds index/shift to fuzz matching runtime traps.
    bool allow_trap = (data[1] & 0x0F) == 0x0F;
    int32_t b = (allow_trap && (data[2] & 1) == 0) ? 0 : ((data[1] & 0x80) ? -mag : mag);
    int32_t n = static_cast<int32_t>(data[2] % 9);
    int32_t sel = static_cast<int32_t>(data[3] % 4);
    uint32_t u0 = (static_cast<uint32_t>(data[4]) << 4) | (data[5] & 0x0Fu);
    uint32_t u1 = (static_cast<uint32_t>(data[5]) << 4) | (data[6] & 0x0Fu);
    uint32_t sh = static_cast<uint32_t>(allow_trap ? (data[6] % 34) : (data[6] % 16));
    int32_t idx = static_cast<int32_t>(allow_trap ? (data[7] % 6) : (data[7] % 4));

    std::string src =
        "module diff.ast_mir;\n"
        "fn step(x: i32, y: i32) -> i32\n"
        "pre(x >= -100 && x <= 100)\n"
        "post(res: res >= -400 && res <= 400)\n"
        "{\n"
        "    if x < 0 { (-x * 2) / y + (x % y) } else { (x * 3) / y - (x % y) }\n"
        "}\n"
        "fn main() {\n"
        "    let arr: [i32; 4] = [" + std::to_string(a) + ", " + std::to_string(a + 1) + ", " +
        std::to_string(a - 1) + ", " + std::to_string(sel) + "];\n"
        "    var acc: i32 = " + std::to_string(a) + ";\n"
        "    var acc64: i64 = " + std::to_string(static_cast<int64_t>(a) * 100000LL) + ";\n"
        "    for i in 0.." + std::to_string(n) + " {\n"
        "        acc = acc + step(i - 3, " + std::to_string(b) + ");\n"
        "        acc64 = acc64 + 100000;\n"
        "    }\n"
        "    var j: i32 = 0;\n"
        "    while j < 2 {\n"
        "        acc = acc + arr[" + std::to_string(idx) + "];\n"
        "        j += 1;\n"
        "    }\n"
        "    let u_a: u32 = " + std::to_string(u0) + ";\n"
        "    let u_b: u32 = " + std::to_string(u1) + ";\n"
        "    let sh: u32 = " + std::to_string(sh) + ";\n"
        "    let u_mix: u32 = ((u_a & u_b) ^ (u_a | (u_b >> sh))) + (u_a << (sh % 8));\n"
        "    let out: i32 = match " + std::to_string(sel) + " {\n"
        "        0 => acc + 1,\n"
        "        1 => acc - 1,\n"
        "        2 => acc * 2,\n"
        "        _ => acc,\n"
        "    };\n"
        "    io::println(out);\n"
        "    io::println(acc64);\n"
        "    io::println(u_mix);\n"
        "}\n";

    auto program = salus::parse(src);
    salus::check(program, /*require_main=*/true);
    auto mod = salus::mir::lower(program, /*debug=*/false);

    salus::RunOptions opts{};

    EngineResult ast_res;
    try {
        std::ostringstream ast_out, ast_audit;
        salus::execute(program, ast_out, ast_audit, opts);
        ast_res.out = ast_out.str();
        ast_res.audit = ast_audit.str();
    } catch (const salus::Diagnostic& d) {
        ast_res.panicked = true;
        ast_res.diag_code = d.code;
    }

    EngineResult mir_res;
    try {
        std::ostringstream mir_out, mir_audit;
        (void)salus::mir::run(mod, mir_out, mir_audit, nullptr, opts);
        mir_res.out = mir_out.str();
        mir_res.audit = mir_audit.str();
    } catch (const salus::Diagnostic& d) {
        mir_res.panicked = true;
        mir_res.diag_code = d.code;
    }

    assert(ast_res.panicked == mir_res.panicked);
    if (ast_res.panicked) {
        assert(ast_res.diag_code == mir_res.diag_code);
    } else {
        assert(ast_res.out == mir_res.out);
        assert(ast_res.audit == mir_res.audit);
    }
    return 0;
}
