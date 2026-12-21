#include "mir.hpp"
#include "syntax.hpp"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char** environ;

// Differential oracle: compares AST interpreter, MIR VM, an independent C++ reference oracle,
// LLVM IR lowering checks, AND compiled+executed LLVM native binaries in both Debug (-O0)
// and Release (-O2) profiles across normal and trapping executions.
namespace {

namespace fs = std::filesystem;

int32_t oracle_step(int32_t x, int32_t y) {
    if (x < 0) {
        return ((-x) * 2) / y + (x % y);
    }
    return (x * 3) / y - (x % y);
}

std::string resolve_runtime_archive() {
    auto check_archive = [](const fs::path& p) -> std::string {
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) {
            fs::path canon = fs::weakly_canonical(p, ec);
            return canon.empty() ? p.string() : canon.string();
        }
        return {};
    };
    if (const char* env_rt = std::getenv("SALUS_RT_ARCHIVE"); env_rt && *env_rt) {
        if (auto found = check_archive(env_rt); !found.empty()) return found;
        std::cerr << "SALUS_RT_ARCHIVE not found: " << env_rt << "\n";
        std::abort();
    }
    if (const char* env_bin = std::getenv("SALUS_DRIVER_BIN"); env_bin && *env_bin) {
        if (auto found = check_archive(fs::path(env_bin).parent_path() / "libsalus_rt.a"); !found.empty()) {
            return found;
        }
        std::cerr << "libsalus_rt.a missing beside SALUS_DRIVER_BIN: " << env_bin << "\n";
        std::abort();
    }

    fs::path cur = fs::current_path();
    for (int up = 0; up < 4; ++up) {
        for (const char* sub : {"compiler/prototype/build/libsalus_rt.a", "compiler/prototype/build-rt/libsalus_rt.a"}) {
            if (auto found = check_archive(cur / sub); !found.empty()) return found;
        }
        if (!cur.has_parent_path() || cur.parent_path() == cur) break;
        cur = cur.parent_path();
    }
    std::cerr << "unable to locate libsalus_rt.a (set SALUS_RT_ARCHIVE or SALUS_DRIVER_BIN)\n";
    std::abort();
}

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        fs::path base = fs::temp_directory_path(ec);
        if (ec || base.empty()) base = "/tmp";
        std::string tmpl = (base / "salus-diff-fuzz-XXXXXX").string();
        if (!::mkdtemp(tmpl.data())) {
            std::cerr << "mkdtemp failed\n";
            std::abort();
        }
        path = tmpl;
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

struct ProcResult {
    int status = -1;
    std::string out;
    std::string err;
};

std::string slurp_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

ProcResult spawn_captured(const std::vector<std::string>& args, const fs::path& scratch, const char* tag) {
    const fs::path out_path = scratch / (std::string(tag) + ".stdout");
    const fs::path err_path = scratch / (std::string(tag) + ".stderr");
    const int in_fd = ::open("/dev/null", O_RDONLY);
    const int out_fd = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    const int err_fd = ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(in_fd >= 0 && out_fd >= 0 && err_fd >= 0);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in_fd, STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&fa, out_fd, STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, err_fd, STDERR_FILENO);

    std::vector<std::string> copy = args;
    std::vector<char*> argv;
    argv.reserve(copy.size() + 1);
    for (auto& s : copy) argv.push_back(s.data());
    argv.push_back(nullptr);

    pid_t pid = -1;
    const int rc = ::posix_spawnp(&pid, copy[0].c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(in_fd);
    ::close(out_fd);
    ::close(err_fd);
    assert(rc == 0);

    int wstatus = 0;
    while (::waitpid(pid, &wstatus, 0) < 0) {
        if (errno != EINTR) {
            std::cerr << "waitpid failed\n";
            std::abort();
        }
    }
    assert(!WIFSIGNALED(wstatus));
    assert(WIFEXITED(wstatus));

    ProcResult res;
    res.status = WEXITSTATUS(wstatus);
    res.out = slurp_file(out_path);
    res.err = slurp_file(err_path);
    return res;
}

