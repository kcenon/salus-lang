#pragma once

#include <bit>
#include <cstdint>
#include <limits>
#include <string_view>

namespace salus {

enum class DurationError { None, NonFinite, Overflow };

inline std::string_view duration_error(DurationError error) {
    return error == DurationError::NonFinite
        ? "Duration conversion requires finite seconds"
        : "Duration conversion is outside the signed 64-bit nanosecond range";
}

// binary64의 정확한 값에 10^9을 곱한 뒤 가장 가까운 정수로 한 번 반올림한다.
// 정확히 중간이면 0에서 먼 쪽을 택한다. 부동소수점 곱으로 이중 반올림하지 않는다.
inline DurationError round_duration_seconds(double seconds, std::int64_t& nanos) {
    static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == sizeof(std::uint64_t));
    constexpr std::uint64_t min_magnitude = std::uint64_t{1} << 63;
    constexpr std::uint64_t fraction_mask = (std::uint64_t{1} << 52) - 1;
    constexpr std::uint64_t scale = 1'000'000'000;
    const auto bits = std::bit_cast<std::uint64_t>(seconds);
    const auto exponent = static_cast<int>((bits >> 52) & 0x7ff);
    if (exponent == 0x7ff) return DurationError::NonFinite;
    const int shift = 1023 + 52 - exponent;
    if (shift <= 0) return DurationError::Overflow;
    if (shift > 83) {
        nanos = 0; // 두 정수의 곱은 83비트 미만이다.
        return DurationError::None;
    }
    const auto significand = (std::uint64_t{1} << 52) | (bits & fraction_mask);
    const auto low_product = (significand & 0xffffffff) * scale;
    const auto high_product = (significand >> 32) * scale;
    const auto low = low_product + (high_product << 32);
    const auto high = (high_product >> 32) + (low < low_product);
    if (shift < 64 && (high >> shift) != 0) return DurationError::Overflow;
    const auto magnitude = shift < 64 ? (high << (64 - shift)) | (low >> shift) : high >> (shift - 64);
    const bool roundup = shift <= 64 ? (low >> (shift - 1)) & 1 : (high >> (shift - 65)) & 1;
    const bool negative = (bits & min_magnitude) != 0;
    if (magnitude > min_magnitude - !negative - roundup) return DurationError::Overflow;
    const auto rounded = magnitude + roundup;
    if (rounded == min_magnitude) nanos = std::numeric_limits<std::int64_t>::min();
    else nanos = negative ? -static_cast<std::int64_t>(rounded) : static_cast<std::int64_t>(rounded);
    return DurationError::None;
}

} // namespace salus
