#include "mir.hpp"

#include <stdexcept>

#ifdef _WIN32

// Keep the portable checker, VM and LLVM emitter available on hosts that
// don't provide the POSIX linker driver used by this prototype.
namespace salus::mir {
void build_native(const Module&, const std::string&, const std::string&, const std::string&, bool, const RunOptions&) {
    throw std::runtime_error("use emit-llvm and link the .ll file with libsalus_rt.a using clang++ on Windows");
}
} // namespace salus::mir

#else

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <system_error>
#include <utility>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace salus::mir {
namespace {
namespace fs = std::filesystem;

fs::path compiler_path(const fs::path& driver) {
    fs::path binary = driver;
    if (!driver.has_parent_path()) {
        const char* search = std::getenv("PATH");
        const std::string paths = search ? search : "";
        for (std::size_t start = 0; start <= paths.size();) {
            const auto end = paths.find(':', start);
            const fs::path candidate = fs::path(paths.substr(start, end - start)) / driver;
            if (access(candidate.c_str(), X_OK) == 0 && fs::is_regular_file(candidate)) {
                binary = candidate;
                break;
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }
    return fs::canonical(binary);
}

class BuildDirectory {
public:
    explicit BuildDirectory(const fs::path& parent) {
        auto pattern = (parent / ".salus-build-XXXXXX").string();
        if (!mkdtemp(pattern.data())) throw std::system_error(errno, std::generic_category(), "native build directory");
        path = std::move(pattern);
    }
    ~BuildDirectory() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    fs::path path;
};

void link(const fs::path& ll, const fs::path& archive, const fs::path& output) {
    const char* configured = std::getenv("SALUS_CLANGXX");
    std::vector<std::string> words{configured && *configured ? configured : "clang++",
        "-O2", "-pthread", "-Wno-override-module", ll.string(), archive.string(), "-o", output.string()};
    std::vector<char*> argv;
    for (std::string& word : words) argv.push_back(word.data());
    argv.push_back(nullptr);
    pid_t pid;
    int error = posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ);
    if (error != 0) throw std::system_error(error, std::generic_category(), "starting " + words.front());
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waiting for clang++");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("native compilation or linking failed");
}
} // namespace

void build_native(const Module& module, const std::string& source, const std::string& output,
                  const std::string& driver, bool hits, const RunOptions& options) {
    const fs::path dest = fs::absolute(output);
    const fs::path compiler = compiler_path(driver);
    const fs::path archive = compiler.parent_path() / "libsalus_rt.a";
    if (!fs::is_regular_file(archive)) throw std::runtime_error("native runtime missing: " + archive.string());
    if (fs::exists(dest) && (fs::equivalent(source, dest) || fs::equivalent(archive, dest) ||
                            fs::equivalent(compiler, dest)))
        throw std::runtime_error("output would overwrite the source, compiler or runtime");
    BuildDirectory tmp(dest.parent_path());
    const fs::path ll = tmp.path / "program.ll", bin = tmp.path / "program";
    {
        std::ofstream ir;
        ir.exceptions(std::ios::badbit | std::ios::failbit);
        ir.open(ll);
        emit_llvm(module, source, ir, hits, options);
        ir.close();
    }
    link(ll, archive, bin);
    fs::rename(bin, dest);
}

} // namespace salus::mir

#endif
