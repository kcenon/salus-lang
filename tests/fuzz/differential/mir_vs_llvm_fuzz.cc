#include "mir.hpp"
#include "syntax.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

// Differential oracle: compares AST interpreter, MIR VM, an independent C++ reference oracle,
// and in-process LLVM IR lowering in both debug and release profiles (verifying release builds
// preserve @salus_fail trap checks while omitting DWARF debug metadata).
namespace {

int32_t oracle_step(int32_t x, int32_t y) {
    if (x < 0) {
        return ((-x) * 2) / y + (x % y);
    }
    return (x * 3) / y - (x % y);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 8) return 0;

    int32_t a = static_cast<int32_t>(data[0] % 80) - 40;
    int32_t mag = static_cast<int32_t>(data[1] % 15) + 1;
    int32_t b = (data[1] & 0x80) ? -mag : mag;
    int32_t n = static_cast<int32_t>(data[2] % 9);
    int32_t sel = static_cast<int32_t>(data[3] % 4);
    uint32_t u0 = (static_cast<uint32_t>(data[4]) << 4) | (data[5] & 0x0Fu);
    uint32_t u1 = (static_cast<uint32_t>(data[5]) << 4) | (data[6] & 0x0Fu);
    uint32_t sh = static_cast<uint32_t>(data[6] % 12);
    int32_t idx = static_cast<int32_t>(data[7] % 4);

    std::string src =
        "module diff.mir_llvm;\n"
        "fn step(x: i32, y: i32) -> i32 {\n"
        "    if x < 0 { (-x * 2) / y + (x % y) } else { (x * 3) / y - (x % y) }\n"
        "}\n"
        "fn main() {\n"
        "    let arr: [i32; 4] = [" + std::to_string(a) + ", " + std::to_string(a + 1) + ", " +
        std::to_string(a - 1) + ", " + std::to_string(sel) + "];\n"
        "    var acc: i32 = " + std::to_string(a) + ";\n"
        "    var acc64: i64 = " + std::to_string(static_cast<int64_t>(a) * 100000LL) + ";\n"
        "    var i: i32 = 0;\n"
        "    while i < " + std::to_string(n) + " {\n"
        "        acc = acc + step(i - 4, " + std::to_string(b) + ");\n"
        "        acc64 = acc64 + 100000;\n"
        "        i += 1;\n"
        "    }\n"
        "    acc = acc + arr[" + std::to_string(idx) + "];\n"
        "    let u_a: u32 = " + std::to_string(u0) + ";\n"
        "    let u_b: u32 = " + std::to_string(u1) + ";\n"
        "    let sh: u32 = " + std::to_string(sh) + ";\n"
        "    let u_mix: u32 = ((u_a & u_b) ^ (u_a | (u_b >> sh))) + (u_a << sh);\n"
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
    std::ostringstream ast_out, ast_audit;
    salus::execute(program, ast_out, ast_audit, opts);

    std::ostringstream mir_out, mir_audit;
    (void)salus::mir::run(mod, mir_out, mir_audit, nullptr, opts);

    const int32_t arr[4] = {a, a + 1, a - 1, sel};
    int32_t exp_acc = a;
    int64_t exp_acc64 = static_cast<int64_t>(a) * 100000LL;
    for (int32_t i = 0; i < n; ++i) {
        exp_acc += oracle_step(i - 4, b);
        exp_acc64 += 100000LL;
    }
    exp_acc += arr[idx];
    uint32_t exp_umix = ((u0 & u1) ^ (u0 | (u1 >> sh))) + (u0 << sh);
    int32_t exp_out = (sel == 0) ? (exp_acc + 1) : (sel == 1) ? (exp_acc - 1) : (sel == 2) ? (exp_acc * 2) : exp_acc;
    std::string expected =
        std::to_string(exp_out) + "\n" + std::to_string(exp_acc64) + "\n" + std::to_string(exp_umix) + "\n";

    assert(ast_out.str() == expected);
    assert(mir_out.str() == expected);
    assert(ast_audit.str() == mir_audit.str());

    std::ostringstream ir_dbg, ir_rel;
    salus::mir::emit_llvm(mod, "diff_mir_llvm.sal", ir_dbg, /*hits=*/false, opts,
                          /*sanitize_native=*/false, nullptr, "", /*release=*/false);
    salus::mir::emit_llvm(mod, "diff_mir_llvm.sal", ir_rel, /*hits=*/false, opts,
                          /*sanitize_native=*/false, nullptr, "", /*release=*/true);

    const std::string dbg_str = ir_dbg.str();
    const std::string rel_str = ir_rel.str();
    assert(!dbg_str.empty() && !rel_str.empty());
    assert(dbg_str.find("define i32 @main(") != std::string::npos);
    assert(rel_str.find("define i32 @main(") != std::string::npos);
    // Overflow/division traps (@salus_fail) must remain enabled in release IR while !dbg metadata is stripped.
    assert(dbg_str.find("@salus_fail") != std::string::npos);
    assert(rel_str.find("@salus_fail") != std::string::npos);
    assert(dbg_str.find("!dbg") != std::string::npos);
    assert(rel_str.find("!dbg") == std::string::npos);
    return 0;
}
