#pragma once

// --trace-mir 적중 한 줄의 형식이다. MIR VM, 생성된 LLVM이 링크하는 네이티브 런타임, 두 스케줄러 관찰자가
// 모두 이 함수로 줄을 만든다. 두 백엔드의 출력을 바이트 단위로 비교할 수 있게 하는 유일한 형식 정의다.
//
//   단일 파일 프로그램(로컬 모듈이 없거나 내장 모듈만 가져온 프로그램):
//     hit POINT LINE:COLUMN
//   로컬 모듈을 연결한 프로그램(시작 소스 포함 모든 위치):
//     hit {"point":"mir.call","file":1,"path":"dose/rate.sal","line":13,"column":9}
//
// 줄 전체는 JSON이 아니다. 앞의 "hit " 네 바이트 뒤부터 줄 끝(LF)까지가 한 줄짜리 JSON 객체다.
// file은 연결 순서의 파일 번호이며 0이 시작 소스다. path는 같은 위치의 실행 오류 진단이 쓰는 경로와 같다.
// 경로 바이트가 유효한 UTF-8이 아니면 path에 바이트의 소문자 16진 표기를 넣고 "pathEncoding":"hex"를
// 덧붙인다(json_path, trace_site.hpp의 fileEncoding과 같은 규칙). 경로의 U+0085·U+2028·U+2029는 \u
// 이스케이프로 쓴다. 디코드한 값은 같고, 이 문자를 줄 끝으로 보는 소비자(Python str.splitlines() 등)도
// 적중 하나를 한 줄로 읽는다.

#include "editor_text.hpp"
#include "scalar_io.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace salus {

inline std::string hex_bytes(std::string_view bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(bytes.size() * 2);
    for (unsigned char c : bytes) { hex += digits[c >> 4]; hex += digits[c & 15]; }
    return hex;
}

// 경로 바이트를 JSON 문자열 하나로 덧붙인다. 유효한 UTF-8이 아니면 바이트의 소문자 16진 표기를 쓰고 true를
// 돌려준다. 호출자는 그때만 "pathEncoding"·"fileEncoding":"hex" 같은 표시를 붙인다.
inline bool json_path(std::string& out, std::string_view path) {
    if (valid_utf8(path)) {
        editor::json_string(out, path);
        return false;
    }
    editor::json_string(out, hex_bytes(path));
    return true;
}

// "file":경로 필드다. 16진으로 쓴 경로에는 "fileEncoding":"hex"를 덧붙인다.
inline std::string json_file_field(std::string_view path) {
    std::string out = "\"file\":";
    if (json_path(out, path)) out += ",\"fileEncoding\":\"hex\"";
    return out;
}

// 유효한 UTF-8 JSON 안의 U+0085·U+2028·U+2029를 \u 이스케이프로 바꾼다. 세 문자의 UTF-8 바이트열은 선두
// 바이트로 시작하므로 다른 문자의 일부가 아니고, JSON 구조 문자는 ASCII라 문자열 밖에 나타나지 않는다.
inline std::string escape_unicode_line_breaks(std::string_view json) {
    static constexpr std::string_view breaks[][2] = {
        {"\xC2\x85", "\\u0085"}, {"\xE2\x80\xA8", "\\u2028"}, {"\xE2\x80\xA9", "\\u2029"}};
    std::string out;
    out.reserve(json.size());
    for (std::size_t i = 0; i < json.size();) {
        const auto rest = json.substr(i);
        const auto* found = std::find_if(std::begin(breaks), std::end(breaks),
                                         [&](const auto& b) { return rest.starts_with(b[0]); });
        if (found == std::end(breaks)) {
            out += json[i++];
        } else {
            out += (*found)[1];
            i += (*found)[0].size();
        }
    }
    return out;
}

inline std::string legacy_hit_line(std::string_view point, int line, int column) {
    std::string out = "hit ";
    out += point;
    out += ' ' + std::to_string(line) + ':' + std::to_string(column) + '\n';
    return out;
}

inline std::string linked_hit_line(std::string_view point, std::uint32_t file, std::string_view path,
                                   int line, int column) {
    std::string out = "hit {\"point\":";
    editor::json_string(out, point);
    out += ",\"file\":" + std::to_string(file) + ",\"path\":";
    if (json_path(out, path)) out += ",\"pathEncoding\":\"hex\"";
    out += ",\"line\":" + std::to_string(line) + ",\"column\":" + std::to_string(column) + "}\n";
    return escape_unicode_line_breaks(out);
}

// 로컬 모듈을 연결한 프로그램의 탐색 보고서(run --explore-schedules)가 쓰는 "linked" 객체다. sources는 연결
// 순서(적중의 file 번호)의 문자열 배열 그대로이고, 16진으로 쓴 항목이 있을 때만 그 번호를 hexSources에 모은다.
// debugger는 소스 목록 판 1을 협상한 탐색(--fingerprint --debug-sources 1)에서만 true다. 협상하지 않은 보고서는
// 이전 판과 바이트가 같은 false를 쓴다.
inline std::string linked_report(const std::vector<std::string_view>& sources, bool debugger = false) {
    std::string out = std::string("{\"debugger\":") + (debugger ? "true" : "false") + ",\"sources\":[", hex;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (i) out += ',';
        if (json_path(out, sources[i])) hex += (hex.empty() ? "" : ",") + std::to_string(i);
    }
    out += ']';
    if (!hex.empty()) out += ",\"hexSources\":[" + hex + ']';
    return out + '}';
}

} // namespace salus
