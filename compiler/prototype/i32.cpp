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

// 부호를 별도로 받아 양수 최댓값보다 절댓값이 하나 큰 INT32_MIN 리터럴도 정확히 읽는다.
std::int32_t parse_i32_literal(std::string_view digits, bool negative, Position pos) {
    if (!is_decimal_integer(digits)) {
        throw Diagnostic{pos, "E_TYPE", "i32 literal must consist of one or more decimal digits"};
    }
    // 크기 한계: 음수 리터럴은 2147483648, 그 밖에는 2147483647이다.
    const std::int64_t limit = negative ? -kMin : kMax;
    std::int64_t magnitude = 0;
    for (char c : digits) {
        const std::int64_t digit = c - '0';
        if (magnitude > (limit - digit) / 10) {
            throw Diagnostic{pos, "E_TYPE", "i32 literal is out of range [-2147483648, 2147483647]"};
        }
        magnitude = magnitude * 10 + digit;
    }
    // 값이 [kMin, kMax] 안에 있으므로 축소 변환은 정확하다.
    return static_cast<std::int32_t>(negative ? -magnitude : magnitude);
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
    default:
        throw std::logic_error(std::string("eval_i32: unsupported operator '") + op + "'");
    }
    if (result < kMin || result > kMax) {
        throw Diagnostic{pos, "E_RUNTIME", std::string("i32 overflow in `") + op + "`"};
    }
    return static_cast<std::int32_t>(result);
}

} // namespace salus
