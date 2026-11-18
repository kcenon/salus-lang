#pragma once

#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <limits>
#include <string>
#include <vector>

namespace salus::mir {

using Index = std::size_t;
inline constexpr Index none = std::numeric_limits<Index>::max();

enum class Type { Unit, I32, F64, Bool, Text };
enum class Op {
    Integer, Float, Boolean, String, Copy, Bind, Unary, Binary, ToFloat,
    Call, Print, Audit, Guard, Branch, Jump, Return
};

// Each operand is a typed frame slot. A Unit result has no slot. Branches
// target instruction indices within the same function. No AST is retained.
struct Instruction {
    Op op;
    Position pos;
    Index dst = none;
    std::vector<Index> args;
    std::string text;      // String bytes, operator, or Guard kind (pre/post/assert).
    std::int32_t integer = 0; // Integer and Boolean constants.
    double number = 0;     // Checked f64 literal; may overflow at execution time.
    Index target = none;   // Call: function index. Branch/Jump: next instruction.
    Index otherwise = none;
};

struct Function {
    std::string name;
    Position pos;
    Type result;
    Index parameters;
    std::vector<Type> slots; // Parameters appear first, in declaration order.
    std::vector<Instruction> code;
};

struct Module {
    std::vector<Function> functions;
    Index entry = none;
};

Module lower(const salus::Program& program); // Runs the common whole-program checker first.
void run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, std::ostream* result);
void emit_llvm(const Module& module, const std::string& source, std::ostream& ir,
               bool hits, bool result);
void build_native(const Module& module, const std::string& source, const std::string& output,
                  const std::string& driver, bool hits, bool result);

} // namespace salus::mir
