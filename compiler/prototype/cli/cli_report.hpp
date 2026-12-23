#pragma once

#include "analysis.hpp"
#include "cli_subcommands.hpp"
#include "cli_test.hpp"
#include "cli_trace.hpp"
#include "mir.hpp"
#include "modules.hpp"
#include "project.hpp"
#include "syntax.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace salus::cli {

struct ReportPathNormalizer {
    std::filesystem::path base_dir;
    std::vector<std::filesystem::path> stdlib_dirs;

    explicit ReportPathNormalizer(const std::filesystem::path& base, const char* driver = nullptr);
    std::string normalize(const std::string& raw) const;
    bool is_stdlib(const std::string& path_or_normalized) const;
};

struct BuildReportRequest {
    std::string report_dir;
    std::string report_format = "both";
    std::string raw_arg;
    std::optional<std::string> manifest_path;
    std::optional<salus::project::Manifest> manifest;
    std::string entry_path;
    std::string output_binary;
    const std::vector<salus::modules::File>& files;
    const salus::Program& program;
    const salus::detail::Analysis& analysis;
    const salus::mir::Module& mir_module;
    salus::mir::BuildBackendOptions backend;
    bool backend_cli_set = false;
    bool release_build = false;
    std::string target_triple;
    std::optional<char> safety_class;
    std::vector<std::string> evidence_files;
    bool verify_reproducible = false;
    const char* driver = nullptr;
};

struct BuildReportOutcome {
    int trace_status = 0;
    bool trace_enabled = false;
    bool reproducible = false;
    std::string build_report_json_path;
    std::string build_report_md_path;
    std::string build_report_html_path;
};

struct VerifyReportRequest {
    std::string report_dir;
    std::string report_format = "both";
    std::string manifest_path;
    salus::project::Manifest manifest;
    std::optional<std::string> requirements_effective;
    std::vector<std::string> evidence_files;
    std::optional<std::string> binary_path;
    bool verify_reproducible = false;
    int entry_check_status = 0;
    const std::vector<salus::modules::File>& entry_files;
    const salus::Program& entry_program;
    const salus::detail::Analysis& entry_analysis;
    const std::optional<salus::mir::Module>& entry_mir;
    const TraceReport& trace_report;
    const ProjectTestReport& test_report;
    std::string runtime_backend = "standalone";
    const char* driver = nullptr;
};

struct VerifyReportOutcome {
    bool reproducible = false;
    std::string verification_report_json_path;
    std::string verification_report_md_path;
    std::string verification_report_html_path;
};

bool emit_build_report(const BuildReportRequest& req, BuildReportOutcome& out, std::string& error_out);
bool emit_verify_report(const VerifyReportRequest& req, VerifyReportOutcome& out, std::string& error_out);

} // namespace salus::cli
