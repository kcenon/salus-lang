#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace salus::cli {

struct TraceGroupSummary {
    std::size_t total = 0;
    std::size_t implemented = 0;
    std::size_t verified = 0;
};

struct TraceRowSummary {
    std::string id;
    std::string kind;
    std::string hazard;
    bool external = false;
    std::optional<std::string> parent;
    std::vector<std::string> groups;
    std::size_t impl_count = 0;
    std::size_t test_count = 0;
    std::size_t evidence_count = 0;
    bool has_passing_evidence = false;
};

struct TraceIssueSummary {
    std::string file;
    int line = 0;
    int column = 0;
    std::string code;
    std::string message;
    std::string id;
};

struct TraceReport {
    int status = 0;
    bool all_inputs_checked = true;
    std::string json;
    std::vector<TraceRowSummary> rows;
    std::vector<TraceIssueSummary> issues;
    std::map<std::string, TraceGroupSummary> groups;
    std::size_t evidence_records_count = 0;
    bool has_evidence_inputs = false;
};

int trace_command(int argc, char** argv);
// 소스의 구현·검증 표지를 모으고, 외부 목록을 지정했으면 구현이나 테스트가 없는 ID도 결과에 포함한다.
// root는 프로젝트의 모듈 뿌리다. 없으면 path가 디렉터리일 때 그 디렉터리, 파일일 때 그 파일의 디렉터리에서 찾는다.
int trace_sources(const std::string& path, const std::optional<std::string>& inventory, bool json,
                  const std::optional<std::string>& root = std::nullopt,
                  const std::vector<std::string>& evidence = {});
TraceReport collect_trace_report(const std::string& path, const std::optional<std::string>& inventory,
                                 const std::optional<std::string>& root = std::nullopt,
                                 const std::vector<std::string>& evidence = {},
                                 bool emit_text = false,
                                 bool require_non_empty = true,
                                 const std::function<std::string(const std::string&)>& format_path = {});
int impact_command(const std::string& target, const std::string& range, bool json);
}
