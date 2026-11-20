#pragma once

#include "trace_links.hpp"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace salus {

namespace coop {
class ScheduleRun;
class ScheduleTape;
inline constexpr std::size_t kJobLimit = 256; // Uncollected jobs per scope and outstanding jobs in the native pool.
}
namespace replay { struct Fingerprint; }

enum class JobPriority : std::int32_t { Low, Normal, High };
inline constexpr std::array<std::string_view, 3> job_priority_names{"Low", "Normal", "High"};
using WorkerPriorities = std::vector<std::vector<JobPriority>>; // One ordered list of accepted grades per native worker.

inline std::optional<JobPriority> job_priority_named(std::string_view variant) {
    for (std::size_t i = 0; i < job_priority_names.size(); ++i)
        if (variant == job_priority_names[i]) return static_cast<JobPriority>(i);
    return std::nullopt;
}

inline constexpr int call_limit = 256; // Includes the entry frame in all execution engines.
inline constexpr int cleanup_call_reserve = 32; // Extra frames available to destructors and their callees.

struct Position {
    int line = 1;
    int column = 1;
    auto operator<=>(const Position&) const = default;
};

struct Diagnostic {
    Position pos;
    std::string code;
    std::string message;
};

struct TypeRef {
    Position pos;
    std::string name; // Normalized spelling, with token boundaries preserved inside unit expressions.
};

struct Statement;

struct FieldName {
    Position pos;
    std::string name;
};

enum class VariantForm { Unit, Tuple, Record };

struct PatternField {
    FieldName field;   // Named field, empty for a tuple slot.
    FieldName binder;  // "_" discards the slot.
};

struct Pattern {
    enum class Kind { Wildcard, Boolean, Integer, Variant, Binding, String, JobPriority };
    Kind kind;
    Position pos;
    std::int32_t lo = 0, hi = 0; // Inclusive bounds; false and true are 0 and 1.
    std::string path{}; // Qualified variant or the name of a whole-value binding.
    Position variant_pos{};
    VariantForm form = VariantForm::Unit;
    std::vector<PatternField> fields{};
    bool rest = false; // '..' in a record pattern.
    std::string literal{}; // Decoded bytes of a string pattern, including embedded NULs.
};

struct MatchArm {
    std::vector<Pattern> patterns;
    std::optional<std::size_t> guard; // Indices into the match expression's args.
    std::size_t value;
};

struct Expr {
    enum class Kind {
        Number, String, Name, Format, Call, Method, Unary, Binary, Cast,
        Boolean, // text is exactly "true" or "false"; pos at the keyword.
        If,      // args = condition, then Block, optional else (Block or nested If); pos at 'if'.
        Match,   // args[0] is the subject, then guards and values in source order.
        IfLet,   // Two match arms: the written pattern(s) and a fallback (empty block if omitted).
        Block,   // statements in body; pos at the opening brace.
        Array,   // [a, b, ...]; args are the elements (possibly none); pos at '['.
        Repeat,  // [value; N]; args = initializer; text = literal length digits; pos at '['.
        Index,   // receiver[index]; args = receiver, index; pos at the opening '['.
        Construct, // text names the struct; fields and initializer arguments follow source order.
        Field,     // text names the field; args[0] is the receiver.
        Await,     // operand.await; args[0] is the operand; pos at 'await'.
        Scope,     // task::scope(async |text| block); args[0] is the Block; pos at 'task'.
        Timeout,   // task::timeout_at(deadline, async |text| block); text = binder name,
                   // args[0] = absolute i32 deadline, args[1] = Block; pos at 'task'.
        While,     // args = condition, Block; no arms; pos at 'while'.
        WhileLet,  // args = subject, Block; one arm (written patterns, no guard, value 1);
                   // pos at 'while'.
        For,       // for pattern in iterable block: args = iterable, Block; one arm (written
                   // patterns, no guard, value 1); pos at 'for'. Synchronous only.
        Break,     // No args or text; pos at 'break'. Loop legality is checked later.
        Continue,  // No args or text; pos at 'continue'. Loop legality is checked later.
        Assign,    // args = target, value; text = "=", "+=", "-=", "*=" or "/=" as written
                   // (compound forms are not desugared); pos at the operator. The checker
                   // validates the target; the assignment itself is unit-valued.
        Range,     // lower..upper or lower..=upper: args = lower, upper (both always present);
                   // text is exactly ".." or "..="; pos at the operator. Non-associative and
                   // looser than '||'. The checker decides the element type (Range<i32>).
    };
    Kind kind;
    Position pos;
    std::string text; // Number spelling, decoded string, path, method, operator or cast type.
    std::string unit; // For a number with a unit, the contents of the brackets.
    std::vector<Expr> args; // Method receiver first. Format contains text segments and holes in order.
    int height = 1; // Tree height (leaf = 1); maintained and bounded by the parser.
    std::vector<Statement> body; // Block statements (Kind::Block only).
    std::vector<FieldName> fields; // Named initializers (Kind::Construct only).
    std::vector<MatchArm> arms; // Match, IfLet, WhileLet and For.
    bool implicit_else = false; // IfLet without a written failure block yields void on a mismatch.
};