ProcResult compile_and_run_ir(const fs::path& scratch, const char* profile_tag, const char* opt_flag,
                              const std::string& ir_text, const std::string& rt_archive) {
    const char* env_cxx = std::getenv("SALUS_CLANGXX");
    const std::string cxx = (env_cxx && *env_cxx) ? std::string(env_cxx) : std::string("clang++");
    const fs::path ll_path = scratch / (std::string(profile_tag) + ".ll");
    const fs::path exe_path = scratch / (std::string(profile_tag) + ".bin");
    {
        std::ofstream ir_out(ll_path, std::ios::binary | std::ios::trunc);
        ir_out << ir_text;
        ir_out.close();
        assert(ir_out.good());
    }
    const ProcResult comp = spawn_captured(
        {cxx, opt_flag, "-Wno-override-module", "-x", "ir", ll_path.string(),
         "-x", "none", rt_archive, "-pthread", "-ldl", "-o", exe_path.string()},
        scratch,
        (std::string(profile_tag) + "_cc").c_str());
    if (comp.status != 0) {
        std::cerr << "native IR compile failed (" << opt_flag << "):\n" << comp.err << "\n";
        std::abort();
    }
    return spawn_captured({exe_path.string()}, scratch, profile_tag);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 8) return 0;

    static const std::string rt_archive = resolve_runtime_archive();

    const uint8_t mode = static_cast<uint8_t>(data[7] % 8u);
    const bool trap_div_zero = (mode == 6u);
    const bool trap_oob = (mode == 7u);
    const bool expected_trap = trap_div_zero || trap_oob;

    int32_t a = static_cast<int32_t>(data[0] % 80) - 40;
    int32_t mag = static_cast<int32_t>(data[1] % 15) + 1;
    int32_t b = trap_div_zero ? 0 : ((data[1] & 0x80) ? -mag : mag);
    int32_t n = trap_div_zero ? std::max<int32_t>(1, static_cast<int32_t>(data[2] % 9))
                              : static_cast<int32_t>(data[2] % 9);
    int32_t sel = static_cast<int32_t>(data[3] % 4);
    uint32_t u0 = (static_cast<uint32_t>(data[4]) << 4) | (data[5] & 0x0Fu);
    uint32_t u1 = (static_cast<uint32_t>(data[5]) << 4) | (data[6] & 0x0Fu);
    uint32_t sh = static_cast<uint32_t>(data[6] % 12);
    int32_t idx = trap_oob ? static_cast<int32_t>(4 + (data[7] % 3)) : static_cast<int32_t>(data[7] % 4);

    std::string src =
        "module diff.mir_llvm;\n"
        "fn step(x: i32, y: i32) -> i32 {\n"
        "    if x < 0 { (-x * 2) / y + (x % y) } else { (x * 3) / y - (x % y) }\n"
        "}\n"
        "fn pick(arr: [i32; 4], idx: i32) -> i32 {\n"
        "    arr[idx]\n"
        "}\n"
        "fn main() {\n"
        "    let arr: [i32; 4] = [" + std::to_string(a) + ", " + std::to_string(a + 1) + ", " +
        std::to_string(a - 1) + ", " + std::to_string(sel) + "];\n"
        "    var acc: i32 = " + std::to_string(a) + ";\n"
        "    var acc64: i64 = " + std::to_string(static_cast<int64_t>(a) * 100000LL) + ";\n"
        "    io::println(acc);\n"
        "    var i: i32 = 0;\n"
        "    while i < " + std::to_string(n) + " {\n"
        "        acc = acc + step(i - 4, " + std::to_string(b) + ");\n"
        "        acc64 = acc64 + 100000;\n"
        "        i += 1;\n"
        "    }\n"
        "    acc = acc + pick(arr, " + std::to_string(idx) + ");\n"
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
    bool ast_trapped = false;
    try {
        salus::execute(program, ast_out, ast_audit, opts);
    } catch (const salus::Diagnostic& d) {
        if (d.code != "E_RUNTIME") {
            std::cerr << "unexpected AST diagnostic: [" << d.code << "] " << d.message << "\n";
            std::abort();
        }
        ast_trapped = true;
    }

    std::ostringstream mir_out, mir_audit;
    bool mir_trapped = false;
    try {
        (void)salus::mir::run(mod, mir_out, mir_audit, nullptr, opts);
    } catch (const salus::Diagnostic& d) {
        if (d.code != "E_RUNTIME") {
            std::cerr << "unexpected MIR diagnostic: [" << d.code << "] " << d.message << "\n";
            std::abort();
        }
        mir_trapped = true;
    }

    assert(ast_trapped == expected_trap);
    assert(mir_trapped == expected_trap);
    assert(ast_out.str() == mir_out.str());
    assert(ast_audit.str() == mir_audit.str());

    if (!expected_trap) {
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
            std::to_string(a) + "\n" + std::to_string(exp_out) + "\n" +
            std::to_string(exp_acc64) + "\n" + std::to_string(exp_umix) + "\n";
        assert(ast_out.str() == expected);
    }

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
    // Overflow/division/bounds traps (@salus_fail) must remain enabled in release IR while !dbg metadata is stripped.
    assert(dbg_str.find("@salus_fail") != std::string::npos);
    assert(rel_str.find("@salus_fail") != std::string::npos);
    assert(dbg_str.find("!dbg") != std::string::npos);
    assert(rel_str.find("!dbg") == std::string::npos);

    // Compile and execute real LLVM native binaries in both Debug (-O0) and Release (-O3, matching
    // `salus build --release`) for bounded arithmetic/array/branch fuzzer templates, asserting
    // output/exit/panic parity across AST, MIR, and Native.
    TempDir scratch;
    const ProcResult nat_dbg = compile_and_run_ir(scratch.path, "dbg", "-O0", dbg_str, rt_archive);
    const ProcResult nat_rel = compile_and_run_ir(scratch.path, "rel", "-O3", rel_str, rt_archive);

    if (expected_trap) {
        assert(nat_dbg.status != 0);
        assert(nat_rel.status != 0);
        assert(nat_dbg.out == ast_out.str());
        assert(nat_rel.out == ast_out.str());
        assert(nat_dbg.err.find("[E_RUNTIME]") != std::string::npos);
        assert(nat_rel.err.find("[E_RUNTIME]") != std::string::npos);
    } else {
        assert(nat_dbg.status == 0);
        assert(nat_rel.status == 0);
        assert(nat_dbg.out == ast_out.str());
        assert(nat_rel.out == ast_out.str());
        assert(nat_dbg.err.empty());
        assert(nat_rel.err.empty());
    }
    return 0;
}
