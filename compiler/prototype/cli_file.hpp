#pragma once

#include "scalar_io.hpp"
#include "syntax.hpp"

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace salus::cli {

inline bool open_binary(std::ifstream& stream, const std::string& path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) return false;
    stream.open(path, std::ios::binary);
    return stream.is_open();
}

inline std::optional<std::string> read_file(const std::string& path) {
    std::ifstream in;
    return open_binary(in, path) ? read_bytes(in) : std::nullopt;
}

inline bool write_file_atomic(const std::string& path, std::string_view content, bool follow_symlink = true,
                              std::optional<int> explicit_mode = std::nullopt) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path target(path);
    // Preserve symlink target rather than replacing symlink with a regular file.
    if (fs::is_symlink(target, ec) && !ec) {
        if (!follow_symlink) return false;
        const fs::path canon = fs::canonical(target, ec);
        if (!ec && !canon.empty()) target = canon;
    }
    if (!follow_symlink) {
        const fs::path abs_target = fs::absolute(target, ec);
        if (!ec && abs_target.has_parent_path()) {
            fs::path cur;
            for (const auto& part : abs_target.parent_path()) {
                cur /= part;
                if (part.empty() || part == "/") continue;
                std::error_code sec;
                if (fs::is_symlink(cur, sec)) {
                    // Reject symlinked non-system directory components inside user workspaces.
                    std::string s = cur.string();
                    if (s != "/var" && s != "/tmp" && s != "/etc") return false;
                }
            }
        }
    }
#ifndef _WIN32
    mode_t mode = 0644;
    bool has_existing = false;
    struct stat st{};
    if (!follow_symlink ? (::lstat(target.c_str(), &st) == 0) : (::stat(target.c_str(), &st) == 0)) {
        if (!follow_symlink && S_ISLNK(st.st_mode)) return false;
        mode = st.st_mode & 0777;
        has_existing = true;
    }
    const fs::path parent = target.has_parent_path() ? target.parent_path() : fs::path(".");
    std::string pattern = (parent / (".salus-tmp-" + target.filename().string() + "-XXXXXX")).string();
    const int fd = ::mkstemp(pattern.data());
    if (fd < 0) return false;
    std::size_t off = 0;
    while (off < content.size()) {
        const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(pattern.c_str());
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    const mode_t target_mode = [&]() -> mode_t {
        if (explicit_mode) return static_cast<mode_t>(*explicit_mode & 0777);
        if (has_existing) return mode;
        const mode_t cur_umask = ::umask(0);
        ::umask(cur_umask);
        return static_cast<mode_t>(0666 & ~cur_umask);
    }();
    const bool ok = (::fchmod(fd, target_mode) == 0 && ::fsync(fd) == 0);
    if (::close(fd) != 0 || !ok) {
        ::unlink(pattern.c_str());
        return false;
    }
    if (::rename(pattern.c_str(), target.c_str()) != 0) {
        ::unlink(pattern.c_str());
        return false;
    }
    return true;
#else
    const fs::path tmp = target.string() + ".salus.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out || !(out << content) || !out.flush()) {
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
#endif
}

// 디렉터리에서는 소스를 모아 정렬한다. 파일 시스템 순서가 달라도 테스트 탐색과 요구사항 추적 결과가 같은 순서로 나온다.
inline std::vector<std::filesystem::path> source_files(const std::filesystem::path& target) {
    namespace fs = std::filesystem;
    if (!fs::is_directory(target)) return {target};
    std::vector<fs::path> found;
    for (auto it = fs::recursive_directory_iterator(target); it != fs::recursive_directory_iterator(); ++it) {
        const auto& path = it->path();
        if (it->is_symlink()) continue;
        if (it->is_directory()) {
            if (path.filename().string().starts_with('.') || path.filename() == "node_modules") it.disable_recursion_pending();
        } else if (it->is_regular_file() && path.extension() == ".sal") found.push_back(path);
    }
    std::sort(found.begin(), found.end());
    return found;
}

// 편집기가 한 줄씩 경로·행·열을 읽으므로 메시지 안의 개행은 공백으로 바꾼다.
inline std::string diagnostic_line(const std::string& path, const Diagnostic& d) {
    std::string message = d.message;
    for (char& c : message) if (c == '\n' || c == '\r') c = ' ';
    return path + ':' + std::to_string(d.pos.line) + ':' + std::to_string(d.pos.column)
           + ": [" + d.code + "] " + message + '\n';
}

} // namespace salus::cli
