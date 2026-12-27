#pragma once

#include "cli_subcommands.hpp"
#include "mir.hpp"

#include <optional>
#include <string>
#include <vector>

namespace salus::cli_sub {

std::optional<std::string> resolve_kcenon_lock_path(const std::string& raw_arg,
                                                    const std::string& explicit_lock,
                                                    const char* driver,
                                                    bool force_kcenon = false);

namespace sbom_detail {

salus::mir::BuildBackendOptions resolve_backend_options(const std::string& raw_arg,
                                                        const std::string& cli_backend,
                                                        const std::string& cli_kcenon_prefix,
                                                        const std::string& cli_kcenon_adapters);
std::string compute_mir_digest(const salus::mir::Module& mod);

} // namespace sbom_detail
} // namespace salus::cli_sub
