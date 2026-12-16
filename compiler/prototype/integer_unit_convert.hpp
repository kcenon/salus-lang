#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>

namespace salus {

enum class RoundingMode : std::int32_t {
    Trunc = 0,
    Floor = 1,
    Ceil = 2,
    HalfUp = 3,
    HalfEven = 4,
};

inline constexpr std::array<std::string_view, 5> rounding_mode_names{
    "Trunc", "Floor", "Ceil", "HalfUp", "HalfEven"
};

inline std::optional<RoundingMode> rounding_mode_named(std::string_view variant) {
    for (std::size_t i = 0; i < rounding_mode_names.size(); ++i)
        if (variant == rounding_mode_names[i]) return static_cast<RoundingMode>(i);
    return std::nullopt;
}

enum class RatioOverflow : std::int32_t {
    None = 0,
    NumOverflow = 1,
    DenOverflow = 2,
};

namespace detail {

__extension__ using U128 = unsigned __int128;

template <typename SignedInt>
inline bool finish_signed_convert(bool negative, U128 magnitude, SignedInt& out) {
    constexpr auto max_pos = static_cast<U128>(std::numeric_limits<SignedInt>::max());
    constexpr auto max_neg = max_pos + 1;
    if (negative) {
        if (magnitude > max_neg) return false;
        if (magnitude == max_neg) {
            out = std::numeric_limits<SignedInt>::min();
            return true;
        }
        out = -static_cast<SignedInt>(magnitude);
        return true;
    }
    if (magnitude > max_pos) return false;
    out = static_cast<SignedInt>(magnitude);
    return true;
}

template <typename SignedInt>
inline U128 unsigned_magnitude(SignedInt value, bool& negative) {
    using Unsigned = std::make_unsigned_t<SignedInt>;
    negative = value < 0;
    const Unsigned raw = static_cast<Unsigned>(value);
    const Unsigned mag = negative ? static_cast<Unsigned>(Unsigned{0} - raw) : raw;
    return static_cast<U128>(mag);
}

} // namespace detail

template <typename SignedInt>
inline bool eval_int_checked_convert(SignedInt value, std::uint64_t num, std::uint64_t den,
                                     std::int32_t overflow, SignedInt& out) {
    if (value == 0) {
        out = 0;
        return true;
    }
    if (overflow != static_cast<std::int32_t>(RatioOverflow::None)) return false;
    bool negative = false;
    const detail::U128 mag = detail::unsigned_magnitude(value, negative);
    const detail::U128 prod = mag * static_cast<detail::U128>(num);
    const detail::U128 divisor = static_cast<detail::U128>(den);
    if (prod % divisor != 0) return false;
    return detail::finish_signed_convert(negative, prod / divisor, out);
}

template <typename SignedInt>
inline bool eval_int_round_convert(SignedInt value, std::uint64_t num, std::uint64_t den,
                                   std::int32_t overflow, std::int32_t mode, SignedInt& out) {
    if (value == 0) {
        out = 0;
        return true;
    }
    if (overflow == static_cast<std::int32_t>(RatioOverflow::NumOverflow)) return false;
    if (overflow == static_cast<std::int32_t>(RatioOverflow::DenOverflow)) {
        if (mode == static_cast<std::int32_t>(RoundingMode::Ceil) && value > 0) out = 1;
        else if (mode == static_cast<std::int32_t>(RoundingMode::Floor) && value < 0) out = -1;
        else out = 0;
        return true;
    }
    bool negative = false;
    const detail::U128 mag = detail::unsigned_magnitude(value, negative);
    const detail::U128 prod = mag * static_cast<detail::U128>(num);
    const detail::U128 divisor = static_cast<detail::U128>(den);
    const detail::U128 q = prod / divisor;
    const detail::U128 r = prod % divisor;
    bool round_away = false;
    if (r != 0) {
        switch (static_cast<RoundingMode>(mode)) {
        case RoundingMode::Trunc:
            round_away = false;
            break;
        case RoundingMode::Floor:
            round_away = negative;
            break;
        case RoundingMode::Ceil:
            round_away = !negative;
            break;
        case RoundingMode::HalfUp:
            round_away = (r * 2) >= divisor;
            break;
        case RoundingMode::HalfEven:
            round_away = (r * 2) > divisor || ((r * 2) == divisor && (q & 1) != 0);
            break;
        }
    }
    return detail::finish_signed_convert(negative, q + (round_away ? 1 : 0), out);
}

} // namespace salus
