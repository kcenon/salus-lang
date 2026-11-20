#pragma once

#include <string>
#include <optional>

namespace salus::cli {
int trace_command(int argc, char** argv);
// 소스의 구현·검증 표지를 모으고, 외부 목록을 지정했으면 구현이나 테스트가 없는 ID도 결과에 포함한다.
int trace_sources(const std::string& path, const std::optional<std::string>& inventory, bool json);
int impact_command(const std::string& target, const std::string& range, bool json);
}
