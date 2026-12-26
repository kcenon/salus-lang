#pragma once

#include "syntax.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace salus {

// 넓힌 배타적 끝값은 INT32_MAX + 1을 표현할 수 있다. 함수를 거쳐 전달된 범위도
// 충실하게 출력되도록 소스의 경계 관례를 유지한다.
// 포함 구간의 끝이 INT32_MAX여도 다음 값을 나타낼 수 있도록 종료 경계를 넓은 정수로 보관한다.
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
static_assert(sizeof(I32Range) == 3 * sizeof(std::int64_t)); // 네이티브 LLVM [3 x i64].

bool is_decimal_integer(std::string_view text);
int integer_base(std::string_view spelling);
bool is_integer_literal(std::string_view spelling);
std::optional<std::uint64_t> parse_integer_magnitude(std::string_view spelling);
std::int32_t parse_i32_literal(std::string_view spelling, bool negative, Position pos);
std::int8_t eval_i8(char op, std::int8_t left, std::int8_t right, Position pos);
std::int16_t eval_i16(char op, std::int16_t left, std::int16_t right, Position pos);
std::int32_t eval_i32(char op, std::int32_t left, std::int32_t right, Position pos);
std::int64_t eval_i64(char op, std::int64_t left, std::int64_t right, Position pos);
std::uint32_t eval_u32(char op, std::uint32_t left, std::uint32_t right, Position pos);
std::uint64_t eval_u64(char op, std::uint64_t left, std::uint64_t right, Position pos);
std::uint64_t eval_usize(char op, std::uint64_t left, std::uint64_t right, Position pos);
bool is_bitwise_op(std::string_view op);
std::int8_t eval_i8_bit(std::string_view op, std::int8_t left, std::int8_t right, Position pos);
std::int16_t eval_i16_bit(std::string_view op, std::int16_t left, std::int16_t right, Position pos);
std::uint8_t eval_u8_bit(std::string_view op, std::uint8_t left, std::uint8_t right, Position pos);
std::uint16_t eval_u16_bit(std::string_view op, std::uint16_t left, std::uint16_t right, Position pos);
std::int32_t eval_i32_bit(std::string_view op, std::int32_t left, std::int32_t right, Position pos);
std::int64_t eval_i64_bit(std::string_view op, std::int64_t left, std::int64_t right, Position pos);
std::uint32_t eval_u32_bit(std::string_view op, std::uint32_t left, std::uint32_t right, Position pos);
std::uint64_t eval_u64_bit(std::string_view op, std::uint64_t left, std::uint64_t right, Position pos);
std::uint64_t eval_usize_bit(std::string_view op, std::uint64_t left, std::uint64_t right, Position pos);
std::int32_t eval_i32_scale(std::int32_t value, std::int64_t factor, Position pos);
std::int64_t eval_i64_scale(std::int64_t value, std::uint64_t factor, Position pos);

} // namespace salus
