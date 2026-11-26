#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

namespace salus {

static_assert(std::numeric_limits<float>::is_iec559 && std::numeric_limits<float>::digits == 24);

inline float float32_arithmetic(char op, float left, float right) {
    if (op == '+') return left + right;
    if (op == '-') return left - right;
    if (op == '*') return left * right;
    return left / right;
}

inline constexpr double quiet_nan = std::numeric_limits<double>::quiet_NaN();
inline constexpr float quiet_nan32 = std::numeric_limits<float>::quiet_NaN();

// IEEE minimum/maximum을 따르며, NaN인 결과는 정규 quiet NaN으로 낸다.
inline double float_bound(double left, double right, bool minimum) {
    if (std::isnan(left) || std::isnan(right)) return quiet_nan;
    if (left == 0.0 && right == 0.0) {
        const bool negative = minimum ? std::signbit(left) || std::signbit(right)
                                      : std::signbit(left) && std::signbit(right);
        return negative ? -0.0 : 0.0;
    }
    return minimum ? std::min(left, right) : std::max(left, right);
}

} // namespace salus
