#include "i32.hpp"
#include "units.hpp"

#include <limits>
#include <stdexcept>
#include <string>

namespace salus {

namespace {

using Limits = std::numeric_limits<std::int32_t>;

constexpr std::int64_t kMin = Limits::min();
constexpr std::int64_t kMax = Limits::max();

int digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string_view integer_digits(std::string_view spelling, int base) {
    return base == 10 ? spelling : spelling.substr(2);
}

} // namespace

bool is_decimal_integer(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

int integer_base(std::string_view spelling) {
    if (spelling.starts_with("0x")) return 16;
    if (spelling.starts_with("0b")) return 2;
    return 10;
}

bool is_integer_literal(std::string_view spelling) {
    const int base = integer_base(spelling);
    const auto digits = integer_digits(spelling, base);
    if (digits.empty()) return false;
    const int first = digit_value(digits.front());
    if (first < 0 || first >= base) return false;
    for (char c : digits.substr(1)) {
        if (c == '_') continue;
        const int value = digit_value(c);
        if (value < 0 || value >= base) return false;
    }
    return true;
}

std::optional<std::uint64_t> parse_integer_magnitude(std::string_view spelling) {
    if (!is_integer_literal(spelling)) return std::nullopt;
    const auto base = static_cast<unsigned>(integer_base(spelling));
    std::uint64_t magnitude = 0;
    for (char c : integer_digits(spelling, base)) {
        if (c == '_') continue;
        const auto digit = static_cast<unsigned>(digit_value(c));
        if (magnitude > (std::numeric_limits<std::uint64_t>::max() - digit) / base)
            return std::nullopt;
        magnitude = magnitude * base + digit;
    }
    return magnitude;
}

// 부호를 별도로 받아 양수 최댓값보다 절댓값이 하나 큰 INT32_MIN 리터럴도 정확히 읽는다.
std::int32_t parse_i32_literal(std::string_view spelling, bool negative, Position pos) {
    if (!is_integer_literal(spelling))
        throw Diagnostic{pos, "E_TYPE", "i32 literal must be an integer written in decimal, hexadecimal or binary"};
    const auto magnitude = parse_integer_magnitude(spelling);
    const auto limit = static_cast<std::uint64_t>(negative ? -kMin : kMax);
    if (!magnitude || *magnitude > limit)
        throw Diagnostic{pos, "E_TYPE", "i32 literal is out of range [-2147483648, 2147483647]"};
    const auto value = static_cast<std::int64_t>(*magnitude);
    return static_cast<std::int32_t>(negative ? -value : value);
}

// 나눗셈의 0과 최솟값을 −1로 나누는 경우를 검사한다. 호스트 정수 오버플로 대신 Salus의 위치 있는 진단을 돌려준다.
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
        result = a / b; // 0 쪽으로 버림한다. min / -1은 범위 검사에서 잡힌다.
        break;
    case '%':
        // 나머지는 `/`와 같은 버림 나눗셈의 나머지라 부호가 왼쪽 피연산자를 따른다.
        // 0으로 나누기와 min % -1은 `/`와 같은 조건이므로 같은 패닉으로 보고한다.
        if (b == 0) {
            throw Diagnostic{pos, "E_RUNTIME", "i32 division by zero"};
        }
        if (a == kMin && b == -1) {
            throw Diagnostic{pos, "E_RUNTIME", "i32 overflow in `%`"};
        }
        result = a % b;
        break;
    default:
        throw std::logic_error(std::string("eval_i32: unsupported operator '") + op + "'");
    }
    if (result < kMin || result > kMax) {
        throw Diagnostic{pos, "E_RUNTIME", std::string("i32 overflow in `") + op + "`"};
    }
    return static_cast<std::int32_t>(result);
}

