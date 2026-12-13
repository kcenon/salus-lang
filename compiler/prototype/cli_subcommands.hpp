#pragma once

#include "syntax.hpp"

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
void enforce_safety_class(const salus::Program& program, char cls);
void enforce_safety_class(const salus::Program& program, std::optional<char> cli_cls);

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
