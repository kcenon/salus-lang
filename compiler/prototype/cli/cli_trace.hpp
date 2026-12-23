#pragma once

#include <optional>
#include <string>
#include <vector>

namespace salus::cli {
int trace_command(int argc, char** argv);
// 소스의 구현·검증 표지를 모으고, 외부 목록을 지정했으면 구현이나 테스트가 없는 ID도 결과에 포함한다.
// root는 프로젝트의 모듈 뿌리다. 없으면 path가 디렉터리일 때 그 디렉터리, 파일일 때 그 파일의 디렉터리에서 찾는다.
int trace_sources(const std::string& path, const std::optional<std::string>& inventory, bool json,
                  const std::optional<std::string>& root = std::nullopt,
                  const std::vector<std::string>& evidence = {});
int impact_command(const std::string& target, const std::string& range, bool json);
}