std::int8_t eval_i8(char op, std::int8_t left, std::int8_t right, Position pos) {
    constexpr std::int32_t kMin8 = std::numeric_limits<std::int8_t>::min();
    constexpr std::int32_t kMax8 = std::numeric_limits<std::int8_t>::max();
    std::int32_t result = 0;
    switch (op) {
    case '+': result = static_cast<std::int32_t>(left) + static_cast<std::int32_t>(right); break;
    case '-': result = static_cast<std::int32_t>(left) - static_cast<std::int32_t>(right); break;
    case '*': result = static_cast<std::int32_t>(left) * static_cast<std::int32_t>(right); break;
    case '/':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "i8 division by zero"};
        if (left == kMin8 && right == -1) throw Diagnostic{pos, "E_RUNTIME", "i8 overflow in `/`" };
        return static_cast<std::int8_t>(left / right);
    case '%':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "i8 division by zero"};
        if (left == kMin8 && right == -1) throw Diagnostic{pos, "E_RUNTIME", "i8 overflow in `%`"};
        return static_cast<std::int8_t>(left % right);
    default:
        throw std::logic_error(std::string("eval_i8: unsupported operator '") + op + "'");
    }
    if (result < kMin8 || result > kMax8) {
        throw Diagnostic{pos, "E_RUNTIME", std::string("i8 overflow in `") + op + "`"};
    }
    return static_cast<std::int8_t>(result);
}

std::int16_t eval_i16(char op, std::int16_t left, std::int16_t right, Position pos) {
    constexpr std::int32_t kMin16 = std::numeric_limits<std::int16_t>::min();
    constexpr std::int32_t kMax16 = std::numeric_limits<std::int16_t>::max();
    std::int32_t result = 0;
    switch (op) {
    case '+': result = static_cast<std::int32_t>(left) + static_cast<std::int32_t>(right); break;
    case '-': result = static_cast<std::int32_t>(left) - static_cast<std::int32_t>(right); break;
    case '*': result = static_cast<std::int32_t>(left) * static_cast<std::int32_t>(right); break;
    case '/':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "i16 division by zero"};
        if (left == kMin16 && right == -1) throw Diagnostic{pos, "E_RUNTIME", "i16 overflow in `/`"};
        return static_cast<std::int16_t>(left / right);
    case '%':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "i16 division by zero"};
        if (left == kMin16 && right == -1) throw Diagnostic{pos, "E_RUNTIME", "i16 overflow in `%`"};
        return static_cast<std::int16_t>(left % right);
    default:
        throw std::logic_error(std::string("eval_i16: unsupported operator '") + op + "'");
    }
    if (result < kMin16 || result > kMax16) {
        throw Diagnostic{pos, "E_RUNTIME", std::string("i16 overflow in `") + op + "`"};
    }
    return static_cast<std::int16_t>(result);
}

std::int64_t eval_i64(char op, std::int64_t left, std::int64_t right, Position pos) {
    constexpr auto kMin64 = std::numeric_limits<std::int64_t>::min();
    constexpr auto kMax64 = std::numeric_limits<std::int64_t>::max();
    switch (op) {
    case '+':
        if ((right > 0 && left > kMax64 - right) || (right < 0 && left < kMin64 - right))
            throw Diagnostic{pos, "E_RUNTIME", "i64 overflow in `+`"};
        return left + right;
    case '-':
        if ((right < 0 && left > kMax64 + right) || (right > 0 && left < kMin64 + right))
            throw Diagnostic{pos, "E_RUNTIME", "i64 overflow in `-`"};
        return left - right;
    case '*': {
        if (left == 0 || right == 0) return 0;
        const bool neg = (left < 0) != (right < 0);
        const auto abs_u = [](std::int64_t v) -> std::uint64_t {
            return v < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
        };
        const std::uint64_t ua = abs_u(left);
        const std::uint64_t ub = abs_u(right);
        constexpr auto max_u = static_cast<std::uint64_t>(kMax64);
        const std::uint64_t limit = neg ? (max_u + 1) : max_u;
        if (ua > limit / ub) throw Diagnostic{pos, "E_RUNTIME", "i64 overflow in `*`"};
        const std::uint64_t prod = ua * ub;
        if (neg) {
            if (prod == max_u + 1) return kMin64;
            return -static_cast<std::int64_t>(prod);
        }
        return static_cast<std::int64_t>(prod);
    }
    case '/':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "i64 division by zero"};
        if (left == kMin64 && right == -1) throw Diagnostic{pos, "E_RUNTIME", "i64 overflow in `/`"};
        return left / right;
    case '%':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "i64 division by zero"};
        if (left == kMin64 && right == -1) throw Diagnostic{pos, "E_RUNTIME", "i64 overflow in `%`"};
        return left % right;
    default:
        throw std::logic_error(std::string("eval_i64: unsupported operator '") + op + "'");
    }
}

