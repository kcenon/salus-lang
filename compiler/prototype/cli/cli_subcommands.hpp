#pragma once

#include "analysis.hpp"
#include "syntax.hpp"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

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