struct Statement {
    enum class Kind { Let, Expression, Return, Tail, LetElse };
    Kind kind;
    Position pos;
    std::string name;
    TypeRef annotation; // Empty for an inferred binding.
    std::vector<Expr> values; // LetElse: subject, then the optional failure block.
    std::vector<Pattern> patterns{}; // LetElse only; a let without else must be irrefutable.
    bool is_mutable = false; // Let or LetElse written with 'var': every name it binds is mutable.
};

struct Parameter {
    Position pos;
    std::string name;
    TypeRef type;
    bool exported = false; // Structure fields can be exported.
};

struct Contract {
    enum class Kind { Pre, Post };
    Kind kind;
    Position pos;        // Position of the 'pre' / 'post' keyword.
    std::string binding; // Optional post binder name; empty when absent (always empty for Pre).
    Expr predicate;
};

struct Function {
    Position pos;
    std::string name;
    std::vector<Parameter> params;
    TypeRef result; // "void" when omitted.
    std::vector<Statement> body;
    std::vector<Contract> contracts; // In declaration order.
    bool is_async = false;           // Declared as 'async fn'.
    bool exported = false;
    bool is_test = false;            // A top-level #[test] entry.
    TraceLinks trace;
};

struct EnumVariant {
    FieldName name;
    VariantForm form = VariantForm::Unit;
    std::vector<Parameter> fields;
};

struct Structure {
    Position pos;
    std::string name;
    std::vector<Parameter> fields;
    std::optional<Function> destructor; // ~Name, with an implicit self parameter of type Name.
    bool exported = false;
    // Enums share the nominal aggregate namespace and move semantics of structs.
    std::optional<std::vector<EnumVariant>> variants;
};

struct ReloadPoint {
    std::uint64_t task;
    std::uint32_t revision; // Revision of the frame at the time of the edit.
    Position position;
};

struct Program {
    std::vector<Function> functions;
    std::vector<Structure> structures;
    std::string module_name;
    std::vector<std::string> imports;
};

inline bool is_comparison(std::string_view op) {
    return op == "==" || op == "!=" || op == "<" || op == ">" || op == "<=" || op == ">=";
}

inline bool is_short_circuit(std::string_view op) {
    return op == "&&" || op == "||";
}

// The text of an Expr::Kind::Range node; "..=" includes the upper bound.
inline bool is_range_operator(std::string_view op) {
    return op == ".." || op == "..=";
}

inline bool is_inclusive_range(std::string_view op) {
    return op == "..=";
}

// Scheduling options of the cooperative task runtime; owned by the driver.
struct RunOptions {
    bool child_first = false;            // Run a spawned child before resuming its parent.
    std::ostream* task_trace = nullptr;  // Optional scheduler trace sink.
    bool newest_first = false;           // Enqueue a newly spawned child ahead of older ready tasks.
    std::ostream* result_trace = nullptr; // Optional successful entry-point result.
    coop::ScheduleRun* choices = nullptr; // Opt-in exploration or replay at cooperative scheduling points.
    coop::ScheduleTape* tape = nullptr;    // Observes or replays the actual dispatches and clock jumps.
    std::istream* input = nullptr;        // Fixed input for this run; otherwise use program stdin.
    const replay::Fingerprint* fingerprint = nullptr; // Identity embedded in a checked native replay.
    unsigned job_workers = 0;             // Zero selects the single-task reference executor.
    std::ostream* job_stats = nullptr;    // Optional native pool measurements, written by the coordinator.
    WorkerPriorities worker_priorities{}; // Empty selects the original shared dispatch queue.
};

inline bool select_schedule(std::string_view order, RunOptions& options) {
    if (order != "receiver-first" && order != "sender-first" && order != "deadline-first" &&
        order != "store-first" && order != "load-first") return false;
    options.child_first = order == "sender-first";
    options.newest_first = order == "load-first";
    return true;
}

Program parse(std::string_view source);
// Editor check: on valid source the same Program as parse(). Otherwise appends up to `limit`
// diagnostics in source order, the first being the one parse() throws, resuming at the next
// statement, import or declaration. A Program returned with diagnostics must not be analyzed.
Program parse_for_check(std::string_view source, std::vector<Diagnostic>& diagnostics, std::size_t limit);
Expr parse_expression(std::string_view source); // One complete expression, as used by debugger conditions.
Statement parse_repl_cell(std::string_view source);
void check(const Program& program, bool require_main = true);
void execute(const Program& program, std::ostream& out); // Check all functions before running main.
void execute(const Program& program, std::ostream& out, std::ostream& audit);
void execute(const Program& program, std::ostream& out, std::ostream& audit, RunOptions options);

} // namespace salus