std::uint32_t eval_u32(char op, std::uint32_t left, std::uint32_t right, Position pos) {
    constexpr auto kMaxU32 = std::numeric_limits<std::uint32_t>::max();
    switch (op) {
    case '+':
        if (right > kMaxU32 - left) throw Diagnostic{pos, "E_RUNTIME", "u32 overflow in `+`"};
        return left + right;
    case '-':
        if (left < right) throw Diagnostic{pos, "E_RUNTIME", "u32 overflow in `-`"};
        return left - right;
    case '*': {
        const std::uint64_t prod = static_cast<std::uint64_t>(left) * static_cast<std::uint64_t>(right);
        if (prod > kMaxU32) throw Diagnostic{pos, "E_RUNTIME", "u32 overflow in `*`"};
        return static_cast<std::uint32_t>(prod);
    }
    case '/':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "u32 division by zero"};
        return left / right;
    case '%':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "u32 division by zero"};
        return left % right;
    default:
        throw std::logic_error(std::string("eval_u32: unsupported operator '") + op + "'");
    }
}

std::uint64_t eval_u64(char op, std::uint64_t left, std::uint64_t right, Position pos) {
    constexpr auto kMaxU64 = std::numeric_limits<std::uint64_t>::max();
    switch (op) {
    case '+':
        if (right > kMaxU64 - left) throw Diagnostic{pos, "E_RUNTIME", "u64 overflow in `+`"};
        return left + right;
    case '-':
        if (left < right) throw Diagnostic{pos, "E_RUNTIME", "u64 overflow in `-`"};
        return left - right;
    case '*':
        if (left != 0 && right > kMaxU64 / left) throw Diagnostic{pos, "E_RUNTIME", "u64 overflow in `*`"};
        return left * right;
    case '/':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "u64 division by zero"};
        return left / right;
    case '%':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "u64 division by zero"};
        return left % right;
    default:
        throw std::logic_error(std::string("eval_u64: unsupported operator '") + op + "'");
    }
}

std::uint64_t eval_usize(char op, std::uint64_t left, std::uint64_t right, Position pos) {
    constexpr auto kMaxU64 = std::numeric_limits<std::uint64_t>::max();
    switch (op) {
    case '+':
        if (right > kMaxU64 - left) throw Diagnostic{pos, "E_RUNTIME", "usize overflow in `+`"};
        return left + right;
    case '-':
        if (left < right) throw Diagnostic{pos, "E_RUNTIME", "usize overflow in `-`"};
        return left - right;
    case '*':
        if (left != 0 && right > kMaxU64 / left) throw Diagnostic{pos, "E_RUNTIME", "usize overflow in `*`"};
        return left * right;
    case '/':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "usize division by zero"};
        return left / right;
    case '%':
        if (right == 0) throw Diagnostic{pos, "E_RUNTIME", "usize division by zero"};
        return left % right;
    default:
        throw std::logic_error(std::string("eval_usize: unsupported operator '") + op + "'");
    }
}

bool is_bitwise_op(std::string_view op) {
    return op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>";
}

std::int8_t eval_i8_bit(std::string_view op, std::int8_t left, std::int8_t right, Position pos) {
    if (op == "&") return static_cast<std::int8_t>(left & right);
    if (op == "|") return static_cast<std::int8_t>(left | right);
    if (op == "^") return static_cast<std::int8_t>(left ^ right);
    if (op == "<<") {
        if (right < 0 || right >= 8)
            throw Diagnostic{pos, "E_RUNTIME", "i8 shift count out of range [0, 7]"};
        return static_cast<std::int8_t>(static_cast<std::uint8_t>(left) << static_cast<unsigned>(right));
    }
    if (op == ">>") {
        if (right < 0 || right >= 8)
            throw Diagnostic{pos, "E_RUNTIME", "i8 shift count out of range [0, 7]"};
        return static_cast<std::int8_t>(left >> right);
    }
    throw std::logic_error("eval_i8_bit: unsupported operator '" + std::string(op) + "'");
}

