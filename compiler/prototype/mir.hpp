#pragma once

#include "syntax.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace salus::mir {

using Index = std::size_t;
inline constexpr Index none = std::numeric_limits<Index>::max();

struct Type {
    enum Kind { Unit, I32, F64, Bool, Text, Phi, PatientId, Array, Struct, Channel, TaskScope, Atomic,
                PointLps, PointRas, AffineLpsRas, AffineRasLps };
    Kind kind;
    Index shape; // Array or nominal struct layout index, none for a scalar.
    constexpr Type(Kind k = Unit, Index s = none) : kind(k), shape(s) {}
    auto operator<=>(const Type&) const = default;
};

constexpr bool is_point(Type type) { return type == Type::PointLps || type == Type::PointRas; }
constexpr bool is_affine(Type type) { return type == Type::AffineLpsRas || type == Type::AffineRasLps; }

constexpr const char* spatial_label(Type type) {
    switch (type.kind) {
    case Type::PointLps: return "Point3<Lps>";
    case Type::PointRas: return "Point3<Ras>";
    case Type::AffineLpsRas: return "Affine<Lps,Ras>::flip_xy";
    case Type::AffineRasLps: return "Affine<Ras,Lps>::flip_xy";
    default: throw std::logic_error("expected a point or affine transform");
    }
}

struct ArrayShape {
    Type element;
    std::int32_t length;
};

struct StructShape {
    std::vector<Type> fields; // Declaration order.
    Index destructor = none;  // A lowered function taking a borrowed self.
};

enum class Op {
    Integer, Float, Boolean, String, Copy, Bind, Unary, Binary, ToFloat,
    Scale, Protect, MakePoint, AffineFlip, ApplyAffine, Distance,
    MakeArray, RepeatArray, IndexArray, MakeStruct, Field, TakeField, Drop,
    ChannelNew, Send, Receive, ScopeOpen, TimedOpen, ScopeJoin, ScopeClose, Spawn,
    ClockNow, SleepUntil, AtomicNew, AtomicLoad, AtomicStore, JumpExpired, JumpCancelled, CancelReturn,
    Call, Print, Format, Audit, Guard, Branch, Jump, Return,
    ReadLine, TextField, TextFieldCount, TextByteLen, TextContainsOnly
};

// Each operand is a typed frame slot. A Unit result has no slot. Branches
// target instruction indices within the same function. No AST is retained.
// Copy and Bind transfer move-only values and clear the source. MakeStruct
// receives fields in declaration order after their expressions have run.
// Field and IndexArray borrow owned children, TakeField removes a field.
// Spawn's first argument is the scope, followed by the target function's captured arguments.
// ScopeJoin waits for children. ScopeClose leaves the group, consumes matching cancellation,
// rejoins an expired group, and yields its completion flag. JumpExpired(group) and
// JumpCancelled branch to target when true, otherwise fall through without source branch hits.
// CancelReturn propagates cancellation after normal drops, bypassing postconditions.
// Drop lists the owning slots to clear and destroy, in execution order.
// Format concatenates the display text of its already evaluated operands, in
// order, into a Text result; format_units[i] is the unit suffix of args[i].
// ReadLine has no operands and a Text result; it flushes program output, then
// reads one line from standard input. TextField(value, separator, index) => Text,
// TextFieldCount(value, separator) => I32, TextByteLen(value) => I32 and
// TextContainsOnly(value, alphabet) => Bool take already evaluated operands.
struct Instruction {
    Op op;
    Position pos;
    Index dst = none;
    std::vector<Index> args;
    std::string text;      // String bytes, operator, output unit suffix, or Guard kind.
    std::int32_t integer = 0; // Integer and Boolean constants.
    double number = 0;     // f64 literal or Scale conversion factor.
    // Scale only: additive offset of an affine (temperature point) conversion.
    // Scale computes number * x, then adds offset, as two separately rounded
    // binary64 operations; a factor of 1 or an offset of 0 is skipped.
    double offset = 0;
    Index target = none;   // Call target, branch/jump destination, or field index.
    Index otherwise = none;
    // Format only, parallel to args: the canonical unit_text of a quantity
    // operand, or an empty string for every other operand.
    std::vector<std::string> format_units;
};

struct Function {
    std::string name;
    Position pos;
    Type result;
    Index parameters;
    std::vector<Type> slots; // Parameters appear first, in declaration order.
    std::vector<Instruction> code;
    std::vector<Index> owners; // Owning slots in allocation order. Projections and destructor self can borrow.
    Index protected_result = none; // On panic, drop the pending result after the parameters.
};

struct Module {
    std::vector<Function> functions;
    Index entry = none;
    bool tasks = false; // Route the entry point through the cooperative scheduler.
    std::vector<ArrayShape> arrays;
    std::vector<StructShape> structures;

    bool owns(Type type) const {
        while (type.kind == Type::Array) type = arrays.at(type.shape).element;
        return type.kind == Type::Struct;
    }
};

Module lower(const salus::Program& program); // Runs the common whole-program checker first.
void run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, const RunOptions& options);
void emit_llvm(const Module& module, const std::string& source, std::ostream& ir,
               bool hits, const RunOptions& options, bool sanitize_native);
void build_native(const Module& module, const std::string& source, const std::string& output,
                  const std::string& driver, bool hits, const RunOptions& options, bool sanitize_native);

} // namespace salus::mir
