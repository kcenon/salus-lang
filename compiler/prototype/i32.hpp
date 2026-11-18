#pragma once

#include "syntax.hpp"

#include <cstdint>
#include <string_view>

namespace salus {

bool is_decimal_integer(std::string_view text);
std::int32_t parse_i32_literal(std::string_view digits, bool negative, Position pos);
std::int32_t eval_i32(char op, std::int32_t left, std::int32_t right, Position pos);

} // namespace salus
