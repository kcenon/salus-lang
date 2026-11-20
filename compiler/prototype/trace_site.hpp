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

// 유효한 UTF-8 경로는 문자열로 내보내고 그 밖의 경로 바이트는 별도로 표현해 결과 JSON이 깨지지 않게 한다.
inline std::string site_fields(const Site& site) {
    // Git 트리 경로는 바이트열이다. 바이트로만 된 이름이 Unicode JSON에서 가역적으로 유지되게 한다.
    const auto file = valid_utf8(site.file) ? editor::json_quoted(site.file)
        : editor::json_quoted(hex_path(site.file)) + ",\"fileEncoding\":\"hex\"";
    return "\"file\":" + file + ",\"name\":" + editor::json_quoted(site.name) +
        ",\"line\":" + std::to_string(site.pos.line) + ",\"column\":" + std::to_string(site.pos.column);
}
} // namespace salus::cli
