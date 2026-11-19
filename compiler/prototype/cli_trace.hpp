#pragma once

#include <string>

namespace salus::cli {
int trace_command(int argc, char** argv);
int impact_command(const std::string& target, const std::string& range, bool json);
}
