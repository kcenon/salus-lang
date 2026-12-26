#pragma once

#include "analysis.hpp"
#include "modules.hpp"
#include "mir.hpp"
#include "syntax.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace salus::cli_sub {

constexpr int exit_ok = 0;
constexpr int exit_diagnosed = 1;
constexpr int exit_usage = 2;
constexpr int exit_limited = 3;

int usage_error(std::string_view problem);
void report(const std::string& path, const salus::Diagnostic& diagnostic);
std::string json_escape(std::string_view text);
std::string entry_file(const std::string& path);

struct AstWalkCallbacks {
    std::function<void(const salus::Statement&, const std::string& fn_name)> on_stmt{};
    std::function<void(const salus::Expr&, const std::string& fn_name, bool has_plaintext_allow, bool in_loop)> on_expr{};
};

void walk_program_ast(const salus::Program& program, const AstWalkCallbacks& callbacks);
bool expr_contains_method(const salus::Expr& root, std::string_view method_name);

struct AuditAllowEntry {
    std::string file;
    int line = 0;
    int column = 0;
    std::string function;
    std::string risk;
    std::string phi;
    std::string reason;
};

struct AuditUnsafeEntry {
    std::string file;
    int line = 0;
    int column = 0;
    std::string function;
    std::string rationale;
};

struct AuditExternEntry {
    std::string file;
    int line = 0;
    int column = 0;
    std::string abi;
    std::string name;
};

struct AuditLiveIoEntry {
    std::string file;
    int line = 0;
    int column = 0;
    std::string function;
    std::string call;
    std::string op;
    std::string category;
    bool may_block = false;
};

struct AuditReport {
    std::string runtime_backend;
    std::vector<AuditAllowEntry> allows;
    std::vector<AuditUnsafeEntry> unsafes;
    std::vector<AuditExternEntry> externs;
    std::vector<AuditLiveIoEntry> live_ios;
};

struct SbomComponentSummary {
    std::string name;
    std::string version;
    std::string type;
    std::string scope;
    std::string license;
    std::string sha256;
    std::string component_class;
};

struct SbomReport {
    std::string format;
    std::string serial_number;
    std::string json;
    std::vector<SbomComponentSummary> components;
};

struct ProvenanceReport {
    bool reproducible = false;
    std::string profile;
    std::string runtime_backend;
    std::string host_release_comparison;
    std::string entry;
    std::string source_digest;
    std::string mir_digest;
    std::string binary_digest;
    std::optional<std::string> lockfile_digest;
    std::optional<std::string> kcenon_lock_digest;
    std::size_t binary_size = 0;
    std::string json;
};

struct DocItemSummary {
    std::string module_name;
    std::string file;
    std::string kind;
    std::string name;
    std::string signature;
    std::string doc;
    int line = 0;
};

AuditReport collect_audit(const salus::Program& program,
                          const salus::detail::Analysis& analysis,
                          const std::vector<salus::modules::File>& files,
                          const std::string& target,
                          const std::string& runtime_backend);
std::string format_audit_json(const AuditReport& report);

SbomReport collect_sbom_report(const std::string& raw_arg,
                               const std::string& target,
                               const salus::Program& program,
                               const std::vector<salus::modules::File>& files,
                               const std::string& cli_backend,
                               const std::string& kcenon_lock_arg,
                               const char* driver,
                               const std::string& format = "cyclonedx",
                               bool require_kcenon_lock = true,
                               const std::vector<std::string>& kcenon_adapters = {});

ProvenanceReport collect_provenance_report(const std::string& raw_arg,
                                           const std::string& target,
                                           const std::vector<salus::modules::File>& files,
                                           const salus::mir::Module& mod,
                                           const std::string& bin_bytes,
                                           const salus::mir::BuildBackendOptions& backend,
                                           const std::string& kcenon_lock_arg,
                                           const char* driver,
                                           bool verify_reproducible,
                                           bool release_profile,
                                           bool require_kcenon_lock = true,
                                           std::string_view display_entry = {});

std::vector<DocItemSummary> collect_doc_summary(const std::vector<salus::modules::File>& files);

void enforce_safety_class(const salus::Program& program, char cls);
void enforce_safety_class(const salus::Program& program, std::optional<char> cli_cls);
void enforce_safety_class(const salus::Program& program, const salus::detail::Analysis* analysis,
                          const salus::detail::Callers* callers, std::optional<char> cli_cls);

int pkg_command(int argc, char** argv);
int bindgen_command(int argc, char** argv);
int sbom_command(int argc, char** argv);
int provenance_command(int argc, char** argv);
int verify_binary_command(int argc, char** argv);
int seal_command(int argc, char** argv);
int unseal_command(int argc, char** argv);
int coverage_matrix_command(int argc, char** argv);
int evidence_command(int argc, char** argv);
int units_command(int argc, char** argv);
int doc_command(int argc, char** argv);

} // namespace salus::cli_sub
