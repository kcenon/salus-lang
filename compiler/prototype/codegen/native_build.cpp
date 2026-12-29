#include "mir.hpp"
#include "cli_file.hpp"
#include "modules.hpp"
#include "native_object.hpp"
#include "replay_fingerprint.hpp"
#include "scalar_io.hpp"
#include "spatial.hpp"

#include <stdexcept>

#ifdef _WIN32

// POSIX-only v0.x/v1 platform policy (see docs/adr/adr-013-posix-v1-platform-policy.md).
namespace salus::mir {
void build_native(const Module&, const std::string&, const std::string&, const std::string&, bool, const RunOptions&, bool,
                  const NativeRecording*, bool, const std::string&, const std::string&,
                  const std::vector<std::string>&, const BuildBackendOptions&, const std::string&) {
    throw std::runtime_error("native build targets POSIX hosts only (see ADR-013; use WSL2 or Linux Docker)");
}
std::vector<std::string> resolve_kcenon_adapters_for_sources(const std::vector<std::string>&,
                                                             bool,
                                                             const BuildBackendOptions&) {
    return {};
}
std::vector<std::string> resolve_native_kcenon_adapters(const Module&, const BuildBackendOptions&) {
    return {};
}
bool matches_host_release(const Module&, const std::string&, const std::string&, std::string_view,
                          const BuildBackendOptions&) {
    throw std::runtime_error("release comparison targets POSIX hosts only (see ADR-013)");
}
int run_native_exec(const Module&, const std::string&, const std::string&, bool, const RunOptions&,
                    const std::vector<std::string>&, const std::optional<std::string>&,
                    const BuildBackendOptions&) {
    throw std::runtime_error("native run targets POSIX hosts only (see ADR-013)");
}
NativeTestOutput run_native_test(const Module&, const std::string&, const std::string&, const std::string&, const RunOptions&, bool) {
    throw std::runtime_error("native tests target POSIX hosts only (see ADR-013)");
}
NativeReplLibrary::NativeReplLibrary(const Module&, void*, Dispatch, Write, Read, Panic, CheckCall,
                                     NewObject, DropObject, bool, bool) {
    throw std::runtime_error("native REPL targets POSIX hosts only (macOS arm64 and Linux; see ADR-013)");
}
NativeReplLibrary::~NativeReplLibrary() = default;
void NativeReplLibrary::call(Index, std::int32_t, const NativeReplValue*, NativeReplValue*) const {
    throw std::logic_error("native REPL library is unavailable");
}
void NativeReplLibrary::destroy(Index, std::int32_t, native::Object*) const {
    throw std::logic_error("native REPL library is unavailable");
}
} // namespace salus::mir

#else

#include <algorithm>
#include <array>
#include <sstream>
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <spawn.h>
#include <sys/stat.h>
#include <system_error>
#include <utility>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace salus::mir {
namespace {
namespace fs = std::filesystem;

fs::path compiler_path(const fs::path& driver) {
    return salus::modules::resolve_self_executable(driver);
}

fs::path resolve_obj_cache_dir(const std::string& cache_dir_override) {
    if (!cache_dir_override.empty()) return fs::path(cache_dir_override);
    if (const char* env_cache = std::getenv("SALUS_CACHE_DIR"); env_cache && *env_cache) {
        return fs::path(env_cache) / "obj-cache";
    }
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg) {
        return fs::path(xdg) / "salus" / "obj-cache";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return fs::path(home) / ".cache" / "salus" / "obj-cache";
    }
    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path(ec);
    return (ec ? fs::path("/tmp") : tmp) / ("salus-obj-cache-" + std::to_string(getuid()));
}

bool ensure_trusted_cache_dir(const fs::path& dir) {
    std::error_code ec;
    struct stat st{};
    if (::lstat(dir.c_str(), &st) != 0) {
        if (errno != ENOENT) return false;
        fs::create_directories(dir, ec);
        if (ec) return false;
        (void)::chmod(dir.c_str(), 0700);
        if (::lstat(dir.c_str(), &st) != 0) return false;
    }
    if (!S_ISDIR(st.st_mode)) return false;
    if (st.st_uid != getuid()) return false;
    if ((st.st_mode & 0022) != 0) return false;
    return true;
}

