#pragma once

#include <array>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>

namespace salus {

std::optional<std::string> read_bytes(std::istream& input);

std::string format_number(double value);
std::string format_point(std::string_view type_name, const std::array<double, 3>& mm);
std::string audit_line(std::string_view label);

bool read_text_line(std::istream& input, std::string& line);
bool valid_utf8(std::string_view value);
std::string_view text_field(std::string_view value, std::string_view separator, std::int32_t index);
std::int32_t text_field_count(std::string_view value, std::string_view separator);
std::int32_t text_byte_len(std::string_view value);
bool text_contains_only(std::string_view value, std::string_view alphabet);

} // namespace salus