std::int16_t eval_i16_bit(std::string_view op, std::int16_t left, std::int16_t right, Position pos) {
    if (op == "&") return static_cast<std::int16_t>(left & right);
    if (op == "|") return static_cast<std::int16_t>(left | right);
    if (op == "^") return static_cast<std::int16_t>(left ^ right);
    if (op == "<<") {
        if (right < 0 || right >= 16)
            throw Diagnostic{pos, "E_RUNTIME", "i16 shift count out of range [0, 15]"};
        return static_cast<std::int16_t>(static_cast<std::uint16_t>(left) << static_cast<unsigned>(right));
    }
    if (op == ">>") {
        if (right < 0 || right >= 16)
            throw Diagnostic{pos, "E_RUNTIME", "i16 shift count out of range [0, 15]"};
        return static_cast<std::int16_t>(left >> right);
    }
    throw std::logic_error("eval_i16_bit: unsupported operator '" + std::string(op) + "'");
}

std::uint8_t eval_u8_bit(std::string_view op, std::uint8_t left, std::uint8_t right, Position pos) {
    if (op == "&") return static_cast<std::uint8_t>(left & right);
    if (op == "|") return static_cast<std::uint8_t>(left | right);
    if (op == "^") return static_cast<std::uint8_t>(left ^ right);
    if (op == "<<") {
        if (right >= 8)
            throw Diagnostic{pos, "E_RUNTIME", "u8 shift count out of range [0, 7]"};
        return static_cast<std::uint8_t>(left << right);
    }
    if (op == ">>") {
        if (right >= 8)
            throw Diagnostic{pos, "E_RUNTIME", "u8 shift count out of range [0, 7]"};
        return static_cast<std::uint8_t>(left >> right);
    }
    throw std::logic_error("eval_u8_bit: unsupported operator '" + std::string(op) + "'");
}

std::uint16_t eval_u16_bit(std::string_view op, std::uint16_t left, std::uint16_t right, Position pos) {
    if (op == "&") return static_cast<std::uint16_t>(left & right);
    if (op == "|") return static_cast<std::uint16_t>(left | right);
    if (op == "^") return static_cast<std::uint16_t>(left ^ right);
    if (op == "<<") {
        if (right >= 16)
            throw Diagnostic{pos, "E_RUNTIME", "u16 shift count out of range [0, 15]"};
        return static_cast<std::uint16_t>(left << right);
    }
    if (op == ">>") {
        if (right >= 16)
            throw Diagnostic{pos, "E_RUNTIME", "u16 shift count out of range [0, 15]"};
        return static_cast<std::uint16_t>(left >> right);
    }
    throw std::logic_error("eval_u16_bit: unsupported operator '" + std::string(op) + "'");
}

std::int32_t eval_i32_bit(std::string_view op, std::int32_t left, std::int32_t right, Position pos) {
    if (op == "&") return left & right;
    if (op == "|") return left | right;
    if (op == "^") return left ^ right;
    if (op == "<<") {
        if (right < 0 || right >= 32)
            throw Diagnostic{pos, "E_RUNTIME", "i32 shift count out of range [0, 31]"};
        return static_cast<std::int32_t>(static_cast<std::uint32_t>(left) << static_cast<unsigned>(right));
    }
    if (op == ">>") {
        if (right < 0 || right >= 32)
            throw Diagnostic{pos, "E_RUNTIME", "i32 shift count out of range [0, 31]"};
        return left >> right;
    }
    throw std::logic_error("eval_i32_bit: unsupported operator '" + std::string(op) + "'");
}

