#pragma once

#include "syntax.hpp"
#include <map>

namespace salus {

struct Unit {
    std::map<std::string, int> symbols; // An empty map denotes f64[1].
    bool operator==(const Unit&) const = default;
};

Unit parse_unit(std::string_view text, Position pos);
Unit combine_units(Unit left, const Unit& right, bool divide, Position pos);
double conversion_factor(const Unit& from, const Unit& to, Position pos);
std::string unit_text(const Unit& unit);

} // namespace salus
