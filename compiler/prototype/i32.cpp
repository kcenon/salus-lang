#include "i32.hpp"

#include <limits>
#include <stdexcept>
#include <string>

namespace salus {

namespace {

using Limits = std::numeric_limits<std::int32_t>;

constexpr std::int64_t kMin = Limits::min();
constexpr std::int64_t kMax = Limits::max();

} // namespace

bool is_decimal_integer(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

std::int32_t parse_i32_literal(std::string_view digits, bool negative, Position pos) {
    if (!is_decimal_integer(digits)) {
        throw Diagnostic{pos, "E_TYPE", "i32 literal must consist of one or more decimal digits"};
    }
    // Magnitude limit: 2147483648 for negative literals, 2147483647 otherwise.
    const std::int64_t limit = negative ? -kMin : kMax;
    std::int64_t magnitude = 0;
    for (char c : digits) {
        const std::int64_t digit = c - '0';
        if (magnitude > (limit - digit) / 10) {
            throw Diagnostic{pos, "E_TYPE", "i32 literal is out of range [-2147483648, 2147483647]"};
        }
        magnitude = magnitude * 10 + digit;
    }
    // Value lies within [kMin, kMax], so the narrowing conversion is exact.
    return static_cast<std::int32_t>(negative ? -magnitude : magnitude);
}

std::int32_t eval_i32(char op, std::int32_t left, std::int32_t right, Position pos) {
    const std::int64_t a = left;
    const std::int64_t b = right;
    std::int64_t result = 0;
    switch (op) {
    case '+':
        result = a + b;
        break;
    case '-':
        result = a - b;
        break;
    case '*':
        result = a * b;
        break;
    case '/':
        if (b == 0) {
            throw Diagnostic{pos, "E_RUNTIME", "i32 division by zero"};
        }
        result = a / b; // Truncates toward zero; min / -1 is caught by the range check.
        break;
    default:
        throw std::logic_error(std::string("eval_i32: unsupported operator '") + op + "'");
    }
    if (result < kMin || result > kMax) {
        throw Diagnostic{pos, "E_RUNTIME", std::string("i32 overflow in `") + op + "`"};
    }
    return static_cast<std::int32_t>(result);
}

} // namespace salus
