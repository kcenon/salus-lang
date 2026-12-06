#pragma once

#include <array>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>

namespace salus {

std::optional<std::string> read_bytes(std::istream& input);

std::string format_number(double value);
std::string format_float32(float value);
std::string format_point(std::string_view type_name, const std::array<double, 3>& mm);
std::string audit_line(std::string_view label);

struct EntryOutcome;
void report_entry_outcome(EntryOutcome result, std::ostream& audit, std::ostream* trace);

// 줄 읽기와 UTF-8 검사를 공유해 엔진별로 EOF나 잘못된 입력을 다르게 다루는 일을 막는다.
bool read_text_line(std::istream& input, std::string& line);
bool valid_utf8(std::string_view value);
std::string_view text_field(std::string_view value, std::string_view separator, std::int32_t index);
std::int32_t text_field_count(std::string_view value, std::string_view separator);
std::int32_t text_byte_len(std::string_view value);
bool text_contains_only(std::string_view value, std::string_view alphabet);
// 정수 범위 타입 역직렬화의 스칼라 종류 코드다: 0=u8, 1=u16, 2=u32, 3=i32, 4=i64.
std::optional<std::int64_t> parse_decimal_scalar(std::string_view value, std::int32_t scalar_kind);
bool text_parse_int_ok(std::string_view value, std::int32_t scalar_kind);
std::int64_t text_parse_int_value(std::string_view value, std::int32_t scalar_kind);

} // namespace salus
