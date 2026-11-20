#pragma once

#include <string>
#include <optional>

namespace salus::cli {
int trace_command(int argc, char** argv);
int trace_sources(const std::string& path, const std::optional<std::string>& inventory, bool json);
int impact_command(const std::string& target, const std::string& range, bool json);
}
