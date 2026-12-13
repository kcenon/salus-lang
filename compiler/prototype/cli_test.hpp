#pragma once
#include <string>

namespace salus::cli {
int test_command(int argc, char** argv);
// 프로젝트 검증은 선언에서 결정한 검사 경로를 넘긴다. 개별 파일·디렉터리의 테스트 탐색 및 엔진 대조를 같은 실행기가 맡는다.
// root는 검사 대상의 모든 소스가 로컬 import를 찾는 프로젝트의 모듈 뿌리다.
int project_tests(const std::string& target, const char* driver, const std::string& root);
}
