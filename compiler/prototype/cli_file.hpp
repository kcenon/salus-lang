#pragma once

#include "scalar_io.hpp"
#include "syntax.hpp"

#include <filesystem>
#include <fstream>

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

inline std::string diagnostic_line(const std::string& path, const Diagnostic& d) {
    std::string message = d.message;
    for (char& c : message) if (c == '\n' || c == '\r') c = ' ';
    return path + ':' + std::to_string(d.pos.line) + ':' + std::to_string(d.pos.column)
           + ": [" + d.code + "] " + message + '\n';
}

} // namespace salus::cli
