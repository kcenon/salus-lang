#pragma once

#include "scalar_io.hpp"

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

} // namespace salus::cli
