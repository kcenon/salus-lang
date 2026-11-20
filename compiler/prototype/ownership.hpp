#pragma once

#include <functional>
#include <map>
#include <optional>
#include <set>

#include "syntax.hpp"

namespace salus {

// Facts the type checker resolved for one expression.
struct MoveFacts {
    bool owned;          // Value is a user struct, or an array of them (moves instead of copying).
    bool has_destructor; // Value's exact type is a struct that declares a destructor.
    bool diverges;       // Expression has the internal never type.
    bool pattern_exhaustive = false; // All possible values match the associated conditional pattern.
    std::optional<std::int64_t> iterations = std::nullopt; // Known for arrays and literal i32 ranges.
};

// Flow-sensitive affine move analysis of one ordinary function or destructor.
// Throws Diagnostic{pos, "E_MOVE", ...} on the first static misuse.
void check_moves(const Function& fn, const std::function<MoveFacts(const Expr&)>& facts);

// Every visible console binding and the field paths moved from it. The empty
// path inside a set represents a move of the whole binding.
using BindingMoves = std::map<std::string, std::set<std::vector<std::string>>>;
BindingMoves check_cell_moves(const Statement& cell, const BindingMoves& before,
                              const std::function<MoveFacts(const Expr&)>& facts);

} // namespace salus
