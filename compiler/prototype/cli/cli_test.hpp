#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace salus::cli {

struct TestCaseSummary {
    std::string name;
    std::string file;
    int line = 0;
    std::string status;
    std::optional<std::string> test_id;
    std::vector<std::string> verifies;
    std::optional<std::string> failure_code;
    std::optional<std::string> failure_message;
    std::vector<std::string> engines;
    std::optional<std::string> reason;
};

struct TestErrorSummary {
    std::string file;
    int line = 0;
    std::string code;
    std::string message;
};

struct ProjectTestReport {
    int exit_code = 0;
    std::string engines;
    std::vector<std::string> engine_sets;
    std::size_t total = 0;
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t unsupported = 0;
    std::size_t without_ast = 0;
    std::size_t errors = 0;
    std::vector<TestCaseSummary> cases;
    std::vector<TestErrorSummary> error_list;
    std::string json;
};

int test_command(int argc, char** argv);
// 프로젝트 검증은 선언에서 결정한 검사 경로를 넘긴다. 개별 파일·디렉터리의 테스트 탐색 및 엔진 대조를 같은 실행기가 맡는다.
// root는 검사 대상의 모든 소스가 로컬 import를 찾는 프로젝트의 모듈 뿌리다.
int project_tests(const std::string& target, const char* driver, const std::string& root);
ProjectTestReport run_project_tests_report(const std::string& target, const char* driver, const std::string& root,
                                           bool emit_stdout = true,
                                           const std::function<std::string(const std::string&)>& format_path = {});
}
