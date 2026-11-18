#pragma once

#include <functional>

#include "syntax.hpp"

namespace salus {

// Facts the type checker resolved for one expression.
struct MoveFacts {
    bool owned;          // Value is a user struct, or an array of them (moves instead of copying).
    bool has_destructor; // Value's exact type is a struct that declares a destructor.
    bool diverges;       // Expression has the internal never type.
};

// Flow-sensitive affine move analysis of one ordinary function or destructor.
// Throws Diagnostic{pos, "E_MOVE", ...} on the first static misuse.
void check_moves(const Function& fn, const std::function<MoveFacts(const Expr&)>& facts);

} // namespace salus
