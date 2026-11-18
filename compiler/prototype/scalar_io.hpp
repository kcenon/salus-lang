#pragma once

#include <array>
#include <string>
#include <string_view>

namespace salus {

std::string format_number(double value);
std::string format_point(std::string_view type_name, const std::array<double, 3>& mm);
std::string audit_line(std::string_view label);

} // namespace salus
