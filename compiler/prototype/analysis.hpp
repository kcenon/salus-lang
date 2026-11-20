#pragma once

#include "syntax.hpp"
#include "units.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace salus::detail {

enum class Frame { Lps, Ras };

// Int32 is a plain signed 32-bit integer; it never carries a unit and never
// converts implicitly to or from f64.
// Channel is an opaque, shareable handle of a bounded Channel<i32>. TaskScope
// is the type of a task::scope binder; no type spelling names it.
// Atomic is an opaque, Copy handle of a shared sequentially consistent i32
// cell (AtomicI32); copies and clones share the same cell.
enum class Kind { Void, Never, Number, Int32, Bool, Text, Point, Affine, Phi, PatientId, Array, Struct,
                  Channel, TaskScope, Atomic, JobPriority, Range };

struct StructInfo;

struct Type {
    Kind kind = Kind::Void;
    Unit unit;                  // Number only; empty means dimensionless.
    // Number only. True for a quantity: written with a unit (f64[1] and 0.25[1]
    // included) or derived from one. False for a bare, untagged f64, whose
    // magnitude has no scale and to which `as` may attach any unit verbatim.
    bool quantity = false;
    Frame frame = Frame::Lps;   // Point frame, or Affine source frame.
    Frame target = Frame::Lps;  // Affine destination frame.
    std::shared_ptr<const Type> element; // Array only: shared immutable element type.
    std::int32_t length = 0;             // Array only: logical length.
    int rank = 0;                        // Includes array layers inferred across separate let bindings.
    const StructInfo* structure = nullptr;
};

struct FieldLayout {
    std::vector<Type> fields; // Declaration order, independent of initialization order.
    std::unordered_map<std::string, std::size_t> field_indices;
};

struct VariantInfo : FieldLayout {
    const EnumVariant* decl = nullptr;
    std::int32_t tag = 0;
};

struct StructInfo : FieldLayout {
    const Structure* decl = nullptr;
    std::vector<VariantInfo> variants;
    std::unordered_map<std::string, std::size_t> variant_indices;
    std::vector<const Function*> destructors; // Own and reachable field destructors.
    bool protected_fields = false;
    enum class State { New, Resolving, Ready } state = State::New;
    int depth = 0;
};

using StructTable = std::map<std::string, StructInfo>;

// SleepUntil (time::sleep_until(i32) => void) is always the operand of an
// Await; ClockNow (time::now() => i32) is a synchronous clock read.
enum class Builtin { None, Println, LogInfo, TraceAudit, Assert, PhiNew, PointNew, AffineFlip,
                     ChannelBounded, SleepUntil, ClockNow, AtomicNew,
                     // io::read_line() => str: impure blocking read of one UTF-8 input line.
                     ReadLine,
                     // Pure operations on unprotected text: text::field(str, str, i32) => str,
                     // text::field_count(str, str) => i32, text::byte_len(str) => i32 and
                     // text::contains_only(str, str) => bool.
                     TextField, TextFieldCount, TextByteLen, TextContainsOnly,
                     // Cel::from_absolute(T) / DegF::from_absolute(T): the only conversion of
                     // an unprotected ratio temperature quantity (e.g. K, [degR]) into an affine
                     // point; ExprInfo::number and ::offset hold the exact conversion.
                     FromAbsolute };

// ChannelSend / ChannelRecv are always the operand of an Await. Spawn's single
// argument is a user Call whose ExprInfo holds the async callee. AtomicLoad /
// AtomicStore are synchronous sequentially consistent operations.
enum class Method { None, Clone, Distance, Len, ChannelSend, ChannelRecv, Spawn, SpawnJob, NextJob,
                    AtomicLoad, AtomicStore };

struct ExprInfo {
    Type type;
    bool pattern_exhaustive = false;  // Subject of an irrefutable conditional pattern.
    bool mutable_binding = false;    // Name resolves to a reassignable local.
    bool i32_context = false;
    bool had_array_context = false;
    double number = 1.0;              // Literal value, or scale factor of a numeric cast / FromAbsolute.
    double offset = 0.0;              // Additive offset of a numeric cast / FromAbsolute (affine units).
    Builtin builtin = Builtin::None;  // Resolved builtin of a Call.
    const Function* callee = nullptr; // Resolved user function of a Call.
    const VariantInfo* variant = nullptr; // Unit, tuple or named enum constructor.
    Method method = Method::None;     // Resolved method of a Method expression.
    std::size_t field_index = 0;      // Field projection.
    std::vector<std::size_t> field_indices; // Initializers in source order.
    std::optional<std::int32_t> i32_literal; // Includes the sign of an immediate negative literal.
};

struct PatternBinding {
    std::string name;
    std::size_t index; // Payload index excluding the tag; unused for a whole-value binding.
    Type type;
};

struct PatternInfo {
    const VariantInfo* variant = nullptr;
    std::vector<PatternBinding> bindings;
};

struct Signature {
    std::vector<Type> params;
    Type result;
};

struct Analysis {
    StructTable structures;
    std::map<std::string, const Function*> functions;
    std::unordered_map<const Function*, Signature> signatures;
    std::unordered_map<const Expr*, ExprInfo> exprs;
    std::unordered_map<const Statement*, Type> locals; // Binding types after applying annotations.
    std::unordered_map<const Pattern*, PatternInfo> patterns;
    const Function* main = nullptr;
};

// Functions start a fresh scope. A branch sees its parent until the branch ends.
template<class T, bool writable = false>
struct Bindings {
    std::conditional_t<writable, Bindings, const Bindings>* parent = nullptr;
    std::unordered_map<std::string, T> locals;

    const T* find(const std::string& name) const { return lookup(this, name); }
    T* find(const std::string& name) requires writable { return lookup(this, name); }

private:
    template<class Scope>
    static auto lookup(Scope* scope, const std::string& name) -> decltype(&scope->locals.begin()->second) {
        for (; scope; scope = scope->parent) {
            const auto it = scope->locals.find(name);
            if (it != scope->locals.end()) return &it->second;
        }
        return nullptr;
    }
};

using Callers = std::unordered_map<const Function*, std::vector<const Function*>>;
using FunctionSet = std::unordered_set<const Function*>;
FunctionSet reaching_callers(const Callers& callers, const FunctionSet& seeds);
Analysis analyze(const Program& program, bool require_main = true, Callers* callers = nullptr);
void collect_diagnostics(const Program& program, bool require_main, std::size_t limit,
                         std::vector<Diagnostic>& diagnostics);
void analyze_document(const Program& program, Analysis& analysis);
std::optional<int> execute_checked(const Analysis& analysis, std::ostream& out, std::ostream& audit,
                                   const RunOptions& options);

// The spelling diagnostics use for a checked type, e.g. f64[mg] or Phi<str>.
std::string type_spelling(const Type& type);

} // namespace salus::detail
