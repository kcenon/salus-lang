#pragma once

#include "syntax.hpp"
#include <map>

namespace salus {

struct Unit {
    std::map<std::string, int> symbols; // An empty map denotes f64[1].
    bool operator==(const Unit&) const = default;
};

// An affine map: value_in_to = scale * value_in_from + offset.  Both fields are
// exact rationals, each correctly rounded to binary64 exactly once.
struct UnitConversion {
    double scale = 1.0;
    double offset = 0.0;
};

Unit parse_unit(std::string_view text, Position pos);

// Product (divide == false) or quotient of two units.  Reports E_UNIT if either
// operand is a temperature point (Cel or [degF]), even when the other operand
// is dimensionless.
Unit combine_units(Unit left, const Unit& right, bool divide, Position pos);

// True for the temperature point units Cel and [degF] (positions on an offset
// scale).  K, [degR] and every other unit are ratio units.
bool is_affine_unit(const Unit& unit);

// The ratio unit measuring differences of two points of `unit`: Cel -> K and
// [degF] -> [degR].  Callers use it only for points; any other unit is
// returned unchanged.
Unit difference_unit(const Unit& unit);

// Conversion from `from` to `to` (same dimension required; E_UNIT otherwise).
//   point -> point, point -> ratio, ratio -> ratio : allowed (an 'as' cast).
//   ratio -> point : only with from_absolute == true, i.e. through the explicit
//                    constructors Cel::from_absolute / DegF::from_absolute,
//                    which read the source as an absolute temperature.
// from_absolute == true requires a ratio source and a point target.
UnitConversion unit_conversion(const Unit& from, const Unit& to, Position pos,
                               bool from_absolute = false);

double convert_unit_value(double value, double scale, double offset);
std::string unit_text(const Unit& unit);

} // namespace salus
