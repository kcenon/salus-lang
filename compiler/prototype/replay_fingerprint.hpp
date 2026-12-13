#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace salus::replay {

// 첫 번째 다이제스트는 소스를 식별한다. 두 번째는 입력을 그 소스에 결속한다.
// 재생하려는 소스와 입력의 바이트를 식별한다. 경로를 바꿔도 같은 내용을 인식하고, 입력이 바뀌면 경로 재생 전에 감지한다.
struct Fingerprint {
    std::string source;
    std::string input;
    std::string encode() const;
    static std::optional<Fingerprint> parse(std::string_view text);
};

std::string source_digest(std::string_view bytes);
// source_digest가 만드는 형식(소문자 16진 64자리)인지 본다.
bool is_digest(std::string_view text);
std::string input_digest(std::string_view source_hash, std::string_view bytes);

} // namespace salus::replay