std::int64_t eval_i64_bit(std::string_view op, std::int64_t left, std::int64_t right, Position pos) {
    if (op == "&") return left & right;
    if (op == "|") return left | right;
    if (op == "^") return left ^ right;
    if (op == "<<") {
        if (right < 0 || right >= 64)
            throw Diagnostic{pos, "E_RUNTIME", "i64 shift count out of range [0, 63]"};
        return static_cast<std::int64_t>(static_cast<std::uint64_t>(left) << static_cast<unsigned>(right));
    }
    if (op == ">>") {
        if (right < 0 || right >= 64)
            throw Diagnostic{pos, "E_RUNTIME", "i64 shift count out of range [0, 63]"};
        return left >> right;
    }
    throw std::logic_error("eval_i64_bit: unsupported operator '" + std::string(op) + "'");
}

std::uint32_t eval_u32_bit(std::string_view op, std::uint32_t left, std::uint32_t right, Position pos) {
    if (op == "&") return left & right;
    if (op == "|") return left | right;
    if (op == "^") return left ^ right;
    if (op == "<<") {
        if (right >= 32)
            throw Diagnostic{pos, "E_RUNTIME", "u32 shift count out of range [0, 31]"};
        return left << right;
    }
    if (op == ">>") {
        if (right >= 32)
            throw Diagnostic{pos, "E_RUNTIME", "u32 shift count out of range [0, 31]"};
        return left >> right;
    }
    throw std::logic_error("eval_u32_bit: unsupported operator '" + std::string(op) + "'");
}

std::uint64_t eval_u64_bit(std::string_view op, std::uint64_t left, std::uint64_t right, Position pos) {
    if (op == "&") return left & right;
    if (op == "|") return left | right;
    if (op == "^") return left ^ right;
    if (op == "<<") {
        if (right >= 64)
            throw Diagnostic{pos, "E_RUNTIME", "u64 shift count out of range [0, 63]"};
        return left << right;
    }
    if (op == ">>") {
        if (right >= 64)
            throw Diagnostic{pos, "E_RUNTIME", "u64 shift count out of range [0, 63]"};
        return left >> right;
    }
    throw std::logic_error("eval_u64_bit: unsupported operator '" + std::string(op) + "'");
}

std::uint64_t eval_usize_bit(std::string_view op, std::uint64_t left, std::uint64_t right, Position pos) {
    if (op == "&") return left & right;
    if (op == "|") return left | right;
    if (op == "^") return left ^ right;
    if (op == "<<") {
        if (right >= 64)
            throw Diagnostic{pos, "E_RUNTIME", "usize shift count out of range [0, 63]"};
        return left << right;
    }
    if (op == ">>") {
        if (right >= 64)
            throw Diagnostic{pos, "E_RUNTIME", "usize shift count out of range [0, 63]"};
        return left >> right;
    }
    throw std::logic_error("eval_usize_bit: unsupported operator '" + std::string(op) + "'");
}

std::int32_t eval_i32_scale(std::int32_t value, std::int64_t factor, Position pos) {
    if (factor <= 0 || factor > i32_unit_scale_limit)
        throw std::logic_error("eval_i32_scale: invalid scale factor");
    const auto result = value * factor; // 정적 환산기의 배율 상한으로 곱은 int64에 들어간다.
    if (result < kMin || result > kMax)
        throw Diagnostic{pos, "E_RUNTIME", "i32 unit conversion overflow"};
    return static_cast<std::int32_t>(result);
}

std::int64_t eval_i64_scale(std::int64_t value, std::uint64_t factor, Position pos) {
    if (factor == 0 || factor > i64_unit_scale_limit)
        throw std::logic_error("eval_i64_scale: invalid scale factor");
    constexpr auto max = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    constexpr auto min_magnitude = max + 1;
    const bool negative = value < 0;
    // INT64_MIN의 양의 크기는 u64에서 계산한다. 검사 전에는 부호 있는 곱셈을 하지 않는다.
    const auto magnitude = negative ? std::uint64_t{0} - static_cast<std::uint64_t>(value) : static_cast<std::uint64_t>(value);
    if (magnitude > (negative ? min_magnitude : max) / factor)
        throw Diagnostic{pos, "E_RUNTIME", "i64 unit conversion overflow"};
    const auto product = magnitude * factor;
    if (product == min_magnitude) return std::numeric_limits<std::int64_t>::min();
    const auto converted = static_cast<std::int64_t>(product);
    return negative ? -converted : converted;
}

} // namespace salus
