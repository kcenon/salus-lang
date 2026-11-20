#pragma once
#include <string>

namespace salus::cli {
int test_command(int argc, char** argv);
// 프로젝트 검증은 선언에서 결정한 검사 경로를 넘긴다. 개별 파일·디렉터리의 테스트 탐색 및 엔진 대조를 같은 실행기가 맡는다.
int project_tests(const std::string& target, const char* driver);
}
