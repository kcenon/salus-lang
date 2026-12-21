#pragma once

#include "syntax.hpp"
#include <cstdint>
#include <map>

namespace salus {

struct Unit {
    std::map<std::string, int> symbols; // 빈 맵은 f64[1]을 나타낸다.
    bool operator==(const Unit&) const = default;
};

// 아핀 사상: value_in_to = scale * value_in_from + offset. 두 필드는 모두
// 정확한 유리수이며, 각각 binary64로 정확히 한 번 올바르게 반올림된다.
// 환산에는 배율과 원점 이동이 모두 필요할 수 있다. 섭씨·화씨 온도점과 온도 차이를 구분해야 오프셋을 두 번 적용하지 않는다.
struct UnitConversion {
    double scale = 1.0;
    double offset = 0.0;
};

Unit parse_unit(std::string_view text, Position pos);

// 두 단위의 곱(divide == false) 또는 몫이다.  한쪽 피연산자가 온도 점(Cel 또는 [degF])이면
// 다른 피연산자가 무차원이더라도
// E_UNIT을 보고한다.
Unit combine_units(Unit left, const Unit& right, bool divide, Position pos);

// 오프셋 척도 위의 위치인 온도 점 단위 Cel과 [degF]에 대해 참이다.
// K, [degR] 및 그 밖의 모든 단위는 비율 단위이다.
bool is_affine_unit(const Unit& unit);

// `unit`의 두 점 사이 차이를 측정하는 비율 단위이다: Cel -> K,
// [degF] -> [degR].  호출자는 점에 대해서만 사용하며, 그 밖의 단위는
// 변경 없이 반환된다.
Unit difference_unit(const Unit& unit);

// `from`에서 `to`로의 변환이다(같은 차원이어야 하며, 아니면 E_UNIT).
//   point -> point, point -> ratio, ratio -> ratio : 허용된다('as' 캐스트).
//   ratio -> point : from_absolute == true일 때만, 즉 원본을 절대 온도로 읽는
//                    명시적 생성자 Cel::from_absolute / DegF::from_absolute를
//                    통해서만 허용된다.
// from_absolute == true이면 원본은 비율 단위, 대상은 점 단위여야 한다.
UnitConversion unit_conversion(const Unit& from, const Unit& to, Position pos,
                               bool from_absolute = false);

// 배율이 이 값 이상이면 0만 i32 범위에 들어간다. 2^31은 -1에 곱할 수 있다.
inline constexpr std::int64_t i32_unit_scale_limit = (std::int64_t{1} << 31) + 1;
std::int64_t i32_unit_scale(const Unit& from, const Unit& to, Position pos);
inline constexpr std::uint64_t i64_unit_scale_limit = (std::uint64_t{1} << 63) + 1;
enum class IntegerUnitContext { Cast, DurationLiteral };
std::uint64_t i64_unit_scale(const Unit& from, const Unit& to, Position pos,
                             IntegerUnitContext context = IntegerUnitContext::Cast);

struct IntegerUnitRatio {
    std::uint64_t num = 1;
    std::uint64_t den = 1;
    std::int32_t overflow = 0; // 0 = exact, 1 = num overflow (den == 1), 2 = den overflow (num == 1)
};
IntegerUnitRatio i32_unit_ratio(const Unit& from, const Unit& to, Position pos);
IntegerUnitRatio i64_unit_ratio(const Unit& from, const Unit& to, Position pos);

double convert_unit_value(double value, double scale, double offset);
std::string unit_text(const Unit& unit);

} // namespace salus
