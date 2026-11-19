#pragma once

#include "editor_text.hpp"
#include "scalar_io.hpp"

namespace salus::cli {
struct Site {
    std::string file, name;
    Position pos;
};

inline std::string hex_path(std::string_view path) {
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (unsigned char c : path) { hex += digits[c >> 4]; hex += digits[c & 15]; }
    return hex;
}

inline std::string site_fields(const Site& site) {
    // Git tree paths are bytes. Keep byte-only names reversible in Unicode JSON.
    const auto file = valid_utf8(site.file) ? editor::json_quoted(site.file)
        : editor::json_quoted(hex_path(site.file)) + ",\"fileEncoding\":\"hex\"";
    return "\"file\":" + file + ",\"name\":" + editor::json_quoted(site.name) +
        ",\"line\":" + std::to_string(site.pos.line) + ",\"column\":" + std::to_string(site.pos.column);
}
} // namespace salus::cli