bool is_trusted_cache_file(const fs::path& file) {
    struct stat st{};
    if (::lstat(file.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) return false;
    if (st.st_uid != getuid()) return false;
    if ((st.st_mode & 0022) != 0) return false;
    return true;
}

bool store_cache_obj_atomic(const fs::path& cache_dir, const fs::path& src_obj, const fs::path& dst_obj) {
    if (!ensure_trusted_cache_dir(cache_dir)) return false;
    const auto bytes = cli::read_file(src_obj.string());
    if (!bytes) return false;
    std::string tmpl = (cache_dir / ".salus-stage-XXXXXX").string();
    const int fd = ::mkstemp(tmpl.data());
    if (fd < 0) return false;
    (void)::fchmod(fd, 0600);
    bool ok = true;
    const char* ptr = bytes->data();
    std::size_t rem = bytes->size();
    while (rem > 0) {
        const ssize_t n = ::write(fd, ptr, rem);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        ptr += n;
        rem -= static_cast<std::size_t>(n);
    }
    if (::close(fd) != 0) ok = false;
    if (!ok || ::rename(tmpl.c_str(), dst_obj.c_str()) != 0) {
        (void)::unlink(tmpl.c_str());
        return false;
    }
    return true;
}

std::string abi_headers_digest(const fs::path& stdlib_root) {
    const fs::path abi_dir = stdlib_root / "runtime" / "abi";
    std::error_code ec;
    if (!fs::is_directory(abi_dir, ec) || ec) return {};
    std::vector<fs::path> headers;
    for (const auto& entry : fs::directory_iterator(abi_dir, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".h") {
            headers.push_back(entry.path());
        }
        ec.clear();
    }
    std::sort(headers.begin(), headers.end());
    std::string manifest;
    for (const auto& h : headers) {
        if (const auto content = cli::read_file(h.string())) {
            manifest += h.filename().string();
            manifest.push_back('\0');
            manifest += replay::source_digest(*content);
            manifest.push_back('\n');
        }
    }
    return manifest.empty() ? std::string{} : replay::source_digest(manifest);
}

std::string stdlib_shims_digest(const fs::path& stdlib_dir) {
    std::error_code ec;
    if (!fs::is_directory(stdlib_dir, ec) || ec) return {};
    std::vector<fs::path> sources;
    for (const auto& entry : fs::directory_iterator(stdlib_dir, ec)) {
        if (entry.is_regular_file(ec)) {
            const auto ext = entry.path().extension();
            if (ext == ".c" || ext == ".h") sources.push_back(entry.path());
        }
        ec.clear();
    }
    std::sort(sources.begin(), sources.end());
    std::string manifest;
    for (const auto& src : sources) {
        if (const auto content = cli::read_file(src.string())) {
            manifest += src.filename().string();
            manifest.push_back('\0');
            manifest += replay::source_digest(*content);
            manifest.push_back('\n');
        }
    }
    return manifest.empty() ? std::string{} : replay::source_digest(manifest);
}

std::string resolve_tool_identity(const std::string& tool) {
    fs::path resolved;
    std::error_code ec;
    const fs::path raw(tool);
    if (raw.has_parent_path()) {
        if (fs::is_regular_file(raw, ec) && !ec) {
            const fs::path canon = fs::canonical(raw, ec);
            resolved = (!ec && !canon.empty()) ? canon : raw;
        }
    } else if (const char* path_env = std::getenv("PATH"); path_env && *path_env) {
        const std::string paths(path_env);
        for (std::size_t start = 0; start <= paths.size();) {
            const auto end = paths.find(':', start);
            const fs::path cand = fs::path(paths.substr(start, end - start)) / raw;
            if (fs::is_regular_file(cand, ec) && !ec && ::access(cand.c_str(), X_OK) == 0) {
                const fs::path canon = fs::canonical(cand, ec);
                resolved = (!ec && !canon.empty()) ? canon : cand;
                break;
            }
            ec.clear();
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }
    if (resolved.empty()) return tool;
    struct stat st{};
    if (::stat(resolved.c_str(), &st) == 0) {
        return resolved.string() + "@" + std::to_string(static_cast<long long>(st.st_size)) + ":" +
               std::to_string(static_cast<long long>(st.st_mtime));
    }
    return resolved.string();
}

volatile sig_atomic_t g_native_exec_child_pid = 0;

void forward_native_exec_signal(int sig) {
    const int saved_errno = errno;
    const pid_t child = static_cast<pid_t>(g_native_exec_child_pid);
    if (child > 0) {
        (void)::kill(child, sig);
    }
    errno = saved_errno;
}

struct NativeExecSignalGuard {
    struct sigaction prev_int{};
    struct sigaction prev_term{};
    sigset_t prev_mask{};
    bool masked = false;
    bool has_int = false;
    bool has_term = false;

    NativeExecSignalGuard() {
        sigset_t block;
        sigemptyset(&block);
        sigaddset(&block, SIGINT);
        sigaddset(&block, SIGTERM);
        masked = (::sigprocmask(SIG_BLOCK, &block, &prev_mask) == 0);
    }
    void arm(pid_t child) {
        g_native_exec_child_pid = static_cast<sig_atomic_t>(child);
        struct sigaction sa{};
        sa.sa_handler = forward_native_exec_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        has_int = (::sigaction(SIGINT, &sa, &prev_int) == 0);
        has_term = (::sigaction(SIGTERM, &sa, &prev_term) == 0);
        if (masked) {
            (void)::sigprocmask(SIG_SETMASK, &prev_mask, nullptr);
            masked = false;
        }
    }
    ~NativeExecSignalGuard() {
        g_native_exec_child_pid = 0;
        if (has_int) (void)::sigaction(SIGINT, &prev_int, nullptr);
        if (has_term) (void)::sigaction(SIGTERM, &prev_term, nullptr);
        if (masked) (void)::sigprocmask(SIG_SETMASK, &prev_mask, nullptr);
    }
};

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

void check_spawn(int error, const char* what) {
    if (error != 0) throw std::system_error(error, std::generic_category(), what);
}

class FileActions {
public:
    FileActions() { check_spawn(posix_spawn_file_actions_init(&actions), "native compiler file actions"); }
    ~FileActions() { posix_spawn_file_actions_destroy(&actions); }
    FileActions(const FileActions&) = delete;
    FileActions& operator=(const FileActions&) = delete;
    posix_spawn_file_actions_t actions;
};

bool target_is_apple(std::string_view target_triple) {
    if (!target_triple.empty()) {
        return target_triple.find("apple") != std::string_view::npos ||
               target_triple.find("darwin") != std::string_view::npos;
    }
#if defined(__APPLE__)
    return true;
#else
    return false;
#endif
}

bool target_matches_host(std::string_view target_triple) {
    if (target_triple.empty()) return true;
#if defined(__APPLE__) && (defined(__aarch64__) || defined(__arm64__))
    return target_triple == "aarch64-apple-darwin" || target_triple == "arm64-apple-darwin" ||
           target_triple.starts_with("aarch64-apple-darwin") || target_triple.starts_with("arm64-apple-darwin");
#elif defined(__APPLE__) && defined(__x86_64__)
    return target_triple == "x86_64-apple-darwin" || target_triple.starts_with("x86_64-apple-darwin");
#elif defined(__linux__) && defined(__x86_64__)
    return target_triple == "x86_64-unknown-linux-gnu" || target_triple == "x86_64-linux-gnu" ||
           target_triple == "x86_64-pc-linux-gnu";
#elif defined(__linux__) && (defined(__aarch64__) || defined(__arm64__))
    return target_triple == "aarch64-unknown-linux-gnu" || target_triple == "aarch64-linux-gnu";
#else
    return false;
#endif
}

[[noreturn]] void throw_spawn_error(int error, std::string_view tool, std::string_view env_var) {
    if (error == ENOENT) {
        throw std::runtime_error("compiler tool not found on PATH: " + std::string(tool) +
                                 " (install Clang/LLVM or set " + std::string(env_var) + ")");
    }
    throw std::system_error(error, std::generic_category(), "starting " + std::string(tool));
}

std::string link_prereq_hint(const std::vector<std::string>& extra_flags) {
    std::string hint;
    if (std::find(extra_flags.begin(), extra_flags.end(), "-lsqlite3") != extra_flags.end()) {
        hint += " (ensure SQLite3 library/headers are installed: -lsqlite3 / sqlite3.h)";
    }
    if (std::find(extra_flags.begin(), extra_flags.end(), "-lssl") != extra_flags.end() ||
        std::find(extra_flags.begin(), extra_flags.end(), "-lcrypto") != extra_flags.end()) {
        hint += " (ensure OpenSSL 3 library/headers are installed or set OPENSSL_ROOT_DIR)";
    }
    return hint;
}

bool rt_coverage_enabled() noexcept {
    const char* v = std::getenv("SALUS_RT_COVERAGE");
    return v && std::string_view(v) == "1";
}

// 생성한 LLVM과 이 실행기에 맞는 런타임 아카이브를 함께 연결한다. 새니타이저 옵션도 링크에 전달해야 실행 시 검사 코드가 동작한다.
void link(const fs::path& ll, const fs::path& archive, const fs::path& output, bool sanitize,
          const fs::path& companion = {}, bool release = false,
          const std::string& target_triple = {}, const std::string& sysroot = {},
          const std::vector<std::string>& extra_flags = {}) {
    const char* configured = std::getenv("SALUS_CLANGXX");
    std::vector<std::string> words{configured && *configured ? configured : "clang++"};
    if (!target_triple.empty()) words.push_back("--target=" + target_triple);
    if (!sysroot.empty()) words.push_back("--sysroot=" + sysroot);
    const bool cov_rt = !sanitize && !release && target_triple.empty() && !archive.empty() && rt_coverage_enabled();
    if (sanitize) {
        words.push_back("-O1");
        // REPL IR에는 Darwin의 dsymutil이 수집할 디버그 정보가 없다.
        if (!archive.empty()) words.push_back("-g");
        words.insert(words.end(), {"-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                                   "-fno-omit-frame-pointer"});
    } else if (release) {
        words.insert(words.end(), {"-O3", "-fPIE", "-fstack-protector-strong"});
        if (target_is_apple(target_triple)) {
            // 링크 뒤 strip만 하면 임시 오브젝트 경로·시각이 LC_UUID와 서명에 남을 수 있다.
            words.insert(words.end(), {"-Wl,-dead_strip", "-Wl,-S"});
        } else {
            words.insert(words.end(), {"-pie", "-Wl,--gc-sections", "-Wl,-z,relro,-z,now", "-Wl,-z,noexecstack", "-s"});
        }
    } else if (cov_rt) {
        words.insert(words.end(), {"-O0", "-fprofile-instr-generate"});
    } else {
        words.push_back("-O2");
    }
    if (archive.empty()) words.insert(words.end(), {"-shared", "-fPIC"});
    words.insert(words.end(), {"-pthread", "-ffp-contract=off", "-Wno-override-module", ll.string()});
    if (!archive.empty()) words.push_back(archive.string());
    if (!companion.empty()) words.push_back(companion.string());
    for (const std::string& flag : extra_flags) words.push_back(flag);
    words.insert(words.end(), {"-o", output.string()});
    std::vector<char*> argv;
    for (std::string& word : words) argv.push_back(word.data());
    argv.push_back(nullptr);
    std::optional<FileActions> files;
    if (archive.empty()) {
        // Clang 진단이 보호 대상인 프롬프트·모듈 리터럴을 생성 IR에서 인용할 수 있다.
        files.emplace();
        for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO})
            check_spawn(posix_spawn_file_actions_addopen(&files->actions, fd, "/dev/null",
                                                        fd == STDIN_FILENO ? O_RDONLY : O_WRONLY, 0),
                        "native REPL compiler stream");
    }
    pid_t pid;
    int error = posix_spawnp(&pid, argv[0], files ? &files->actions : nullptr, nullptr, argv.data(), environ);
    if (error != 0) throw_spawn_error(error, words.front(), "SALUS_CLANGXX");
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waiting for clang++");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("native compilation or linking failed" + link_prereq_hint(extra_flags));
}

void compile_ll_to_obj(const fs::path& ll, const fs::path& obj_o, bool sanitize, bool release,
                       const std::string& target_triple, const std::string& sysroot) {
    const char* configured = std::getenv("SALUS_CLANGXX");
    std::vector<std::string> words{configured && *configured ? configured : "clang++", "-c"};
    if (!target_triple.empty()) words.push_back("--target=" + target_triple);
    if (!sysroot.empty()) words.push_back("--sysroot=" + sysroot);
    if (sanitize) {
        words.insert(words.end(), {"-O1", "-g", "-fsanitize=address,undefined",
                                   "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"});
    } else if (release) {
        words.insert(words.end(), {"-O3", "-fPIE", "-fstack-protector-strong"});
    } else {
        words.push_back("-O2");
    }
    words.insert(words.end(), {"-ffp-contract=off", "-Wno-override-module", ll.string(), "-o", obj_o.string()});
    std::vector<char*> argv;
    for (std::string& word : words) argv.push_back(word.data());
    argv.push_back(nullptr);
    pid_t pid;
    const int error = posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ);
    if (error != 0) throw_spawn_error(error, words.front(), "SALUS_CLANGXX");
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waiting for clang++");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("native LLVM IR compilation failed");
}
class FileDescriptor {
public:
    explicit FileDescriptor(int fd) : fd(fd) {}
    FileDescriptor(FileDescriptor&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
    ~FileDescriptor() {
        if (fd >= 0) close(fd);
    }
    int fd;
};

FileDescriptor anonymous_file(const fs::path& name) {
    FileDescriptor file(open(name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
    if (file.fd < 0) throw std::system_error(errno, std::generic_category(), "native test temporary file");
    if (unlink(name.c_str()) != 0)
        throw std::system_error(errno, std::generic_category(), "native test temporary file");
    if (file.fd <= STDERR_FILENO) {
        FileDescriptor moved(fcntl(file.fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1));
        if (moved.fd < 0) throw std::system_error(errno, std::generic_category(), "native test temporary file");
        return moved;
    }
    return file;
}

void write_all(int fd, const std::string& data) {
    for (std::size_t done = 0; done < data.size();) {
        const std::size_t chunk = std::min<std::size_t>(data.size() - done, std::size_t{1} << 20);
        const ssize_t n = pwrite(fd, data.data() + done, chunk, static_cast<off_t>(done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0)
            throw std::system_error(n < 0 ? errno : EIO, std::generic_category(), "writing native test input");
        done += static_cast<std::size_t>(n);
    }
}

std::string read_all(int fd) {
    std::string data;
    char buffer[4096];
    for (;;) {
        const ssize_t n = pread(fd, buffer, sizeof buffer, static_cast<off_t>(data.size()));
        if (n == 0) return data;
        if (n > 0)
            data.append(buffer, static_cast<std::size_t>(n));
        else if (errno != EINTR)
            throw std::system_error(errno, std::generic_category(), "reading native test output");
    }
}

#if defined(__APPLE__) || defined(__linux__)
extern "C" native::Text* repl_text_literal(const char* bytes, std::int64_t size) {
    return native::make_text(std::string(bytes, size));
}

extern "C" std::int32_t repl_text_equal(const char* a, std::int64_t an, const char* b, std::int64_t bn) {
    return std::string_view(a, an) == std::string_view(b, bn);
}
#endif

// 자식의 입력·표준 출력·표준 오류를 분리해 네이티브 테스트의 결과와 감사·진단을 각각 비교할 수 있게 한다.
int run_child(const fs::path& program, int in, int out, int err) {
    FileActions files;
    check_spawn(posix_spawn_file_actions_adddup2(&files.actions, in, STDIN_FILENO), "native test stdin");
    check_spawn(posix_spawn_file_actions_adddup2(&files.actions, out, STDOUT_FILENO), "native test stdout");
    check_spawn(posix_spawn_file_actions_adddup2(&files.actions, err, STDERR_FILENO), "native test stderr");
    std::string path = program.string();
    char* argv[] = {path.data(), nullptr};
    pid_t pid;
    check_spawn(posix_spawn(&pid, path.c_str(), &files.actions, nullptr, argv, environ), "starting native test");
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waiting for native test");
    }
    if (WIFSIGNALED(status)) throw std::runtime_error("native test terminated by a signal");
    if (!WIFEXITED(status) || WEXITSTATUS(status) > 1)
        throw std::runtime_error("native test exited with an unexpected status");
    return WEXITSTATUS(status);
}

std::optional<fs::path> find_repo_root(const fs::path& compiler) {
    fs::path cur = compiler.parent_path();
    for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
        std::error_code ec;
        if (fs::is_directory(cur / "runtime" / "adapters", ec) &&
            fs::is_directory(cur / "stdlib" / "salus", ec)) {
            return cur;
        }
        const fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return std::nullopt;
}

fs::path trim_env_path(const char* env_val) {
    std::string raw(env_val);
    while (raw.size() > 1 && (raw.back() == '/' || raw.back() == '\\')) raw.pop_back();
    return fs::path(raw).lexically_normal();
}

bool has_stdlib_and_abi(const fs::path& dir) {
    std::error_code ec;
    return !dir.empty() &&
           fs::is_directory(dir / "stdlib" / "salus", ec) && !ec &&
           fs::is_directory(dir / "runtime" / "abi", ec) && !ec;
}

std::optional<fs::path> find_stdlib_root(const fs::path& compiler, const fs::path& invoked_compiler = {}) {
    if (const char* env_dir = std::getenv("SALUS_STDLIB_DIR"); env_dir && *env_dir) {
        const fs::path p = trim_env_path(env_dir);
        for (const fs::path& cand : {p, p / "share" / "salus", p.parent_path(), p.parent_path().parent_path()}) {
            if (has_stdlib_and_abi(cand)) return cand;
        }
    }
    if (const char* home_dir = std::getenv("SALUS_HOME"); home_dir && *home_dir) {
        const fs::path p = trim_env_path(home_dir);
        for (const fs::path& cand : {p / "share" / "salus", p}) {
            if (has_stdlib_and_abi(cand)) return cand;
        }
    }
    if (auto repo = find_repo_root(compiler)) return repo;
    for (const fs::path& bin : {compiler, invoked_compiler}) {
        if (bin.empty() || !bin.has_parent_path()) continue;
        fs::path cur = bin.parent_path();
        for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
            if (has_stdlib_and_abi(cur / "share" / "salus")) return cur / "share" / "salus";
            if (has_stdlib_and_abi(cur)) return cur;
            const fs::path parent = cur.parent_path();
            if (parent == cur) break;
            cur = parent;
        }
    }
    if (const char* xdg_data = std::getenv("XDG_DATA_HOME"); xdg_data && *xdg_data) {
        const fs::path cand = trim_env_path(xdg_data) / "salus";
        if (has_stdlib_and_abi(cand)) return cand;
    }
    if (const char* user_home = std::getenv("HOME"); user_home && *user_home) {
        const fs::path cand = trim_env_path(user_home) / ".local" / "share" / "salus";
        if (has_stdlib_and_abi(cand)) return cand;
    }
    for (const char* sys_dir : {"/usr/local/share/salus",
                                "/usr/local/lib/salus/share/salus",
                                "/opt/homebrew/share/salus",
                                "/usr/share/salus"}) {
        const fs::path cand(sys_dir);
        if (has_stdlib_and_abi(cand)) return cand;
    }
    return std::nullopt;
}

fs::path find_runtime_archive(const fs::path& compiler, const fs::path& invoked_compiler,
                              bool sanitize_native, const std::string& target_triple, bool release = false) {
    const bool use_cov = !sanitize_native && !release && target_triple.empty() && rt_coverage_enabled();
    const char* archive_name = sanitize_native ? "libsalus_rt_sanitized.a"
                                               : (use_cov ? "libsalus_rt_cov.a" : "libsalus_rt.a");
    std::error_code ec;
    auto first_existing = [&](const std::vector<fs::path>& candidates) -> std::optional<fs::path> {
        for (const auto& cand : candidates) {
            if (!cand.empty() && fs::is_regular_file(cand, ec) && !ec) return cand;
            ec.clear();
        }
        return std::nullopt;
    };

    if (!target_triple.empty()) {
        std::vector<fs::path> cross_candidates;
        for (const fs::path& bin : {compiler, invoked_compiler}) {
            if (bin.empty() || !bin.has_parent_path()) continue;
            const fs::path bin_dir = bin.parent_path();
            const fs::path prefix = bin_dir.parent_path();
            cross_candidates.push_back(bin_dir / "lib" / target_triple / archive_name);
            cross_candidates.push_back(prefix / "lib" / "salus" / target_triple / archive_name);
            cross_candidates.push_back(prefix / "lib" / target_triple / archive_name);
        }
        if (const auto found = first_existing(cross_candidates)) return *found;
        if (!target_matches_host(target_triple)) {
            const fs::path primary_cross = compiler.parent_path() / "lib" / target_triple / archive_name;
            throw std::runtime_error("cross-target runtime missing: " + primary_cross.string() +
                                     " (install or provide libsalus_rt.a for target " + target_triple +
                                     " under SALUS_HOME/lib/salus/" + target_triple + "/)");
        }
    }

    auto search_host = [&](const char* name) -> std::optional<fs::path> {
        std::vector<fs::path> candidates;
        for (const fs::path& bin : {compiler, invoked_compiler}) {
            if (bin.empty() || !bin.has_parent_path()) continue;
            const fs::path bin_dir = bin.parent_path();
            const fs::path prefix = bin_dir.parent_path();
            candidates.push_back(bin_dir / name);
            candidates.push_back(prefix / "lib" / "salus" / name);
            candidates.push_back(prefix / "lib" / name);
            candidates.push_back(prefix / "lib64" / "salus" / name);
            candidates.push_back(prefix / "lib64" / name);
        }
        if (const char* home_dir = std::getenv("SALUS_HOME"); home_dir && *home_dir) {
            const fs::path base = trim_env_path(home_dir);
            candidates.push_back(base / "bin" / name);
            candidates.push_back(base / "lib" / "salus" / name);
            candidates.push_back(base / "lib" / name);
        }
        if (const char* user_home = std::getenv("HOME"); user_home && *user_home) {
            candidates.push_back(trim_env_path(user_home) / ".local" / "lib" / "salus" / name);
        }
        for (const char* sys_dir : {"/usr/local/lib/salus", "/usr/local/lib",
                                    "/opt/homebrew/lib/salus", "/opt/homebrew/lib", "/usr/lib/salus"}) {
            candidates.push_back(fs::path(sys_dir) / name);
        }
        return first_existing(candidates);
    };
    if (const auto found = search_host(archive_name)) return *found;
    if (use_cov) {
        if (const auto fallback = search_host("libsalus_rt.a")) return *fallback;
    }

    const fs::path primary = compiler.parent_path() / archive_name;
    const char* hint = sanitize_native
                           ? " (install or provide libsalus_rt_sanitized.a alongside salus or under SALUS_HOME/lib/salus/)"
                           : " (install or provide libsalus_rt.a alongside salus or under SALUS_HOME/lib/salus/)";
    throw std::runtime_error("native runtime missing: " + primary.string() + hint);
}

bool has_link_flag_containing(const std::vector<std::string>& flags, std::string_view needle) {
    for (const auto& f : flags) {
        if (f.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::vector<std::string> detect_stdlib_domains_from_sources(const std::vector<std::string>& sources) {
    std::vector<std::string> domains;
    auto add = [&](const char* name) {
        if (std::find(domains.begin(), domains.end(), name) == domains.end()) domains.emplace_back(name);
    };
    auto match_salus_file = [](const std::string& norm, const char* file) {
        const std::string suffix = std::string("/salus/") + file;
        const std::string rel = std::string("salus/") + file;
        return norm.ends_with(suffix) || norm == rel;
    };
    for (const auto& src : sources) {
        std::string norm = src;
        std::replace(norm.begin(), norm.end(), '\\', '/');
        if (match_salus_file(norm, "pool.sal")) add("pool");
        else if (match_salus_file(norm, "framing.sal")) add("container");
        else if (match_salus_file(norm, "log.sal") || match_salus_file(norm, "audit.sal")) add("observability");
        else if (match_salus_file(norm, "db.sal")) add("database");
        else if (match_salus_file(norm, "http.sal") || match_salus_file(norm, "tls.sal")) add("network");
        else if (match_salus_file(norm, "dicom.sal")) add("pacs");
    }
    return domains;
}

std::vector<std::string> detect_stdlib_domains(const Module& module) {
    return detect_stdlib_domains_from_sources(module.sources);
}

std::string openssl_lib_dir(const std::string& prefix) {
    if (prefix.empty()) return {};
    std::error_code ec;
    const fs::path lib = fs::path(prefix) / "lib";
    if (fs::is_directory(lib, ec)) return lib.string();
    const fs::path lib64 = fs::path(prefix) / "lib64";
    if (fs::is_directory(lib64, ec)) return lib64.string();
    return {};
}

std::string find_openssl_prefix() {
    if (const char* env_root = std::getenv("OPENSSL_ROOT_DIR"); env_root && *env_root) {
        std::error_code ec;
        const fs::path p(env_root);
        if (fs::is_directory(p / "include", ec) && !openssl_lib_dir(p.string()).empty()) return p.string();
    }
    for (const char* cand : {"/opt/homebrew/opt/openssl@3", "/usr/local/opt/openssl@3"}) {
        std::error_code ec;
        if (fs::is_directory(fs::path(cand) / "include", ec) && fs::is_directory(fs::path(cand) / "lib", ec))
            return cand;
    }
    return {};
}

void compile_c_shim(const fs::path& src_c, const fs::path& obj_o, const fs::path& repo_root,
                    const std::string& target_triple, const std::string& sysroot, bool sanitize, bool release,
                    const std::string& extra_include = {}) {
    const char* configured = std::getenv("SALUS_CC");
    std::vector<std::string> words{configured && *configured ? configured : "clang"};
    if (!target_triple.empty()) words.push_back("--target=" + target_triple);
    if (!sysroot.empty()) words.push_back("--sysroot=" + sysroot);
    const bool cov_shim = !sanitize && !release && target_triple.empty() && rt_coverage_enabled();
    words.insert(words.end(), {"-std=c99", "-c",
                               (sanitize || cov_shim) ? "-O1" : (release ? "-O3" : "-O2"),
                               (sanitize || cov_shim) ? "-Wframe-larger-than=16384" : "-Wframe-larger-than=8192",
                               "-I" + (repo_root / "runtime" / "abi").string(),
                               "-I" + repo_root.string()});
    if (sanitize) {
        words.insert(words.end(), {"-fsanitize=address,undefined", "-fno-sanitize-recover=all"});
    } else if (release) {
        words.insert(words.end(), {"-fPIE", "-fstack-protector-strong", "-D_FORTIFY_SOURCE=2"});
    } else if (cov_shim) {
        words.insert(words.end(), {"-fprofile-instr-generate", "-fcoverage-mapping"});
    }
    if (!extra_include.empty()) words.push_back("-I" + extra_include);
    words.insert(words.end(), {src_c.string(), "-o", obj_o.string()});
    std::vector<char*> argv;
    for (std::string& w : words) argv.push_back(w.data());
    argv.push_back(nullptr);
    pid_t pid;
    const int err = posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ);
    if (err != 0) throw_spawn_error(err, words.front(), "SALUS_CC");
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waiting for C shim compiler");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        const std::string fname = src_c.filename().string();
        std::string hint;
        if (fname.find("db") != std::string::npos || fname.find("sqlite") != std::string::npos) {
            hint = " (ensure SQLite3 development headers are installed: sqlite3.h)";
        } else if (fname.find("tls") != std::string::npos || fname.find("http") != std::string::npos ||
                   fname.find("pacs") != std::string::npos || fname.find("crypto") != std::string::npos) {
            hint = " (ensure OpenSSL development headers are installed or set OPENSSL_ROOT_DIR)";
        }
        throw std::runtime_error("failed to compile standalone stdlib shim: " + src_c.string() + hint);
    }
}

struct KcenonAdapterSpec {
    const char* name;
    const char* adapter_archive;
    std::array<const char*, 8> dep_archives;
    std::size_t dep_count;
    bool override_weak;
    bool sqlite_link;
    bool openssl_link;
    bool crypto_link;
    bool icu_link;
};

const KcenonAdapterSpec* find_kcenon_adapter_spec(std::string_view name) {
    static constexpr std::array<KcenonAdapterSpec, 6> specs = {{
        {
            "pool",
            "libsalus_rt_kcenon_pool.a",
            {{"lib/libthread_system.a", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}},
            1,
            true, false, false, false, false,
        },
        {
            "container",
            "libsalus_rt_kcenon_container.a",
            {{"libcontainer_system.a", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}},
            1,
            false, false, false, false, false,
        },
        {
            "observability",
            "libsalus_rt_kcenon_observability.a",
            {{"liblogger_system.a", "libmonitoring_system.a", "libthread_system.a", nullptr, nullptr, nullptr, nullptr, nullptr}},
            3,
            false, false, false, true, false,
        },
        {
            "database",
            "libsalus_rt_kcenon_db.a",
            {{"libdatabase.a", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr}},
            1,
            false, true, false, false, false,
        },
        {
            "network",
            "libsalus_rt_kcenon_net.a",
            {{"libkcenon_network_facade.a", "libkcenon_network_http.a", "libkcenon_network_ws.a",
              "libkcenon_network_tls.a", "libkcenon_network.a", "libkcenon_network_core.a",
              "libkcenon_network_integration.a", "libkcenon_network_backend_os.a"}},
            8,
            false, false, true, false, false,
        },
        {
            "pacs",
            "libsalus_rt_kcenon_pacs.a",
            {{"libsalus_pacs_dimse.a", "libsalus_pacs_bridge_hl7.a", "libpacs_encoding.a",
              "libpacs_core.a", "libcontainer_system.a", "libthread_system.a", nullptr, nullptr}},
            6,
            false, false, true, false, true,
        },
    }};
    for (const auto& spec : specs) {
        if (name == spec.name) return &spec;
    }
    return nullptr;
}

std::string trim_ascii(std::string_view s) {
    std::size_t begin = 0;
    while (begin < s.size() && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r' || s[begin] == '\n')) ++begin;
    std::size_t end = s.size();
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) --end;
    return std::string(s.substr(begin, end - begin));
}

std::vector<std::string> expand_kcenon_adapters(const std::vector<std::string>& raw) {
    static constexpr std::array<const char*, 6> all_adapters = {
        "pool", "container", "observability", "database", "network", "pacs",
    };
    std::vector<std::string> expanded;
    std::set<std::string> seen;
    auto push_one = [&](const std::string& token) {
        if (!find_kcenon_adapter_spec(token)) {
            throw std::runtime_error(
                "unknown kcenon adapter '" + token +
                "' (available: container, database, network, observability, pacs, pool)");
        }
        if (seen.insert(token).second) expanded.push_back(token);
    };
    for (const auto& item : raw) {
        std::size_t pos = 0;
        while (pos <= item.size()) {
            const auto comma = item.find(',', pos);
            const std::size_t next = comma == std::string::npos ? item.size() : comma;
            const std::string token = trim_ascii(std::string_view(item).substr(pos, next - pos));
            if (!token.empty()) {
                if (token == "all") {
                    for (const char* name : all_adapters) push_one(name);
                } else {
                    push_one(token);
                }
            }
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    if (!raw.empty() && expanded.empty()) {
        throw std::runtime_error(
            "empty kcenon adapter specification (expected adapter names or all)");
    }
    if (expanded.empty()) expanded.emplace_back("pool");
    return expanded;
}

fs::path resolve_kcenon_prefix(const std::optional<fs::path>& repo_root,
                               const std::optional<fs::path>& stdlib_root,
                               const BuildBackendOptions& backend,
                               bool sanitize_native) {
    if (!backend.kcenon_prefix.empty()) return fs::path(backend.kcenon_prefix);
    if (const char* env_prefix = std::getenv("SALUS_KCENON_PREFIX"); env_prefix && *env_prefix) {
        return fs::path(env_prefix);
    }
    std::error_code ec;
    if (repo_root) {
        if (sanitize_native) {
            const fs::path asan_build = *repo_root / ".salus-build" / "kcenon-build-asan";
            if (fs::is_directory(asan_build, ec) && !ec) return asan_build;
        }
        return *repo_root / ".salus-build" / "kcenon-build";
    }
    if (stdlib_root) {
        const fs::path installed_kcenon = *stdlib_root / "kcenon";
        if (fs::is_directory(installed_kcenon, ec) && !ec) return installed_kcenon;
        if (sanitize_native) {
            const fs::path asan_build = *stdlib_root / ".salus-build" / "kcenon-build-asan";
            if (fs::is_directory(asan_build, ec) && !ec) return asan_build;
        }
        const fs::path local_build = *stdlib_root / ".salus-build" / "kcenon-build";
        if (fs::is_directory(local_build, ec) && !ec) return local_build;
    }
    throw std::runtime_error(
        "--backend kcenon requires a pre-built kcenon adapter prefix "
        "(pass --kcenon-prefix DIR or set SALUS_KCENON_PREFIX)");
}

std::optional<fs::path> find_archive_in_prefix(const fs::path& prefix, std::string_view rel_or_name) {
    std::error_code ec;
    const fs::path direct = prefix / rel_or_name;
    if (fs::is_regular_file(direct, ec) && !ec) return direct;

    const fs::path filename = fs::path(rel_or_name).filename();
    std::vector<fs::path> matches;
    for (fs::recursive_directory_iterator it(prefix, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code file_ec;
        if (it->is_regular_file(file_ec) && !file_ec && it->path().filename() == filename) {
            matches.push_back(it->path());
        }
    }
    if (matches.empty()) return std::nullopt;
    std::sort(matches.begin(), matches.end());
    return matches.front();
}

std::string find_icu_lib_dir() {
    for (const char* cand : {"/opt/homebrew/opt/icu4c/lib", "/usr/local/opt/icu4c/lib"}) {
        std::error_code ec;
        if (fs::is_directory(fs::path(cand), ec) && !ec) return cand;
    }
    return {};
}

void append_archive_link_flags(std::vector<std::string>& out, const fs::path& archive,
                               bool force_load, std::string_view target_triple) {
    if (!force_load) {
        out.push_back(archive.string());
        return;
    }
    if (target_is_apple(target_triple)) {
        out.push_back("-Wl,-force_load," + archive.string());
    } else {
        out.insert(out.end(), {"-Wl,--whole-archive", archive.string(), "-Wl,--no-whole-archive"});
    }
}

std::map<std::string, std::vector<std::string>> read_kcenon_link_manifest(const fs::path& prefix) {
    std::map<std::string, std::vector<std::string>> sections;
    const fs::path manifest_path = prefix / "salus-kcenon-links.v1";
    std::error_code ec;
    if (!fs::is_regular_file(manifest_path, ec) || ec) return sections;

    const auto text = cli::read_file(manifest_path.string());
    if (!text) {
        throw std::runtime_error("cannot read kcenon link manifest: " + manifest_path.string());
    }

    std::istringstream in(*text);
    std::string raw_line;
    bool header_checked = false;
    std::string current_adapter;
    while (std::getline(in, raw_line)) {
        const std::string line = trim_ascii(raw_line);
        if (line.empty()) continue;
        if (!header_checked) {
            if (line != "# salus.kcenon.links.v1") {
                throw std::runtime_error("unsupported kcenon link manifest header in " + manifest_path.string());
            }
            header_checked = true;
            continue;
        }
        if (line.front() == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            constexpr std::string_view prefix_tag = "[adapter:";
            if (!line.starts_with(prefix_tag) || line.size() <= prefix_tag.size() + 1) {
                throw std::runtime_error("invalid section header '" + line + "' in " + manifest_path.string());
            }
            current_adapter = line.substr(prefix_tag.size(), line.size() - prefix_tag.size() - 1);
            sections.try_emplace(current_adapter);
            continue;
        }
        if (current_adapter.empty()) {
            throw std::runtime_error("manifest entry before [adapter:...] section in " + manifest_path.string());
        }
        sections[current_adapter].push_back(line);
    }
    if (!header_checked) {
        throw std::runtime_error("unsupported kcenon link manifest header in " + manifest_path.string());
    }
    return sections;
}

fs::path resolve_manifest_path(const fs::path& prefix, std::string_view raw) {
    if (raw.empty()) throw std::runtime_error("empty archive path in kcenon link manifest");
    for (char c : raw) {
        if (static_cast<unsigned char>(c) < 0x20 || c == '\0') {
            throw std::runtime_error("control character in kcenon link manifest path");
        }
    }
    fs::path p(raw);
    if (p.is_absolute()) {
        throw std::runtime_error(
            "absolute archive path is not allowed in kcenon link manifest: " + std::string(raw));
    }
    for (const auto& part : p) {
        if (part == "..") {
            throw std::runtime_error(
                "relative parent segment '..' is not allowed in kcenon link manifest: " + std::string(raw));
        }
    }
    std::error_code ec;
    const fs::path canon_prefix = fs::canonical(prefix, ec);
    if (ec || canon_prefix.empty()) {
        throw std::runtime_error("cannot resolve kcenon prefix directory: " + prefix.string());
    }
    fs::path cur = canon_prefix;
    for (const auto& part : p) {
        if (part.empty() || part == ".") continue;
        cur /= part;
        if (fs::is_symlink(cur, ec) || ec) {
            throw std::runtime_error("symlink component rejected in kcenon link manifest: " + cur.string());
        }
    }
    const fs::path canon_target = fs::canonical(cur, ec);
    if (ec || canon_target.empty()) {
        throw std::runtime_error("missing pre-built kcenon archive listed in manifest: " + cur.string());
    }
    const fs::path rel = canon_target.lexically_relative(canon_prefix);
    if (rel.empty() || rel == "." || *rel.begin() == ".." || rel.is_absolute()) {
        throw std::runtime_error(
            "archive path escapes kcenon prefix in manifest: " + std::string(raw));
    }
    if (!fs::is_regular_file(canon_target, ec) || ec) {
        throw std::runtime_error("missing pre-built kcenon archive listed in manifest: " + canon_target.string());
    }
    return canon_target;
}

bool is_allowed_manifest_link_flag(std::string_view flag, bool release) {
    if (flag == "-lsqlite3" || flag == "-lssl" || flag == "-lcrypto" || flag == "-ldl" ||
        flag == "-licuuc" || flag == "-licudata") {
        return true;
    }
    if (!release && flag == "-fsanitize=address,undefined") return true;
    return false;
}

std::vector<std::string> resolve_kcenon_link_flags(const fs::path& prefix,
                                                   const std::vector<std::string>& raw_adapters,
                                                   std::string_view target_triple,
                                                   bool release) {
    std::error_code ec;
    if (!fs::is_directory(prefix, ec) || ec) {
        throw std::runtime_error(
            "kcenon adapter prefix directory not found: " + prefix.string() +
            " (provide a pre-built kcenon adapter prefix directory via --kcenon-prefix DIR or SALUS_KCENON_PREFIX)");
    }

    const auto adapters = expand_kcenon_adapters(raw_adapters);
    const auto manifest = read_kcenon_link_manifest(prefix);

    std::vector<std::string> flags;
    std::set<std::string> seen_L;
    for (const auto& adapter_name : adapters) {
        if (const auto it = manifest.find(adapter_name); it != manifest.end()) {
            for (const auto& entry : it->second) {
                if (entry.starts_with("@force_load:")) {
                    const fs::path p = resolve_manifest_path(prefix, std::string_view(entry).substr(12));
                    append_archive_link_flags(flags, p, true, target_triple);
                } else if (entry.starts_with("@archive:")) {
                    const fs::path p = resolve_manifest_path(prefix, std::string_view(entry).substr(9));
                    append_archive_link_flags(flags, p, false, target_triple);
                } else if (entry.starts_with("-L")) {
                    const std::string_view raw_dir = std::string_view(entry).substr(2);
                    if (raw_dir.empty() || raw_dir.find("..") != std::string_view::npos) {
                        throw std::runtime_error("invalid -L directory in kcenon link manifest: " + entry);
                    }
                    std::error_code lec;
                    const fs::path canon_dir = fs::canonical(fs::path(raw_dir), lec);
                    if (lec || !fs::is_directory(canon_dir, lec) || lec) {
                        throw std::runtime_error("missing -L directory in kcenon link manifest: " + entry);
                    }
                    const std::string clean_L = "-L" + canon_dir.string();
                    if (seen_L.insert(clean_L).second) flags.push_back(clean_L);
                } else if (entry.starts_with("-Wl,-rpath,")) {
                    const std::string_view raw_dir = std::string_view(entry).substr(11);
                    if (raw_dir.empty() || raw_dir.find("..") != std::string_view::npos) {
                        throw std::runtime_error("invalid rpath directory in kcenon link manifest: " + entry);
                    }
                    std::error_code lec;
                    const fs::path canon_dir = fs::canonical(fs::path(raw_dir), lec);
                    if (lec || !fs::is_directory(canon_dir, lec) || lec) {
                        throw std::runtime_error("missing rpath directory in kcenon link manifest: " + entry);
                    }
                    const std::string clean_rpath = "-Wl,-rpath," + canon_dir.string();
                    if (seen_L.insert(clean_rpath).second) flags.push_back(clean_rpath);
                } else if (entry.starts_with('-')) {
                    if (!is_allowed_manifest_link_flag(entry, release)) {
                        throw std::runtime_error(
                            "disallowed linker flag '" + entry + "' in kcenon link manifest");
                    }
                    flags.push_back(entry);
                } else {
                    const fs::path p = resolve_manifest_path(prefix, entry);
                    append_archive_link_flags(flags, p, false, target_triple);
                }
            }
            continue;
        }

        const auto* spec = find_kcenon_adapter_spec(adapter_name);
        const auto adapter_a = find_archive_in_prefix(prefix, spec->adapter_archive);
        if (!adapter_a) {
            throw std::runtime_error(
                "missing pre-built kcenon adapter archive '" + std::string(spec->adapter_archive) +
                "' for adapter '" + adapter_name + "' under " + prefix.string());
        }
        append_archive_link_flags(flags, *adapter_a, spec->override_weak, target_triple);

        for (std::size_t idx = 0; idx < spec->dep_count; ++idx) {
            const char* dep_name = spec->dep_archives[idx];
            const auto dep_a = find_archive_in_prefix(prefix, dep_name);
            if (!dep_a) {
                throw std::runtime_error(
                    "missing pre-built dependency archive '" + std::string(dep_name) +
                    "' for kcenon adapter '" + adapter_name + "' under " + prefix.string());
            }
            append_archive_link_flags(flags, *dep_a, false, target_triple);
        }
        if (adapter_name == "pool" || adapter_name == "observability" || adapter_name == "pacs") {
            if (const auto simdutf_a = find_archive_in_prefix(prefix, "libsimdutf.a")) {
                append_archive_link_flags(flags, *simdutf_a, false, target_triple);
            }
        }

        if (spec->sqlite_link) flags.emplace_back("-lsqlite3");
        if (spec->openssl_link || spec->crypto_link) {
            const std::string ossl_lib = openssl_lib_dir(find_openssl_prefix());
            if (!ossl_lib.empty()) {
                const std::string flag = "-L" + ossl_lib;
                if (seen_L.insert(flag).second) flags.push_back(flag);
            }
            if (spec->openssl_link) {
                flags.emplace_back("-lssl");
                flags.emplace_back("-lcrypto");
            } else {
                flags.emplace_back("-lcrypto");
            }
            if (!target_is_apple(target_triple) && !has_link_flag_containing(flags, "-ldl")) {
                flags.emplace_back("-ldl");
            }
        }
        if (spec->icu_link) {
            const std::string icu_lib = find_icu_lib_dir();
            if (!icu_lib.empty()) {
                const std::string flag = "-L" + icu_lib;
                if (seen_L.insert(flag).second) flags.push_back(flag);
            }
            flags.emplace_back("-licuuc");
            flags.emplace_back("-licudata");
        }
    }
    return flags;
}
} // namespace

std::vector<std::string> resolve_kcenon_adapters_for_sources(const std::vector<std::string>& sources,
                                                             bool has_tasks,
                                                             const BuildBackendOptions& backend) {
    if (backend.backend != "kcenon") return {};
    if (!backend.kcenon_adapters.empty()) return expand_kcenon_adapters(backend.kcenon_adapters);
    auto adapters = detect_stdlib_domains_from_sources(sources);
    if (has_tasks && std::find(adapters.begin(), adapters.end(), "pool") == adapters.end()) {
        adapters.emplace_back("pool");
    }
    if (adapters.empty()) adapters.emplace_back("pool");
    return adapters;
}

std::vector<std::string> resolve_native_kcenon_adapters(const Module& module, const BuildBackendOptions& backend) {
    return resolve_kcenon_adapters_for_sources(module.sources, module.tasks, backend);
}

void build_native(const Module& module, const std::string& source, const std::string& output,
                  const std::string& driver, bool hits, const RunOptions& options, bool sanitize_native,
                  const NativeRecording* recording, bool release,
                  const std::string& target_triple, const std::string& sysroot,
                  const std::vector<std::string>& link_flags,
                  const BuildBackendOptions& backend,
                  const std::string& cache_dir_override,
                  bool anti_attach) {
    if (anti_attach && !release)
        throw std::runtime_error("--anti-attach requires --release");
    if (release && (hits || sanitize_native || options.result_trace != nullptr || options.task_trace != nullptr))
        throw std::runtime_error(
            "--release cannot be combined with --trace-mir, --trace-result, --trace-tasks, or --sanitize-native");
    validate_target_triple(target_triple);
    const fs::path dest = fs::absolute(output);
    const fs::path compiler = compiler_path(driver);
    const fs::path invoked_compiler = salus::modules::resolve_invoked_executable(driver);
    const fs::path runtime = compiler.parent_path() / "libsalus_rt.a";
    const fs::path sanitized = compiler.parent_path() / "libsalus_rt_sanitized.a";
    const fs::path cov_rt_archive = compiler.parent_path() / "libsalus_rt_cov.a";
    const fs::path archive = find_runtime_archive(compiler, invoked_compiler, sanitize_native, target_triple, release);
    const fs::path resolved_dest = fs::weakly_canonical(dest);
    std::vector<fs::path> inputs{fs::path(source), compiler, runtime, sanitized, cov_rt_archive, archive};
    if (!invoked_compiler.empty()) inputs.push_back(invoked_compiler);
    for (const auto& imported : module.sources) inputs.emplace_back(imported); // 가져온 모듈도 덮어쓰지 않는다.
    for (const auto& input : inputs) {
        if (resolved_dest == input || (fs::exists(dest) && fs::exists(input) && fs::equivalent(input, dest)))
            throw std::runtime_error("output would overwrite the source, compiler or runtime");
    }
    BuildDirectory tmp(dest.parent_path());
    const fs::path ll = tmp.path / "program.ll", bin = tmp.path / "program";
    std::ostringstream ir_buf;
    emit_llvm(module, source, ir_buf, release ? false : hits, options, sanitize_native,
              release ? nullptr : recording, target_triple, release, anti_attach);
    const std::string ir_text = ir_buf.str();
    const fs::path obj_cache_dir = resolve_obj_cache_dir(cache_dir_override);
    const bool cache_trusted = ensure_trusted_cache_dir(obj_cache_dir);
    const char* custom_cxx = std::getenv("SALUS_CLANGXX");
    const std::string effective_cxx = (custom_cxx && *custom_cxx) ? std::string(custom_cxx) : std::string("clang++");
    const std::string effective_cxx_id = resolve_tool_identity(effective_cxx);
    const char* custom_cc = std::getenv("SALUS_CC");
    const std::string effective_cc = (custom_cc && *custom_cc) ? std::string(custom_cc) : std::string("clang");
    const std::string effective_cc_id = resolve_tool_identity(effective_cc);
    // Preserve direct .ll -> link() invocation for custom SALUS_CLANGXX test wrappers
    // (which inspect/mutate the .ll argument), while keeping IR caching enabled for
    // standard clang++ paths such as /usr/bin/clang++ in Docker.
    const bool use_ir_cache = !(custom_cxx && *custom_cxx) ||
        fs::path(custom_cxx).filename() == "clang++";
    const std::string mod_key_material =
        ir_text + "|" + effective_cxx_id + "|" + target_triple + "|" + sysroot + "|" +
        (release ? "R3" : "D") + "|" + (sanitize_native ? "S" : "N");
    const std::string mod_key = replay::source_digest(mod_key_material).substr(0, 16);
    const fs::path cached_mod_obj = obj_cache_dir / ("mod-" + mod_key + ".o");
    fs::path mod_input = ll;
    if (!use_ir_cache) {
        std::ofstream ir;
        ir.exceptions(std::ios::badbit | std::ios::failbit);
        ir.open(ll);
        ir << ir_text;
        ir.close();
    } else if (cache_trusted && is_trusted_cache_file(cached_mod_obj)) {
        mod_input = cached_mod_obj;
    } else {
        mod_input = tmp.path / "program.o";
        {
            std::ofstream ir;
            ir.exceptions(std::ios::badbit | std::ios::failbit);
            ir.open(ll);
            ir << ir_text;
            ir.close();
        }
        compile_ll_to_obj(ll, mod_input, sanitize_native, release, target_triple, sysroot);
        if (cache_trusted && store_cache_obj_atomic(obj_cache_dir, mod_input, cached_mod_obj)) {
            mod_input = cached_mod_obj;
        }
    }
    std::vector<std::string> effective_link_flags = link_flags;
    const auto repo_root = find_repo_root(compiler);
    const auto stdlib_root = find_stdlib_root(compiler, invoked_compiler);
    const auto detected_domains = detect_stdlib_domains(module);
    if (backend.backend == "kcenon") {
        const fs::path kcenon_prefix = resolve_kcenon_prefix(repo_root, stdlib_root, backend, sanitize_native);
        const auto adapters = resolve_native_kcenon_adapters(module, backend);
        const auto kcenon_flags = resolve_kcenon_link_flags(kcenon_prefix, adapters, target_triple, release);
        effective_link_flags.insert(effective_link_flags.end(), kcenon_flags.begin(), kcenon_flags.end());
    }
    if (!detected_domains.empty()) {
        auto needs_c_shim = [&](const char* domain, const char* shim_name, const char* alt_name,
                                const char* kcenon_archive) {
            return std::find(detected_domains.begin(), detected_domains.end(), domain) != detected_domains.end() &&
                   !has_link_flag_containing(effective_link_flags, shim_name) &&
                   !(alt_name && has_link_flag_containing(effective_link_flags, alt_name)) &&
                   !has_link_flag_containing(effective_link_flags, kcenon_archive);
        };
        const bool any_missing_shim =
            needs_c_shim("container", "framing_shim", nullptr, "libsalus_rt_kcenon_container") ||
            needs_c_shim("observability", "observability_shim", "obs_shim", "libsalus_rt_kcenon_observability") ||
            needs_c_shim("database", "sqlite_shim", nullptr, "libsalus_rt_kcenon_db") ||
            needs_c_shim("network", "tls_http_shim", nullptr, "libsalus_rt_kcenon_net") ||
            needs_c_shim("pacs", "pacs_bridge_shim", nullptr, "libsalus_rt_kcenon_pacs");
        if (any_missing_shim) {
            if (!stdlib_root) {
                throw std::runtime_error(
                    "stdlib C shims/ABI headers not found for imported `salus.*` modules; "
                    "ensure `share/salus/stdlib/salus` and `share/salus/runtime/abi` exist next to the `salus` binary, "
                    "run `install.sh`, or set `SALUS_STDLIB_DIR` / `SALUS_HOME`");
            }
        const fs::path stdlib_dir = *stdlib_root / "stdlib" / "salus";
        const std::string abi_digest = abi_headers_digest(*stdlib_root);
        const std::string shims_digest = stdlib_shims_digest(stdlib_dir);
        auto maybe_add_shim = [&](const char* domain, const char* shim_name, const char* alt_name,
                                  const char* kcenon_archive, const char* obj_name,
                                  bool needs_sqlite, bool needs_openssl) {
            if (std::find(detected_domains.begin(), detected_domains.end(), domain) == detected_domains.end()) return;
            if (has_link_flag_containing(effective_link_flags, shim_name) ||
                (alt_name && has_link_flag_containing(effective_link_flags, alt_name)) ||
                has_link_flag_containing(effective_link_flags, kcenon_archive)) return;
            const fs::path shim_path = stdlib_dir / (std::string(shim_name) + ".c");
            std::error_code ec;
            if (!fs::is_regular_file(shim_path, ec)) return;
            std::string openssl_prefix;
            if (needs_openssl) openssl_prefix = find_openssl_prefix();
            const bool cov_shim = !sanitize_native && !release && target_triple.empty() && rt_coverage_enabled();
            std::string key_material = std::string(shim_name) + "|" + effective_cc_id + "|" + target_triple + "|" +
                                       sysroot + "|" + (release ? "R3" : (cov_shim ? "COV" : "D")) + "|" +
                                       (sanitize_native ? "1" : "0") + "|" + openssl_prefix + "|" +
                                       abi_digest + "|" + shims_digest;
            if (const auto src_bytes = cli::read_file(shim_path.string())) {
                key_material += "|" + replay::source_digest(*src_bytes);
            }
            const std::string key = replay::source_digest(key_material).substr(0, 16);
            const fs::path cached_obj = obj_cache_dir / (std::string(shim_name) + "-" + key + ".o");
            fs::path obj_path = tmp.path / obj_name;
            if (cache_trusted && is_trusted_cache_file(cached_obj)) {
                obj_path = cached_obj;
            } else {
                compile_c_shim(shim_path, obj_path, *stdlib_root, target_triple, sysroot, sanitize_native, release,
                               openssl_prefix.empty() ? "" : (fs::path(openssl_prefix) / "include").string());
                if (cache_trusted && store_cache_obj_atomic(obj_cache_dir, obj_path, cached_obj)) {
                    obj_path = cached_obj;
                }
            }
            effective_link_flags.push_back(obj_path.string());
            if (needs_sqlite && !has_link_flag_containing(effective_link_flags, "sqlite3"))
                effective_link_flags.emplace_back("-lsqlite3");
            if (needs_openssl) {
                const std::string ossl_lib = openssl_lib_dir(openssl_prefix);
                if (!ossl_lib.empty()) {
                    const std::string lib_flag = "-L" + ossl_lib;
                    if (!has_link_flag_containing(effective_link_flags, lib_flag))
                        effective_link_flags.push_back(lib_flag);
                }
                if (!has_link_flag_containing(effective_link_flags, "-lssl")) effective_link_flags.emplace_back("-lssl");
                if (!has_link_flag_containing(effective_link_flags, "-lcrypto")) effective_link_flags.emplace_back("-lcrypto");
                if (!target_is_apple(target_triple) && !has_link_flag_containing(effective_link_flags, "-ldl"))
                    effective_link_flags.emplace_back("-ldl");
            }
        };
        maybe_add_shim("container", "framing_shim", nullptr, "libsalus_rt_kcenon_container", "framing_shim.o", false, false);
        maybe_add_shim("observability", "observability_shim", "obs_shim", "libsalus_rt_kcenon_observability", "observability_shim.o", false, false);
        maybe_add_shim("database", "sqlite_shim", nullptr, "libsalus_rt_kcenon_db", "sqlite_shim.o", true, false);
        maybe_add_shim("network", "tls_http_shim", nullptr, "libsalus_rt_kcenon_net", "tls_http_shim.o", false, true);
        maybe_add_shim("pacs", "pacs_bridge_shim", nullptr, "libsalus_rt_kcenon_pacs", "pacs_bridge_shim.o", false, true);
        }
    }
    link(mod_input, archive, bin, sanitize_native, {}, release, target_triple, sysroot, effective_link_flags);
#if defined(__APPLE__)
    if (release && target_is_apple(target_triple)) {
        std::vector<std::string> strip_words{"strip", "-x", bin.string()};
        std::vector<char*> sargv;
        for (std::string& w : strip_words) sargv.push_back(w.data());
        sargv.push_back(nullptr);
        pid_t spid = 0;
        const int spawn_rc = posix_spawnp(&spid, "strip", nullptr, nullptr, sargv.data(), environ);
        if (spawn_rc != 0) {
            throw std::runtime_error("strip -x failed to launch for release binary");
        }
        int sstatus = 0;
        pid_t waited = -1;
        do {
            waited = waitpid(spid, &sstatus, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited != spid || !WIFEXITED(sstatus) || WEXITSTATUS(sstatus) != 0) {
            throw std::runtime_error("strip -x failed for release binary");
        }
    }
#endif
    fs::rename(bin, dest);
}

bool matches_host_release(const Module& module, const std::string& source, const std::string& driver,
                          std::string_view bytes, const BuildBackendOptions& backend) {
    BuildDirectory tmp(fs::temp_directory_path());
    const auto output = (tmp.path / "release").string();
    build_native(module, source, output, driver, false, {}, false, nullptr, true,
                 {}, {}, {}, backend, (tmp.path / "obj-cache").string());
    const auto rebuilt = cli::read_file(output);
    if (!rebuilt || rebuilt->empty()) throw std::runtime_error("cannot read rebuilt host release");
    return *rebuilt == bytes;
}

int run_native_exec(const Module& module, const std::string& source, const std::string& driver,
                    bool hits, const RunOptions& options,
                    const std::vector<std::string>& program_args,
                    const std::optional<std::string>& input_file,
                    const BuildBackendOptions& backend) {
    BuildDirectory tmp(fs::temp_directory_path());
    const fs::path program = tmp.path / "program";
    build_native(module, source, program.string(), driver, hits, options, false,
                 nullptr, false, {}, {}, {}, backend);

    std::vector<std::string> words;
    words.push_back(program.string());
    if (module.tasks && !program_args.empty()) {
        words.emplace_back("--");
    }
    for (const auto& a : program_args) words.push_back(a);
    std::vector<char*> argv;
    argv.reserve(words.size() + 1);
    for (std::string& w : words) argv.push_back(w.data());
    argv.push_back(nullptr);

    FileActions files;
    posix_spawn_file_actions_t* actions_ptr = nullptr;
    if (input_file) {
        check_spawn(posix_spawn_file_actions_addopen(&files.actions, STDIN_FILENO, input_file->c_str(), O_RDONLY, 0),
                    "opening native run input file");
        actions_ptr = &files.actions;
    }

    NativeExecSignalGuard sig_guard;
    posix_spawnattr_t attr;
    check_spawn(posix_spawnattr_init(&attr), "initializing native exec spawn attributes");
    struct SpawnAttrGuard {
        posix_spawnattr_t* a;
        ~SpawnAttrGuard() { posix_spawnattr_destroy(a); }
    } attr_guard{&attr};
    sigset_t def_sigs;
    sigemptyset(&def_sigs);
    sigaddset(&def_sigs, SIGINT);
    sigaddset(&def_sigs, SIGTERM);
    check_spawn(posix_spawnattr_setsigdefault(&attr, &def_sigs), "setting child default signals");
    check_spawn(posix_spawnattr_setsigmask(&attr, &sig_guard.prev_mask), "restoring child signal mask");
    check_spawn(posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK),
                "configuring child signal flags");
    pid_t pid = 0;
    check_spawn(posix_spawn(&pid, words[0].c_str(), actions_ptr, &attr, argv.data(), environ),
                "starting native executable");
    sig_guard.arm(pid);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) throw std::system_error(errno, std::generic_category(), "waiting for native executable");
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

NativeTestOutput run_native_test(const Module& module, const std::string& source, const std::string& driver,
                                 const std::string& input, const RunOptions& options, bool release) {
    BuildDirectory tmp(fs::temp_directory_path());
    const fs::path program = tmp.path / "program";
    build_native(module, source, program.string(), driver, false, options, false, nullptr, release);
    const auto in = anonymous_file(tmp.path / "in");
    const auto out = anonymous_file(tmp.path / "out");
    const auto err = anonymous_file(tmp.path / "err");
    write_all(in.fd, input);
    const int status = run_child(program, in.fd, out.fd, err.fd);
    return {status, read_all(out.fd), read_all(err.fd)};
}

// 새 판은 공유 라이브러리 하나로 연다. 필요한 호출·소멸자 진입점과 호스트 콜백이
// 모두 연결되어야 핸들을 넘기므로, 로드에 실패하면 후보만 폐기할 수 있다.
NativeReplLibrary::NativeReplLibrary(const Module& module, void* context, Dispatch dispatch, Write write,
                                     Read read, Panic panic, CheckCall check_call, NewObject new_object,
                                     DropObject drop_object, bool sanitize_native, bool cell) {
#if defined(__APPLE__) || defined(__linux__)
#if defined(__clang__)
    constexpr bool host_has_asan = __has_feature(address_sanitizer);
#else
    constexpr bool host_has_asan = false;
#endif
    if (sanitize_native && !host_has_asan)
        throw std::runtime_error("--sanitize-native requires Salus built with Clang and -fsanitize=address");
    BuildDirectory tmp(fs::temp_directory_path());
    const auto ll = tmp.path / "module.ll", library = tmp.path / "module.so";
    {
        std::ofstream ir;
        ir.exceptions(std::ios::badbit | std::ios::failbit);
        ir.open(ll);
        emit_repl_llvm(module, ir, sanitize_native, cell);
        ir.close();
    }
    fs::path companion;
#if defined(__APPLE__)
    if (sanitize_native) {
        companion = tmp.path / "unregister.cpp";
        std::ofstream source;
        source.exceptions(std::ios::badbit | std::ios::failbit);
        source.open(companion);
        // Dyld가 LLVM ASan 패스의 이전 방식 모듈 소멸자 섹션을 건너뛸 수 있다. Clang C++
        // 소멸자는 __cxa_atexit에 등록되어 이미지를 내릴 때 실행된다. ASan 훅은 자체 등록 플래그를
        // 사용하므로 일반 훅과 폴백 훅이 모두 실행돼도 정리는 한 번만 한다.
        source << R"(#include <cstdint>
extern "C" {
__attribute__((visibility("hidden"))) extern std::uintptr_t ___asan_globals_registered;
void __asan_unregister_image_globals(std::uintptr_t*);
}
__attribute__((destructor)) static void unregister_globals() {
    __asan_unregister_image_globals(&___asan_globals_registered);
}
)";
        source.close();
    }
#endif
    link(ll, {}, library, sanitize_native, companion);
    const auto close_library = [](void* handle) { dlclose(handle); };
    std::unique_ptr<void, decltype(close_library)> candidate(dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL), close_library);
    if (!candidate) {
        std::string message = "cannot load the native REPL module";
        if (const char* reason = dlerror()) message += ": " + std::string(reason);
        throw std::runtime_error(message);
    }
    using SetPanic = void (*)(Panic);
    const auto set_panic = reinterpret_cast<SetPanic>(dlsym(candidate.get(), "salus_repl_set_panic"));
    if (!set_panic) throw std::runtime_error("native REPL module is missing its panic entry point");
    using SetDispatch = void (*)(void*, Dispatch);
    const auto set_dispatch = reinterpret_cast<SetDispatch>(dlsym(candidate.get(), "salus_repl_set_dispatch"));
    if (!set_dispatch) throw std::runtime_error("native REPL module is missing its dispatch entry point");
    using SetOutput = void (*)(Write);
    const auto set_output = reinterpret_cast<SetOutput>(dlsym(candidate.get(), "salus_repl_set_output"));
    if (!set_output) throw std::runtime_error("native REPL module is missing its output entry point");
    using Hypot3 = double (*)(double, double, double);
    using SetRuntime = void (*)(decltype(&repl_text_literal), decltype(&salus_text_retain), decltype(&salus_text_release),
                                decltype(&salus_format_new), decltype(&salus_format_append), decltype(&repl_text_equal), Read,
                                decltype(&salus_text_field), decltype(&salus_text_field_count),
                                decltype(&salus_text_byte_len), decltype(&salus_text_contains_only),
                                decltype(&salus_text_parse_int_ok), decltype(&salus_text_valid_code),
                                decltype(&salus_text_parse_int_value), Hypot3,
                                decltype(&salus_array_new), decltype(&salus_array_at),
                                decltype(&salus_array_retain), decltype(&salus_array_release),
                                decltype(&salus_array_for_write),
                                decltype(&salus_array_slice_data), decltype(&salus_array_slice_stride),
                                NewObject, decltype(&salus_owned_cell), decltype(&salus_owned_tag),
                                decltype(&salus_object_slice_data), decltype(&salus_object_slice_stride),
                                DropObject, CheckCall, decltype(&salus_vector_len), decltype(&salus_vector_append),
                                decltype(&salus_vector_erase), decltype(&salus_vector_swap_erase),
                                decltype(&salus_vector_retain_keep),
                                decltype(&salus_vector_retain_reject), decltype(&salus_vector_retain_finish),
                                decltype(&salus_arc_wrap), decltype(&salus_arc_clone), decltype(&salus_arc_borrow),
                                decltype(&salus_audit_validate_phi_reason),
                                decltype(&salus_secret_from_text), decltype(&salus_secret_from_bytes),
                                decltype(&salus_secret_from_u8_array), decltype(&salus_secret_from_raw),
                                decltype(&salus_secret_ct_eq), decltype(&salus_secret_byte_len),
                                decltype(&salus_secret_try_mlock),
                                decltype(&salus_patient_id_normalize), decltype(&salus_patient_id_ct_eq),
                                decltype(&salus_patient_id_is_empty));
    const auto set_runtime = reinterpret_cast<SetRuntime>(dlsym(candidate.get(), "salus_repl_set_runtime"));
    if (!set_runtime) throw std::runtime_error("native REPL module is missing its runtime entry point");
    calls_.resize(cell ? 1 : module.functions.size());
    destructors_.resize(module.functions.size());
    for (Index i = 0; i < module.functions.size(); ++i) {
        if (cell && i > 0) {
            if (module.functions[i].name.starts_with('~') && !module.functions[i].code.empty()) {
                const auto name = "salus_repl_destroy_" + std::to_string(i);
                const auto destroy = reinterpret_cast<Destroy>(dlsym(candidate.get(), name.c_str()));
                if (!destroy) throw std::runtime_error("native REPL module is missing a destructor entry point");
                destructors_[i] = destroy;
            }
            continue;
        }
        if (module.functions[i].name.starts_with('~')) {
            const auto name = "salus_repl_destroy_" + std::to_string(i);
            const auto destroy = reinterpret_cast<Destroy>(dlsym(candidate.get(), name.c_str()));
            if (!destroy) throw std::runtime_error("native REPL module is missing a destructor entry point");
            destructors_[i] = destroy;
            continue;
        }
        const auto name = "salus_repl_call_" + std::to_string(i);
        const auto call = reinterpret_cast<Call>(dlsym(candidate.get(), name.c_str()));
        if (!call) throw std::runtime_error("native REPL module is missing a call entry point");
        calls_[i] = call;
    }
    set_panic(panic);
    set_dispatch(context, dispatch);
    set_output(write);
    set_runtime(repl_text_literal, salus_text_retain, salus_text_release, salus_format_new, salus_format_append,
                repl_text_equal, read, salus_text_field, salus_text_field_count, salus_text_byte_len,
                salus_text_contains_only, salus_text_parse_int_ok, salus_text_valid_code, salus_text_parse_int_value,
                salus_hypot3, salus_array_new, salus_array_at,
                salus_array_retain, salus_array_release, salus_array_for_write,
                salus_array_slice_data, salus_array_slice_stride, new_object, salus_owned_cell, salus_owned_tag,
                salus_object_slice_data, salus_object_slice_stride,
                drop_object, check_call, salus_vector_len, salus_vector_append, salus_vector_erase,
                salus_vector_swap_erase, salus_vector_retain_keep, salus_vector_retain_reject, salus_vector_retain_finish,
                salus_arc_wrap, salus_arc_clone, salus_arc_borrow, salus_audit_validate_phi_reason,
                salus_secret_from_text, salus_secret_from_bytes, salus_secret_from_u8_array, salus_secret_from_raw,
                salus_secret_ct_eq, salus_secret_byte_len, salus_secret_try_mlock,
                salus_patient_id_normalize, salus_patient_id_ct_eq, salus_patient_id_is_empty);
    handle_ = candidate.release();
#else
    (void)module;
    (void)context;
    (void)dispatch;
    (void)write;
    (void)read;
    (void)panic;
    (void)check_call;
    (void)new_object;
    (void)drop_object;
    (void)sanitize_native;
    (void)cell;
    throw std::runtime_error("native REPL is supported on macOS and Linux");
#endif
}

NativeReplLibrary::~NativeReplLibrary() {
    if (handle_) dlclose(handle_);
}

void NativeReplLibrary::call(Index function, std::int32_t depth, const NativeReplValue* args, NativeReplValue* result) const {
    calls_.at(function)(depth, args, result);
}

void NativeReplLibrary::destroy(Index function, std::int32_t depth, native::Object* self) const {
    destructors_.at(function)(depth, self);
}

} // namespace salus::mir

#endif
