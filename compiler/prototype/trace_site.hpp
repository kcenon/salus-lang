#pragma once

#include "editor_text.hpp"
#include "scalar_io.hpp"
#include "trace_hit.hpp"

namespace salus::cli {
struct Site {
    std::string file, name;
    Position pos;
};

// --trace-mir 적중 줄(trace_hit.hpp)과 같은 16진 표기다.
inline std::string hex_path(std::string_view path) { return hex_bytes(path); }

// 유효한 UTF-8 경로는 문자열로 내보내고 그 밖의 경로 바이트는 별도로 표현해 결과 JSON이 깨지지 않게 한다.
inline std::string site_fields(const Site& site) {
    // Git 트리 경로는 바이트열이다. 바이트로만 된 이름이 Unicode JSON에서 가역적으로 유지되게 한다.
    return json_file_field(site.file) + ",\"name\":" + editor::json_quoted(site.name) +
        ",\"line\":" + std::to_string(site.pos.line) + ",\"column\":" + std::to_string(site.pos.column);
}
} // namespace salus::cli
