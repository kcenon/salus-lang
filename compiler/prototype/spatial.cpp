#include "spatial.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <limits>

namespace {

static_assert(std::numeric_limits<double>::is_iec559 && std::numeric_limits<double>::digits == 53 &&
              sizeof(double) == sizeof(std::uint64_t), "spatial coordinates require IEEE binary64");

constexpr std::uint64_t kSign = 1ull << 63;
constexpr std::uint64_t kHidden = 1ull << 52;
constexpr std::uint64_t kInfinity = 0x7ff0'0000'0000'0000ull;

// In units of 2^-1074 every finite magnitude is an integer m << shift.
// m has at most 53 bits and shift <= 2045. Four times the sum of three
// squares needs at most 4200 bits, including the carries from addition.
using Words = std::array<std::uint32_t, 132>; // Least significant word first.

struct Magnitude {
    std::uint64_t mantissa;
    unsigned shift;
};

Magnitude decode(std::uint64_t positive_bits) noexcept {
    const auto exponent = static_cast<unsigned>(positive_bits >> 52);
    const auto fraction = positive_bits & (kHidden - 1);
    if (exponent == 0) return {fraction, 0};
    return {kHidden | fraction, exponent - 1};
}

// Add a 32-bit word at an arbitrary bit offset. Its first shifted value
// uses at most 63 bits, leaving room to add the accumulator word.
void add_word(Words& sum, std::uint32_t word, unsigned offset) noexcept {
    std::uint64_t carry = std::uint64_t{word} << (offset % 32);
    for (std::size_t i = offset / 32; carry; ++i) {
        assert(i < sum.size());
        carry += sum[i];
        sum[i] = static_cast<std::uint32_t>(carry);
        carry >>= 32;
    }
}

void add_shifted(Words& sum, std::uint64_t value, unsigned offset) noexcept {
    add_word(sum, static_cast<std::uint32_t>(value), offset);
    add_word(sum, static_cast<std::uint32_t>(value >> 32), offset + 32);
}

void add_square(Words& sum, std::uint64_t mantissa, unsigned offset) noexcept {
    // The midpoint uses at most 54 bits, so the double cross product fits in 55.
    const std::uint64_t low = static_cast<std::uint32_t>(mantissa);
    const std::uint64_t high = mantissa >> 32;
    add_shifted(sum, low * low, offset);
    add_shifted(sum, 2 * low * high, offset + 32);
    add_shifted(sum, high * high, offset + 64);
}

// The upper rounding boundary of a finite candidate m << e is
// (2m+1) * 2^(e-1), including at exponent transitions. At the largest
// finite value this gives the overflow boundary. Compare its exact square
// against the sum, multiplying both by four to eliminate the half unit.
bool rounds_at_or_below(const Words& four_sum, std::uint64_t candidate) noexcept {
    const auto [mantissa, shift] = decode(candidate);
    Words midpoint_square{};
    add_square(midpoint_square, 2 * mantissa + 1, 2 * shift);
    for (std::size_t i = four_sum.size(); i-- > 0;) {
        if (four_sum[i] != midpoint_square[i]) return four_sum[i] < midpoint_square[i];
    }
    return (candidate & 1) == 0; // Exactly halfway: select the even neighbour.
}

} // namespace

extern "C" double salus_hypot3(double dx, double dy, double dz) noexcept {
    const std::array axes{std::bit_cast<std::uint64_t>(dx) & ~kSign,
                          std::bit_cast<std::uint64_t>(dy) & ~kSign,
                          std::bit_cast<std::uint64_t>(dz) & ~kSign};
    const auto largest = *std::max_element(axes.begin(), axes.end());
    if (largest >= kInfinity) return std::numeric_limits<double>::infinity();
    if (std::count(axes.begin(), axes.end(), 0ull) >= 2) return std::bit_cast<double>(largest);

    Words four_sum{};
    for (auto bits : axes) {
        const auto [mantissa, shift] = decode(bits);
        add_square(four_sum, mantissa, 2 * shift + 2);
    }

    // The norm lies between the largest axis and twice its magnitude.
    // Bumping a binary64 exponent doubles a normal and at least doubles a
    // subnormal. Positive bit patterns are ordered, with infinity last.
    std::uint64_t lower = largest;
    std::uint64_t upper = std::min(largest + kHidden, kInfinity);
    while (lower < upper) {
        const auto candidate = lower + (upper - lower) / 2;
        if (rounds_at_or_below(four_sum, candidate)) upper = candidate;
        else lower = candidate + 1;
    }
    return std::bit_cast<double>(lower);
}
