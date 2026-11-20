#pragma once

#include "syntax.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace salus {

// The widened exclusive stop can represent INT32_MAX + 1. Keep the source
// bound convention so a range passed through a function still prints faithfully.
struct I32Range {
    std::int64_t first, past, inclusive;

    static I32Range bounded(std::int32_t first, std::int32_t end, bool inclusive) {
        return {first, static_cast<std::int64_t>(end) + inclusive, inclusive};
    }
    std::int64_t count() const { return first < past ? past - first : 0; }
    std::string text() const {
        return std::to_string(first) + (inclusive ? "..=" : "..") + std::to_string(past - inclusive);
    }
};
static_assert(sizeof(I32Range) == 3 * sizeof(std::int64_t)); // Native LLVM [3 x i64].

bool is_decimal_integer(std::string_view text);
std::int32_t parse_i32_literal(std::string_view digits, bool negative, Position pos);
std::int32_t eval_i32(char op, std::int32_t left, std::int32_t right, Position pos);

} // namespace salus
