#pragma once

#include "syntax.hpp"

#include <atomic>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace salus::detail { struct Analysis; }

namespace salus::mir {

using Index = std::size_t;
inline constexpr Index none = std::numeric_limits<Index>::max();

struct Type {
    enum Kind { Unit, I32, F64, Bool, Text, Phi, PatientId, Array, Struct, Channel, TaskScope, Atomic,
                PointLps, PointRas, AffineLpsRas, AffineRasLps, Range };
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
    std::vector<std::vector<Type>> variants; // Enum layouts: i32 tag followed by the active payload.
    const std::vector<Type>& layout(std::int32_t tag) const {
        return variants.empty() ? fields : variants.at(tag);
    }
};

enum class Op {
    Integer, Float, Boolean, String, Copy, Bind, Unary, Binary, ToFloat,
    Scale, Protect, MakePoint, AffineFlip, ApplyAffine, Distance,
    MakeArray, RepeatArray, IndexArray, TakeElement, MakeStruct, Field, TakeField, Drop,
    ChannelNew, Send, Receive, ScopeOpen, TimedOpen, ScopeJoin, ScopeClose, Spawn, SpawnJob, NextJob,
    ClockNow, SleepUntil, AtomicNew, AtomicLoad, AtomicStore, JumpExpired, JumpCancelled, CancelReturn,
    Call, Print, Format, Audit, Guard, Branch, Jump, Return,
    ReadLine, TextField, TextFieldCount, TextByteLen, TextContainsOnly,
    Site, Unreachable, MakeRange, RangeHasNext, RangeTake
};

// Each operand is a typed frame slot. A Unit result has no slot. Branches
// target instruction indices within the same function. No AST is retained.
// Copy and Bind transfer move-only values and clear the source. MakeStruct
// receives fields in declaration order after their expressions have run.
// Field and IndexArray borrow owned children; TakeField and TakeElement move them out.
// MakeRange takes i32 bounds and an inclusive flag in integer. RangeTake
// advances a private range snapshot and returns an i32 after RangeHasNext.
// Spawn and SpawnJob take a scope followed by captured arguments. SpawnJob has one
// additional, final priority operand. NextJob takes the scope
// and yields the i32 result of its earliest uncollected SpawnJob.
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
// Site exists only in debug lowering: it precedes the code of one source
// statement or contract, has no operands, and its target is the innermost
// visible Binding of the function (none when nothing is in scope).
struct Instruction {
    Op op;
    Position pos;
    Index dst = none;
    std::vector<Index> args;
    std::string text;      // String bytes, operator, output unit suffix, or Guard kind.
    std::int32_t integer = 0; // Integer/Boolean constants; active layout for enum construction and projections.
    double number = 0;     // f64 literal or Scale conversion factor.
    // Scale only: additive offset of an affine (temperature point) conversion.
    // Scale computes number * x, then adds offset, as two separately rounded
    // binary64 operations; a factor of 1 or an offset of 0 is skipped.
    double offset = 0;
    Index target = none;   // Call target, branch/jump destination, field index or Site scope.
    Index otherwise = none;
    // Format only, parallel to args: the canonical unit_text of a quantity
    // operand, or an empty string for every other operand.
    std::vector<std::string> format_units;
};

// Debug lowering only: a named source binding. Each links the next older
// binding visible at the same point, so one index names a whole lexical scope,
// shadowed names included. Parameters come first, in declaration order.
struct Binding {
    std::string name;
    Index slot;       // none for a void binding.
    Index previous;   // Next older visible binding, or none.
    std::string type; // Checked source type spelling, e.g. f64[mg].
    std::string unit; // Display suffix of a quantity, else empty.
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
    std::vector<Binding> bindings; // Debug lowering only.
    std::vector<Index> debug_scopes; // Lexical scope at each instruction; empty for ordinary lowering.
};

// A debug session observing the interpreter. Hooks arrive from one cooperative
// task at a time. Values reach a session already rendered for display, with
// every string masked; aggregates and handles are opaque.
struct DebugLocal {
    std::string name, type, value;
    std::int32_t atomic = 0; // A live AtomicI32 handle in this run; zero for other bindings.
};

class LiveCode;

struct DebugFrame {
    std::uint64_t id;
    std::string name;
    Position pos; // Current site of the frame (parser position).
    std::vector<DebugLocal> locals;
    unsigned revision = 1;
};

struct DebugSite {
    std::uint64_t task, frame;
    std::size_t depth;  // Call depth within the task, from one.
    Position pos;       // Parser position; columns count characters.
    bool line_entry;    // First site, new line, or a backward jump within this frame.
    const Instruction* instruction;
    unsigned revision = 1;
};

struct DebugPredicate;
using DebugEvaluate = std::function<bool(const DebugPredicate&)>;
using DebugStack = std::function<std::vector<DebugFrame>()>;

class Debugger {
public:
    virtual ~Debugger() = default;
    LiveCode* live = nullptr;
    virtual std::uint64_t task_started() = 0;
    virtual void task_finished(std::uint64_t task) noexcept = 0;
    // Called before a site runs; returns when execution may continue.
    // `stack` lists the paused task's frames, innermost first.
    virtual void site(const DebugSite& at, const DebugStack& stack,
                      const DebugEvaluate& evaluate) = 0;
    // Emitted at the cause before language cleanup. kind is a fixed runtime
    // category, never diagnostic text or program input.
    virtual void panic(const DebugSite& at, const char* kind, bool unwinding, const DebugStack& stack) = 0;
    virtual void data_change(const DebugSite& at, std::int32_t cell, std::int32_t previous,
                             std::int32_t value, const DebugStack& stack) = 0;
    std::uint64_t frame_started() { return ++frames_; }

private:
    std::atomic<std::uint64_t> frames_{0};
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

// Runs the common whole-program checker first. Debug lowering adds a Site
// before every statement and contract plus the bindings they can observe.
Module lower(const salus::Program& program, bool debug = false);
Module lower(const salus::Program& program, const detail::Analysis& analysis, bool debug = false);
std::optional<int> run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, const RunOptions& options, Debugger* debugger = nullptr);

// Runs a debug-lowered module under a source debugger: on the terminal
// (commands from standard input, debugger output on standard error), or as the
// editor bridge (commands on descriptor 3, JSON events on descriptor 4).
// Returns true on normal completion, false when the client ends the session.
bool debug(const Module& module, const std::string& path, std::string_view source, bool editor,
           std::ostream& out, std::ostream& audit, std::ostream* hits, const RunOptions& options,
           std::optional<int>* result = nullptr, bool playback = false, std::vector<ReloadPoint>* reloads = nullptr);
// True when descriptors 3 (readable) and 4 (writable) are open for --editor.
bool editor_channels_open();
void emit_llvm(const Module& module, const std::string& source, std::ostream& ir,
               bool hits, const RunOptions& options, bool sanitize_native);
void build_native(const Module& module, const std::string& source, const std::string& output,
                  const std::string& driver, bool hits, const RunOptions& options, bool sanitize_native);

struct NativeTestOutput { int status; std::string out, err; };
NativeTestOutput run_native_test(const Module& module, const std::string& source, const std::string& driver,
                                 const std::string& input, const RunOptions& options);

} // namespace salus::mir
