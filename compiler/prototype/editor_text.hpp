#pragma once

#include "syntax.hpp"

#include <algorithm>
#include <cstdio>
#include <map>

namespace salus::editor {

// Salus 열은 유니코드 스칼라를 센다. 편집기 프로토콜은 UTF-16 코드 단위를 센다.
// 두 번째 코드 단위를 추가하는 위치만 보관하고, 소스 텍스트는 보관하지 않는다.
// 파서의 문자 위치를 편집기에서 쓰는 UTF-16 열로 옮긴다. 보조 평면 문자는 편집기에서 코드 단위 두 칸을 차지한다.
class EditorColumns {
public:
    explicit EditorColumns(std::string_view source) {
        if (source.starts_with("\xEF\xBB\xBF")) source.remove_prefix(3);
        Position pos;
        for (const unsigned char c : source) {
            if (c == '\n') {
                ++pos.line;
                pos.column = 1;
            } else if ((c & 0xC0) != 0x80) {
                if (c >= 0xF0 && c <= 0xF4) supplementary_[pos.line].push_back(pos.column);
                ++pos.column;
            }
        }
    }

    int get(Position pos) const {
        const auto row = supplementary_.find(pos.line);
        if (row == supplementary_.end()) return pos.column;
        const auto& columns = row->second;
        const auto before = std::lower_bound(columns.begin(), columns.end(), pos.column);
        return pos.column + static_cast<int>(before - columns.begin());
    }

private:
    std::map<int, std::vector<int>> supplementary_;
};

inline void json_string(std::string& out, std::string_view text) {
    out += '"';
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 0x20 || byte == 0x7F) {
            char escape[8];
            std::snprintf(escape, sizeof escape, "\\u%04x", static_cast<unsigned>(byte));
            out += escape;
        } else {
            out += c;
        }
    }
    out += '"';
}

inline std::string json_quoted(std::string_view s) {
    std::string out;
    json_string(out, s);
    return out;
}

inline std::string json_ids(const std::set<std::string>& ids) {
    std::string out = "[";
    for (const auto& id : ids) {
        if (out.size() > 1) out += ',';
        json_string(out, id);
    }
    return out + ']';
}

} // namespace salus::editor
