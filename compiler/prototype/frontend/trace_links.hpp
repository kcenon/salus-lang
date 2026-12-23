#pragma once

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace salus {

// 같은 ID가 소스 리터럴, 줄 단위 목록, 편집기 태그를 거쳐 전달된다.
inline bool valid_trace_id(std::string_view id) {
    const auto alnum = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    return !id.empty() && alnum(id.front()) && std::ranges::all_of(id, [&](char c) {
        return alnum(c) || c == '-' || c == '_' || c == '.';
    });
}

// 구현한 요구사항과 통제·위해의 연결, 테스트가 검증하는 ID를 분리해 누락된 쪽을 진단할 수 있다.
struct TraceLinks {
    std::set<std::string> requirements;
    std::map<std::string, std::string> controls; // 통제 ID로 대응하는 위해 ID를 찾는다.
    std::set<std::string> verifies;
    std::optional<std::string> test_id{};
    bool operator==(const TraceLinks&) const = default;
};

} // namespace salus
