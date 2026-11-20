#pragma once

#include <filesystem>
#include <map>
#include <string>

namespace salus::history {

using Paths = std::map<std::string, std::string>; // 저장소 상대 경로 -> Git 객체 ID.
// 비교 범위에서 찾은 두 트리의 소스와 저장소 기준 경로를 함께 넘겨 변경 영향 분석이 같은 스냅샷을 읽게 한다.
struct Comparison {
    std::filesystem::path root;
    std::string base, head; // 초기 커밋은 빈 기준을 가진다.
    Paths before, after;
    std::map<std::string, std::string> renames;
};

Comparison compare(const std::filesystem::path& target, const std::string& range);
std::string read_blob(const std::filesystem::path& root, const std::string& oid);

} // namespace salus::history
