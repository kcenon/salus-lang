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

// 2^-1074 단위에서 모든 유한 크기는 정수 m << shift다.
// m은 최대 53비트이고 shift <= 2045다. 세 제곱의 합의 네 배는
// 덧셈의 자리올림을 포함해 최대 4200비트가 필요하다.
using Words = std::array<std::uint32_t, 132>; // 최하위 워드가 먼저 온다.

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

// 임의의 비트 오프셋에 32비트 워드를 더한다. 처음 시프트한 값은
// 최대 63비트를 쓰므로 누산기 워드를 더할 여유가 남는다.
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
    // 중점은 최대 54비트를 쓰므로 두 배 외적은 55비트에 들어간다.
    const std::uint64_t low = static_cast<std::uint32_t>(mantissa);
    const std::uint64_t high = mantissa >> 32;
    add_shifted(sum, low * low, offset);
    add_shifted(sum, 2 * low * high, offset + 32);
    add_shifted(sum, high * high, offset + 64);
}

// 유한 후보 m << e의 위쪽 반올림 경계는 지수가 바뀌는 지점에서도
// (2m+1) * 2^(e-1)이다. 가장 큰 유한값에서는 이것이 오버플로 경계가 된다.
// 그 정확한 제곱을 합과 비교하되,
// 반 단위를 없애기 위해 양쪽에 4를 곱한다.
// 거리 제곱의 정확한 합을 인접한 두 실수의 중점과 비교한다. 정확한 중점에서는 짝수 반올림 규칙으로 한쪽을 고른다.
bool rounds_at_or_below(const Words& four_sum, std::uint64_t candidate) noexcept {
    const auto [mantissa, shift] = decode(candidate);
    Words midpoint_square{};
    add_square(midpoint_square, 2 * mantissa + 1, 2 * shift);
    for (std::size_t i = four_sum.size(); i-- > 0;) {
        if (four_sum[i] != midpoint_square[i]) return four_sum[i] < midpoint_square[i];
    }
    return (candidate & 1) == 0; // 정확히 중간이다: 짝수 이웃을 선택한다.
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

    // 노름은 가장 큰 축 성분과 그 크기의 두 배 사이에 있다.
    // binary64 지수를 하나 올리면 정규수는 두 배가 되고 비정규수는 적어도
    // 두 배가 된다. 양수 비트 패턴은 순서가 있으며 무한대가 마지막이다.
    std::uint64_t lower = largest;
    std::uint64_t upper = std::min(largest + kHidden, kInfinity);
    while (lower < upper) {
        const auto candidate = lower + (upper - lower) / 2;
        if (rounds_at_or_below(four_sum, candidate)) upper = candidate;
        else lower = candidate + 1;
    }
    return std::bit_cast<double>(lower);
}
