#pragma once

#include <string>
#include <string_view>

namespace salus {

std::string format_number(double value);
std::string audit_line(std::string_view label);

} // namespace salus
