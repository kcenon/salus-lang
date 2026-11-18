// Salus engine: static checking and execution of a parsed Program.
//
// Design overview
// ---------------
// * `Checker` performs every static rule (names, arity, types, units, frames
//   and PHI protection) and produces an `Analysis`: function signatures plus a
//   side table mapping each `Expr*` to its resolved type and call/method/cast
//   information.
// * `Interpreter` evaluates the program using that side table only. It never
//   recomputes types, so checking and evaluation cannot diverge.
// * `execute` always runs the checker first on the very program it is going to
//   run, so a statically invalid program produces no output at all.
//
// Diagnostics never contain source lines, string literal contents or values of
// protected data; they only mention types, units, frames and identifiers.

#include "i32.hpp"
#include "syntax.hpp"
#include "units.hpp"

#include <array>
#include <cctype>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus {
namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

[[noreturn]] void fail(Position pos, const char* code, std::string message) {
    throw Diagnostic{pos, code, std::move(message)};
}

bool is_space(char c) {
    return std::isspace(static_cast<unsigned char>(c)) != 0;
}

bool is_word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool is_blank(std::string_view text) {
    for (char c : text) {
        if (!is_space(c)) {
            return false;
        }
    }
    return true;
}

// Removes insignificant whitespace from a path, operator or type spelling.
// Whitespace between two word characters is a real boundary and is kept as a
// single space, so `Point3<L ps>` never fuses into `Point3<Lps>`.
// Unit text is never compacted; it goes to parse_unit verbatim.
std::string compact(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    bool gap = false;
    for (char c : text) {
        if (is_space(c)) {
            gap = true;
            continue;
        }
        if (gap && !result.empty() && is_word_char(result.back()) && is_word_char(c)) {
            result.push_back(' ');
        }
        gap = false;
        result.push_back(c);
    }
    return result;
}

[[noreturn]] void fail_empty_unit(Position pos) {
    fail(pos, "E_UNIT",
         "empty unit brackets; write [1] for an explicit dimensionless quantity or omit the "
         "brackets for a bare f64");
}

std::string position_text(Position pos) {
    return std::to_string(pos.line) + ":" + std::to_string(pos.column);
}

std::string plural_arguments(std::size_t count) {
    return std::to_string(count) + (count == 1 ? " argument" : " arguments");
}

// Splits "Base<A,B>rest" or "Base::<A,B>rest" into its components.
// Returns false when the spelling has no generic argument list.
bool split_generic(const std::string& spelling, std::string& base,
                   std::vector<std::string>& params, std::string& rest) {
    const auto open = spelling.find('<');
    if (open == std::string::npos) {
        return false;
    }
    const auto close = spelling.find('>', open);
    if (close == std::string::npos) {
        return false;
    }
    base = spelling.substr(0, open);
    if (base.size() >= 2 && base.compare(base.size() - 2, 2, "::") == 0) {
        base.erase(base.size() - 2);
    }
    params.clear();
    const std::string inside = spelling.substr(open + 1, close - open - 1);
    std::size_t start = 0;
    while (true) {
        const auto comma = inside.find(',', start);
        params.push_back(inside.substr(start, comma == std::string::npos ? std::string::npos
                                                                          : comma - start));
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    rest = spelling.substr(close + 1);
    return true;
}

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

enum class Frame { Lps, Ras };

constexpr int max_array_rank = 256;

// Int32 is a plain signed 32-bit integer; it never carries a unit and never
// converts implicitly to or from f64.
enum class Kind { Void, Never, Number, Int32, Bool, Text, Point, Affine, Phi, PatientId, Array };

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
};

Type void_type() { return Type{}; }

Type number_type(Unit unit, bool quantity) {
    Type t;
    t.kind = Kind::Number;
    t.unit = std::move(unit);
    t.quantity = quantity;
    return t;
}

Type simple_type(Kind kind) {
    Type t;
    t.kind = kind;
    return t;
}

Type point_type(Frame frame) {
    Type t;
    t.kind = Kind::Point;
    t.frame = frame;
    return t;
}

Type affine_type(Frame from, Frame to) {
    Type t;
    t.kind = Kind::Affine;
    t.frame = from;
    t.target = to;
    return t;
}

Type array_type(Type element, std::int32_t length, Position pos) {
    if (element.rank >= max_array_rank) fail(pos, "E_TYPE", "array type is nested too deeply");
    Type t;
    t.kind = Kind::Array;
    t.rank = element.rank + 1;
    t.element = std::make_shared<const Type>(std::move(element));
    t.length = length;
    return t;
}

// The expected-type context used for array literals; other types give none.
const Type* array_context(const Type& t) {
    return t.kind == Kind::Array ? &t : nullptr;
}

bool same_type(const Type& a, const Type& b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case Kind::Number:
        return a.unit == b.unit;
    case Kind::Point:
        return a.frame == b.frame;
    case Kind::Affine:
        return a.frame == b.frame && a.target == b.target;
    case Kind::Array:
        return a.length == b.length && same_type(*a.element, *b.element);
    default:
        return true;
    }
}

// Combines two types already known to be the same, keeping the quantity flag
// of every dimensionless number that is a quantity on either side.
Type join_types(Type a, const Type& b) {
    if (a.kind != b.kind) return a; // The other branch can return early.
    if (a.kind == Kind::Number) a.quantity = a.quantity || b.quantity;
    if (a.kind == Kind::Array && a.element != b.element) {
        a.element = std::make_shared<const Type>(join_types(*a.element, *b.element));
    }
    return a;
}

bool is_protected(const Type& t) {
    if (t.kind == Kind::Array) {
        return is_protected(*t.element);
    }
    return t.kind == Kind::Phi || t.kind == Kind::PatientId;
}

std::string frame_name(Frame frame) {
    return frame == Frame::Lps ? "Lps" : "Ras";
}

std::string type_text(const Type& t) {
    switch (t.kind) {
    case Kind::Void:
        return "void";
    case Kind::Never:
        return "never"; // Internal type of an expression that returns from its function.
    case Kind::Number:
        if (!t.quantity && t.unit.symbols.empty()) {
            return "f64";
        }
        return "f64[" + unit_text(t.unit) + "]";
    case Kind::Int32:
        return "i32";
    case Kind::Bool:
        return "bool";
    case Kind::Text:
        return "str";
    case Kind::Point:
        return "Point3<" + frame_name(t.frame) + ">";
    case Kind::Affine:
        return "Affine<" + frame_name(t.frame) + "," + frame_name(t.target) + ">";
    case Kind::Phi:
        return "Phi<str>";
    case Kind::PatientId:
        return "PatientId";
    case Kind::Array:
        return "[" + type_text(*t.element) + "; " + std::to_string(t.length) + "]";
    }
    return "?";
}

Frame parse_frame(const std::string& name, Position pos) {
    if (name == "Lps") {
        return Frame::Lps;
    }
    if (name == "Ras") {
        return Frame::Ras;
    }
    fail(pos, "E_TYPE",
         "unsupported coordinate frame `" + name +
             "`; this prototype supports only the frames Lps and Ras");
}

// Parses a type spelling. `void` is returned as Kind::Void; callers decide
// whether void is permitted in their position.
Type parse_type(std::string_view raw, Position pos, int rank = 0) {
    if (raw.starts_with('[')) {
        if (rank >= max_array_rank) fail(pos, "E_TYPE", "array type is nested too deeply");
        // The parser spells arrays as [T;N]. The outer separator is always
        // last, even when T is another array or contains a unit expression.
        const auto semi = raw.rfind(';');
        if (semi == std::string_view::npos || !raw.ends_with(']')) {
            fail(pos, "E_TYPE", "malformed array type; write `[T;N]`, e.g. `[f64[mg];3]`");
        }
        Type element = parse_type(raw.substr(1, semi - 1), pos, rank + 1);
        if (element.kind == Kind::Void) {
            fail(pos, "E_TYPE", "array elements cannot have type void; use a value type such as f64");
        }
        const auto length = parse_i32_literal(raw.substr(semi + 1, raw.size() - semi - 2), false, pos);
        return array_type(std::move(element), length, pos);
    }

    // f64[unit]: the bracket contents go to parse_unit unchanged, so blanks
    // separating two atoms (e.g. `m L`) are diagnosed rather than fused.
    const std::size_t open = raw.find('[');
    const std::size_t close = raw.rfind(']');
    if (open != std::string_view::npos && close != std::string_view::npos && open < close &&
        compact(raw.substr(0, open)) == "f64" && is_blank(raw.substr(close + 1))) {
        const std::string_view inner = raw.substr(open + 1, close - open - 1);
        if (is_blank(inner)) {
            fail_empty_unit(pos);
        }
        return number_type(parse_unit(inner, pos), true);
    }

    const std::string s = compact(raw);
    if (s.empty() || s == "void") {
        return void_type();
    }
    if (s == "f64") {
        return number_type(Unit{}, false);
    }
    if (s == "i32") {
        return simple_type(Kind::Int32);
    }
    if (s == "bool") {
        return simple_type(Kind::Bool);
    }
    if (s == "&str" || s == "str" || s == "String") {
        return simple_type(Kind::Text);
    }
    if (s == "PatientId") {
        return simple_type(Kind::PatientId);
    }

    std::string base;
    std::string rest;
    std::vector<std::string> params;
    if (split_generic(s, base, params, rest) && rest.empty()) {
        if (base == "Point3" && params.size() == 1) {
            return point_type(parse_frame(params[0], pos));
        }
        if (base == "Phi" && params.size() == 1) {
            if (params[0] == "str" || params[0] == "&str" || params[0] == "String") {
                return simple_type(Kind::Phi);
            }
            fail(pos, "E_TYPE",
                 "unsupported type `" + s + "`; protected data is only available as Phi<str>");
        }
        if (base == "Affine" && params.size() == 2) {
            const Frame from = parse_frame(params[0], pos);
            const Frame to = parse_frame(params[1], pos);
            if (from == to) {
                fail(pos, "E_SPACE",
                     "Affine<" + params[0] + "," + params[1] +
                         "> would map a frame onto itself; flip_xy transforms between "
                         "different frames, e.g. Affine<Ras,Lps> or Affine<Lps,Ras>");
            }
            return affine_type(from, to);
        }
    }
    fail(pos, "E_TYPE",
         "unsupported type `" + s +
             "`; supported types are f64, f64[unit], i32 (without a unit), bool, str, &str, String, void, "
             "Point3<Lps>, Point3<Ras>, Affine<From,To>, Phi<str>, PatientId and arrays [T;N]");
}

// Parses a numeric literal spelling into a double. Returns std::nullopt for a
// malformed spelling. Out-of-range literals yield infinity, which is reported
// as a runtime error when the literal is evaluated.
std::optional<double> parse_number(std::string_view spelling) {
    std::string digits;
    for (char c : spelling) {
        if (c == '_') {
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '.' || c == 'e' || c == 'E' ||
            c == '+' || c == '-') {
            digits.push_back(c);
            continue;
        }
        return std::nullopt;
    }
    if (digits.empty()) {
        return std::nullopt;
    }
    // strtod honours the C locale's decimal separator; adapt to it so that the
    // result does not depend on the host locale.
    const std::lconv* conv = std::localeconv();
    if (conv != nullptr && conv->decimal_point != nullptr && conv->decimal_point[0] != '\0' &&
        conv->decimal_point[0] != '.') {
        for (char& c : digits) {
            if (c == '.') {
                c = conv->decimal_point[0];
            }
        }
    }
    char* end = nullptr;
    const double value = std::strtod(digits.c_str(), &end);
    if (end != digits.c_str() + digits.size()) {
        return std::nullopt;
    }
    return value;
}

// Formats a magnitude: exact integers without a fraction, otherwise the
// shortest general-form representation that round-trips. Locale independent.
std::string format_number(double value) {
    if (value == 0.0) {
        return "0"; // Also normalises negative zero (e.g. from flip_xy).
    }
    if (std::fabs(value) < 1e15 && std::trunc(value) == value) {
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::fixed << std::setprecision(0) << value;
        return os.str();
    }
    std::string candidate;
    for (int precision = 1; precision <= 17; ++precision) {
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::setprecision(precision) << value;
        candidate = os.str();
        std::istringstream in(candidate);
        in.imbue(std::locale::classic());
        double back = 0.0;
        in >> back;
        if (!in.fail() && back == value) {
            break;
        }
    }
    return candidate;
}

// ---------------------------------------------------------------------------
// Analysis results shared between checker and interpreter
// ---------------------------------------------------------------------------

enum class Builtin { None, Println, LogInfo, Assert, PhiNew, PointNew, AffineFlip };

enum class Method { None, Clone, Distance, Len };

struct ExprInfo {
    Type type;
    bool i32_context = false;
    bool had_array_context = false;
    double number = 1.0;              // Literal value, or scale factor of a numeric cast.
    Builtin builtin = Builtin::None;  // Resolved builtin of a Call.
    const Function* callee = nullptr; // Resolved user function of a Call.
    Method method = Method::None;     // Resolved method of a Method expression.
    std::optional<std::int32_t> i32_literal; // Includes the sign of an immediate negative literal.
};

// An untagged, digits-only numeric literal.
bool is_bare_integer(const Expr& e) {
    return e.kind == Expr::Kind::Number && e.unit.empty() && is_decimal_integer(e.text);
}

// A literal result can be rechecked in the integer context of its peer.
// A name, call or cast fixes its own type.
bool is_integer_literal_tree(const Expr& e) {
    if (e.kind == Expr::Kind::Unary) {
        return e.text == "-" && is_integer_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary && !is_comparison(e.text)) {
        return is_integer_literal_tree(e.args[0]) && is_integer_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.body.empty() && e.body.back().kind == Statement::Kind::Tail) {
        return is_integer_literal_tree(e.body.back().values.front());
    }
    if (e.kind == Expr::Kind::If && e.args.size() == 3) {
        return is_integer_literal_tree(e.args[1]) && is_integer_literal_tree(e.args[2]);
    }
    return is_bare_integer(e);
}

struct Signature {
    std::vector<Type> params;
    Type result;
};

struct Analysis {
    std::map<std::string, const Function*> functions;
    std::unordered_map<const Function*, Signature> signatures;
    std::unordered_map<const Expr*, ExprInfo> exprs;
    const Function* main = nullptr;
};

// Functions start a fresh scope. A branch sees its parent until the branch ends.
template<class T>
struct Bindings {
    const Bindings* parent = nullptr;
    std::unordered_map<std::string, T> locals;

    const T* find(const std::string& name) const {
        for (auto scope = this; scope; scope = scope->parent) {
            const auto it = scope->locals.find(name);
            if (it != scope->locals.end()) return &it->second;
        }
        return nullptr;
    }
};

// ---------------------------------------------------------------------------
// Checker
// ---------------------------------------------------------------------------

class Checker {
public:
    explicit Checker(const Program& program) : program_(program) {}

    Analysis run() {
        mm_ = parse_unit("mm", Position{});
        collect_signatures();
        check_main();
        for (const Function& fn : program_.functions) {
            check_body(fn);
        }
        check_contract_calls();
        return std::move(analysis_);
    }

private:
    using Scope = Bindings<Type>;

    // -- Declarations -------------------------------------------------------

    void collect_signatures() {
        for (const Function& fn : program_.functions) {
            if (fn.name == "assert") fail(fn.pos, "E_NAME", "`assert` is a built-in function; choose another name");
            const auto existing = analysis_.functions.find(fn.name);
            if (existing != analysis_.functions.end()) {
                fail(fn.pos, "E_NAME",
                     "function `" + fn.name + "` is defined more than once (first definition at " +
                         position_text(existing->second->pos) + "); rename or remove one of them");
            }

            Signature sig;
            std::map<std::string, Position> seen;
            for (const Parameter& param : fn.params) {
                const auto dup = seen.find(param.name);
                if (dup != seen.end()) {
                    fail(param.pos, "E_NAME",
                         "parameter `" + param.name + "` of `" + fn.name +
                             "` is declared twice (first at " + position_text(dup->second) +
                             "); give each parameter a distinct name");
                }
                seen.emplace(param.name, param.pos);
                if (is_blank(param.type.name)) {
                    fail(param.pos, "E_TYPE",
                         "parameter `" + param.name + "` of `" + fn.name + "` needs a type");
                }
                Type t = parse_type(param.type.name, param.type.pos);
                if (t.kind == Kind::Void) {
                    fail(param.type.pos, "E_TYPE",
                         "parameter `" + param.name + "` of `" + fn.name +
                             "` cannot have type void; use a value type such as f64 or str");
                }
                sig.params.push_back(std::move(t));
            }
            sig.result = parse_type(fn.result.name, fn.result.pos);

            analysis_.functions.emplace(fn.name, &fn);
            analysis_.signatures.emplace(&fn, std::move(sig));
        }
    }

    void check_main() {
        const auto it = analysis_.functions.find("main");
        if (it == analysis_.functions.end()) {
            fail(Position{}, "E_NAME",
                 "the program has no entry point; add `fn main() { ... }`");
        }
        const Function& fn = *it->second;
        const Signature& sig = analysis_.signatures.at(&fn);
        if (!fn.params.empty()) {
            fail(fn.pos, "E_TYPE",
                 "`main` must take no parameters but declares " + plural_arguments(fn.params.size()) +
                     "; declare it as `fn main()`");
        }
        if (sig.result.kind != Kind::Void) {
            fail(fn.result.pos, "E_TYPE",
                 "`main` must return void but is declared to return " + type_text(sig.result) +
                     "; remove the `-> " + type_text(sig.result) + "` annotation");
        }
        analysis_.main = &fn;
    }

    // -- Bodies -------------------------------------------------------------

    static const Expr& single_value(const Statement& st) {
        if (st.values.size() != 1) {
            fail(st.pos, "E_TYPE", "malformed statement: exactly one expression was expected");
        }
        return st.values.front();
    }

    void check_body(const Function& fn) {
        current_function_ = &fn;
        const Signature& sig = analysis_.signatures.at(&fn);
        Scope scope;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            scope.locals.emplace(fn.params[i].name, sig.params[i]);
        }
        for (const Contract& clause : fn.contracts) {
            Scope predicate_scope{&scope, {}};
            if (!clause.binding.empty()) predicate_scope.locals.emplace(clause.binding, sig.result);
            check_predicate(clause.predicate, predicate_scope);
        }
        const Type result = check_statements(fn.body, scope, sig.result.kind == Kind::Int32, true,
                                             array_context(sig.result));
        if (result.kind == Kind::Void && sig.result.kind != Kind::Void) {
            fail(fn.pos, "E_TYPE",
                 "`" + fn.name + "` must return " + type_text(sig.result) +
                     " but can reach the end without a value; add `return value;` or a final expression");
        }
    }

    void check_predicate(const Expr& predicate, const Scope& scope) {
        const bool previous = std::exchange(in_contract_, true);
        const Type type = check_expr(predicate, scope);
        in_contract_ = previous;
        require_assignable(simple_type(Kind::Bool), type, predicate.pos, "contract predicate");
    }

    // Work backwards from output operations. This also finds indirect effects in
    // mutually recursive and forward-declared predicate helpers.
    void check_contract_calls() {
        if (contract_calls_.empty()) return;
        std::vector<const Function*> pending(writes_output_.begin(), writes_output_.end());
        while (!pending.empty()) {
            const Function* callee = pending.back();
            pending.pop_back();
            const auto it = callers_.find(callee);
            if (it == callers_.end()) continue;
            for (const Function* caller : it->second) {
                if (writes_output_.insert(caller).second) pending.push_back(caller);
            }
        }
        for (const auto& [pos, callee] : contract_calls_) {
            if (writes_output_.contains(callee)) {
                fail(pos, "E_TYPE", "contract predicate calls `" + callee->name + "`, which can write output");
            }
        }
    }

    Type check_statements(const std::vector<Statement>& statements, Scope& scope,
                          bool want_i32, bool function_body = false,
                          const Type* expect = nullptr) {
        const Function& fn = *current_function_;
        const Signature& sig = analysis_.signatures.at(&fn);
        bool exits = false;
        Type tail = void_type();
        for (const Statement& st : statements) {
            Type value;
            switch (st.kind) {
            case Statement::Kind::Let:
                value = check_let(fn, st, scope);
                break;
            case Statement::Kind::Expression:
                value = check_expr(single_value(st), scope);
                break;
            case Statement::Kind::Return:
                if (in_contract_) fail(st.pos, "E_TYPE", "a contract predicate cannot return from its enclosing function");
                if (st.values.empty()) {
                    if (sig.result.kind != Kind::Void) {
                        fail(st.pos, "E_TYPE",
                             "bare `return;` in `" + fn.name + "`, which must return " +
                                 type_text(sig.result) + "; return a value of that type");
                    }
                } else {
                    const Expr& expr = single_value(st);
                    const Type returned = check_expected(expr, scope, sig.result);
                    require_function_result(fn, sig, returned, expr.pos);
                }
                exits = true;
                break;
            case Statement::Kind::Tail: {
                const Expr& expr = single_value(st);
                tail = check_expr(expr, scope, want_i32, expect);
                if (function_body) require_function_result(fn, sig, tail, expr.pos);
                break;
            }
            }
            if (value.kind == Kind::Never) exits = true;
        }
        return exits ? simple_type(Kind::Never) : tail;
    }

    Type check_let(const Function& fn, const Statement& st, Scope& scope) {
        const Expr& value = single_value(st);
        if (scope.locals.count(st.name) != 0) {
            fail(st.pos, "E_NAME",
                 "`" + st.name + "` is already declared in `" + fn.name +
                     "`; bindings are immutable and cannot be redeclared, choose a new name");
        }
        std::optional<Type> annotated;
        if (!st.annotation.name.empty()) {
            annotated = parse_type(st.annotation.name, st.annotation.pos);
        }
        const Type actual = annotated ? check_expected(value, scope, *annotated) : check_expr(value, scope);
        if (actual.kind == Kind::Void) {
            fail(value.pos, "E_TYPE",
                 "`let " + st.name + "` cannot bind a void value; the expression produces no result");
        }
        Type bound = actual;
        if (annotated) {
            bound = *annotated;
            if (bound.kind == Kind::Void) {
                fail(st.annotation.pos, "E_TYPE",
                     "`let " + st.name + "` cannot be annotated as void; use a value type");
            }
            require_assignable(bound, actual, value.pos, "binding `" + st.name + "`");
            if (bound.kind == Kind::Array) bound = join_types(bound, actual);
        }
        scope.locals.emplace(st.name, std::move(bound));
        return actual;
    }

    void require_function_result(const Function& fn, const Signature& sig, const Type& actual,
                                 Position pos) const {
        if (actual.kind == Kind::Never) return;
        if (sig.result.kind == Kind::Void) {
            if (actual.kind != Kind::Void) {
                fail(pos, "E_TYPE",
                     "`" + fn.name + "` returns void but this produces " + type_text(actual) +
                         "; remove the value or declare `-> " + type_text(actual) + "`");
            }
            return;
        }
        require_signature_type(sig.result, actual, pos, "return value of `" + fn.name + "`");
    }

    // -- Compatibility rules --------------------------------------------------

    // Explains why a value of type `have` is not a `want` (both Numbers with
    // different units). When no exact conversion exists, the unit library's own
    // diagnostic (dimension mismatch or unrepresentable scale) is the advice.
    static std::string unit_advice(const Type& want, const Type& have, Position pos) {
        if (!have.quantity) {
            return "a bare f64 carries no unit; write the literal with a unit (e.g. 1.0[" +
                   unit_text(want.unit) + "]) or attach one explicitly with `as " +
                   type_text(want) + "`";
        }
        try {
            conversion_factor(have.unit, want.unit, pos);
        } catch (const Diagnostic& d) {
            return d.message;
        }
        return "both measure the same dimension at a different scale and Salus never converts "
               "implicitly; convert explicitly with `as " +
               type_text(want) + "`";
    }

    void require_assignable(const Type& expected, const Type& actual, Position pos,
                            const std::string& what) const {
        if (actual.kind == Kind::Never || same_type(expected, actual)) {
            return;
        }
        if (actual.kind == Kind::Void) {
            fail(pos, "E_TYPE",
                 what + " expects " + type_text(expected) +
                     ", but the expression produces no value (void)");
        }
        if (is_protected(actual) && !is_protected(expected) && expected.kind != Kind::Void) {
            fail(pos, "E_PHI",
                 what + " expects unprotected " + type_text(expected) + " but receives protected " +
                     type_text(actual) +
                     "; this would leak patient data, so keep the value protected");
        }
        if (expected.kind == actual.kind) {
            switch (expected.kind) {
            case Kind::Number:
                fail(pos, "E_UNIT",
                     what + " expects " + type_text(expected) + " but receives " +
                         type_text(actual) + "; " + unit_advice(expected, actual, pos));
            case Kind::Point:
                fail(pos, "E_SPACE",
                     what + " expects " + type_text(expected) + " but receives " +
                         type_text(actual) + "; transform it explicitly, e.g. `Affine::<" +
                         frame_name(actual.frame) + "," + frame_name(expected.frame) +
                         ">::flip_xy() * point`");
            case Kind::Affine:
                fail(pos, "E_SPACE",
                     what + " expects " + type_text(expected) + " but receives " +
                         type_text(actual) + "; use a transform between the intended frames");
            case Kind::Array:
                // Equal lengths: the element mismatch decides the diagnostic.
                if (expected.length == actual.length) {
                    require_assignable(*expected.element, *actual.element, pos, what + " element");
                }
                break;
            default:
                break;
            }
        }
        fail(pos, "E_TYPE",
             what + " expects " + type_text(expected) + " but receives " + type_text(actual));
    }

    static void require_value(const Type& t, Position pos, const std::string& what) {
        if (t.kind == Kind::Void) {
            fail(pos, "E_TYPE", what + " needs a value, but the expression produces no value (void)");
        }
    }

    void require_signature_type(const Type& expected, const Type& actual, Position pos,
                                const std::string& what) const {
        require_assignable(expected, actual, pos, what);
        if (expected.kind != Kind::Array || actual.kind != Kind::Array) return;
        // A separately checked function sees only its declared element type.
        // It must retain the distinction between f64[1] and an untagged f64.
        const Type* want = &expected;
        const Type* have = &actual;
        while (want->kind == Kind::Array) {
            want = want->element.get();
            have = have->element.get();
        }
        if (have->quantity && !want->quantity) {
            fail(pos, "E_UNIT", what + " would erase the array element's dimensionless unit; "
                 "declare the element type as f64[1]");
        }
    }

    static void require_displayable(const Type& t, Position pos, const std::string& what) {
        if (t.kind == Kind::Array) {
            fail(pos, "E_TYPE",
                 what + " cannot display " + type_text(t) +
                     " directly; display an element such as `values[0]` or the length `values.len()`");
        }
    }

    static void require_arity(const Expr& e, const std::string& name, std::size_t expected,
                              std::size_t given) {
        if (expected != given) {
            fail(e.pos, "E_TYPE",
                 "`" + name + "` expects " + plural_arguments(expected) + " but " +
                     std::to_string(given) + (given == 1 ? " was" : " were") + " given");
        }
    }

    // -- Expressions --------------------------------------------------------

    Type record(const Expr& e, ExprInfo info) {
        // These constructs must finish evaluating every argument before producing a value.
        if (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Method || e.kind == Expr::Kind::Format) {
            for (const Expr& arg : e.args) {
                if (analysis_.exprs.at(&arg).type.kind == Kind::Never) {
                    info.type = simple_type(Kind::Never);
                    break;
                }
            }
        }
        Type t = info.type;
        analysis_.exprs[&e] = std::move(info);
        return t;
    }

    Type record(const Expr& e, Type t) {
        ExprInfo info;
        info.type = std::move(t);
        return record(e, std::move(info));
    }

    Type record_i32_literal(const Expr& e, std::string_view digits, bool negative) {
        ExprInfo info;
        info.type = simple_type(Kind::Int32);
        info.i32_literal = parse_i32_literal(digits, negative, e.pos);
        return record(e, std::move(info));
    }

    // `want_i32` is the integer context: when set, untagged decimal-integer
    // literals (and literal-only arithmetic over them) are typed i32. Every
    // other expression keeps its own resolved type.
    // `expect` is the expected array type of the value (typed let, argument,
    // return, branch or block tail, enclosing array); null when there is none.
    // It only guides array literals and the literals inside them.
    Type check_expr(const Expr& e, const Scope& scope, bool want_i32 = false,
                    const Type* expect = nullptr) {
        // A node always has the same lexical bindings. Revisiting a branch in
        // integer context only needs to retype results whose context changed.
        // In particular its condition and its local let initializers stay resolved.
        const auto known = analysis_.exprs.find(&e);
        if (known != analysis_.exprs.end() && known->second.i32_context == want_i32 &&
            expect == nullptr && !known->second.had_array_context) {
            return known->second.type;
        }
        const Type result = resolve_expr(e, scope, want_i32, expect);
        ExprInfo& info = analysis_.exprs.at(&e);
        info.i32_context = want_i32;
        info.had_array_context = expect != nullptr;
        return result;
    }

    Type check_expected(const Expr& e, const Scope& scope, const Type& expected) {
        return check_expr(e, scope, expected.kind == Kind::Int32, array_context(expected));
    }

    Type resolve_expr(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        switch (e.kind) {
        case Expr::Kind::Number:
            return check_number(e, want_i32);
        case Expr::Kind::Boolean:
            return record(e, simple_type(Kind::Bool));
        case Expr::Kind::If:
            return check_if(e, scope, want_i32, expect);
        case Expr::Kind::Block: {
            Scope local{&scope, {}};
            return record(e, check_statements(e.body, local, want_i32, false, expect));
        }
        case Expr::Kind::Array:
        case Expr::Kind::Repeat:
            return check_array(e, scope, expect);
        case Expr::Kind::Index:
            return check_index(e, scope);
        case Expr::Kind::String:
            return record(e, simple_type(Kind::Text));
        case Expr::Kind::Name:
            return check_name(e, scope);
        case Expr::Kind::Format:
            return check_format(e, scope);
        case Expr::Kind::Call:
            return check_call(e, scope);
        case Expr::Kind::Method:
            return check_method(e, scope);
        case Expr::Kind::Unary:
            return check_unary(e, scope, want_i32);
        case Expr::Kind::Binary:
            return check_binary(e, scope, want_i32);
        case Expr::Kind::Cast:
            return check_cast(e, scope);
        }
        fail(e.pos, "E_TYPE", "unsupported expression");
    }

    Type check_if(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        const Type condition = check_expr(e.args[0], scope);
        require_assignable(simple_type(Kind::Bool), condition, e.args[0].pos, "`if` condition");
        const Expr& then_arm = e.args[1];
        Type first = check_expr(then_arm, scope, want_i32, expect);
        Type result = void_type();
        if (e.args.size() == 2) {
            require_assignable(result, first, then_arm.pos, "`if` without `else`");
        } else {
            const Expr& else_arm = e.args[2];
            // Without an outer context, an array-typed first branch guides the second.
            const Type second = check_expr(else_arm, scope, want_i32 || first.kind == Kind::Int32,
                                           expect ? expect : array_context(first));
            if (!want_i32 && first.kind == Kind::Number && second.kind == Kind::Int32 &&
                is_integer_literal_tree(then_arm)) {
                first = check_expr(then_arm, scope, true);
            }
            if (first.kind == Kind::Never) {
                result = second;
            } else {
                if (second.kind != Kind::Never && is_protected(first) != is_protected(second)) {
                    fail(else_arm.pos, "E_PHI", "both branches of an `if` must keep patient data protected");
                }
                require_assignable(first, second, else_arm.pos, "`else` branch");
                result = join_types(first, second);
            }
        }
        return record(e, condition.kind == Kind::Never ? condition : result);
    }

    Type check_number(const Expr& e, bool want_i32) {
        if (want_i32 && is_bare_integer(e)) {
            return record_i32_literal(e, e.text, false);
        }
        const std::optional<double> value = parse_number(e.text);
        if (!value) {
            fail(e.pos, "E_TYPE", "malformed numeric literal; use a decimal such as 1.5 or 2e3");
        }
        ExprInfo info;
        if (e.unit.empty()) {
            info.type = number_type(Unit{}, false); // No brackets: a bare f64.
        } else {
            if (is_blank(e.unit)) {
                fail_empty_unit(e.pos);
            }
            // Passed verbatim so `1[m L]` is rejected instead of read as mL.
            info.type = number_type(parse_unit(e.unit, e.pos), true);
        }
        info.number = *value;
        return record(e, std::move(info));
    }

    Type check_name(const Expr& e, const Scope& scope) {
        if (const Type* type = scope.find(e.text)) {
            return record(e, *type);
        }
        if (analysis_.functions.count(e.text) != 0) {
            fail(e.pos, "E_NAME",
                 "`" + e.text + "` is a function, not a value; call it with `" + e.text + "(...)`");
        }
        fail(e.pos, "E_NAME",
             "unknown name `" + e.text + "`; declare it with `let` or as a parameter before use");
    }

    Type check_format(const Expr& e, const Scope& scope) {
        for (const Expr& part : e.args) {
            if (part.kind == Expr::Kind::String) {
                record(part, simple_type(Kind::Text));
                continue;
            }
            const Type t = check_expr(part, scope);
            require_value(t, part.pos, "an f-string placeholder");
            if (is_protected(t)) {
                fail(part.pos, "E_PHI",
                     "f-string placeholder would render protected " + type_text(t) +
                         " as text; remove the protected value from the message");
            }
            require_displayable(t, part.pos, "an f-string placeholder");
        }
        return record(e, simple_type(Kind::Text));
    }

    std::vector<Type> check_args(const Expr& e, std::size_t first, const Scope& scope) {
        std::vector<Type> types;
        for (std::size_t i = first; i < e.args.size(); ++i) {
            types.push_back(check_expr(e.args[i], scope));
        }
        return types;
    }

    Type check_call(const Expr& e, const Scope& scope) {
        const std::string path = compact(e.text);
        ExprInfo info;

        if (path == "assert") {
            require_arity(e, path, 1, e.args.size());
            check_predicate(e.args[0], scope);
            info.builtin = Builtin::Assert;
            info.type = void_type();
            return record(e, std::move(info));
        }
        if (path == "io::println" || path == "log::info") {
            require_arity(e, path, 1, e.args.size());
            const Type t = check_expr(e.args[0], scope);
            require_value(t, e.args[0].pos, "`" + path + "`");
            if (is_protected(t)) {
                fail(e.args[0].pos, "E_PHI",
                     "`" + path + "` would output protected " + type_text(t) +
                         "; remove the protected value from the output");
            }
            require_displayable(t, e.args[0].pos, "`" + path + "`");
            info.builtin = path == "io::println" ? Builtin::Println : Builtin::LogInfo;
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot write output");
            writes_output_.insert(current_function_);
            info.type = void_type();
            return record(e, std::move(info));
        }

        if (path == "Phi::new") {
            check_protect_constructor(e, path, scope);
            info.builtin = Builtin::PhiNew;
            info.type = simple_type(Kind::Phi);
            return record(e, std::move(info));
        }

        std::string base;
        std::string rest;
        std::vector<std::string> params;
        if (split_generic(path, base, params, rest)) {
            if (base == "Phi" && rest == "::new" && params.size() == 1 &&
                (params[0] == "str" || params[0] == "&str" || params[0] == "String")) {
                check_protect_constructor(e, path, scope);
                info.builtin = Builtin::PhiNew;
                info.type = simple_type(Kind::Phi);
                return record(e, std::move(info));
            }
            if (base == "Point3" && rest == "::new" && params.size() == 1) {
                const Frame frame = parse_frame(params[0], e.pos);
                require_arity(e, path, 3, e.args.size());
                const Type mm = number_type(mm_, true);
                static const char* const axis[] = {"x", "y", "z"};
                for (std::size_t i = 0; i < 3; ++i) {
                    const Type t = check_expr(e.args[i], scope);
                    require_assignable(mm, t, e.args[i].pos,
                                       std::string("coordinate ") + axis[i] + " of `" + path + "`");
                }
                info.builtin = Builtin::PointNew;
                info.type = point_type(frame);
                return record(e, std::move(info));
            }
            if (base == "Affine" && rest == "::flip_xy" && params.size() == 2) {
                const Frame from = parse_frame(params[0], e.pos);
                const Frame to = parse_frame(params[1], e.pos);
                if (from == to) {
                    fail(e.pos, "E_SPACE",
                         "`" + path +
                             "` would map a frame onto itself; flip_xy converts between different "
                             "frames, e.g. Affine::<Ras,Lps>::flip_xy() or Affine::<Lps,Ras>::flip_xy()");
                }
                require_arity(e, path, 0, e.args.size());
                info.builtin = Builtin::AffineFlip;
                info.type = affine_type(from, to);
                return record(e, std::move(info));
            }
            fail(e.pos, "E_NAME",
                 "unknown function `" + path +
                     "`; available generic builtins are Phi::<str>::new, Point3::<Frame>::new and "
                     "Affine::<From,To>::flip_xy");
        }

        if (path == "Point3::new") {
            fail(e.pos, "E_TYPE",
                 "`Point3::new` needs an explicit frame; write `Point3::<Lps>::new(...)` or "
                 "`Point3::<Ras>::new(...)`");
        }

        const auto it = analysis_.functions.find(path);
        if (it == analysis_.functions.end()) {
            if (path.find("::") != std::string::npos) {
                fail(e.pos, "E_NAME",
                     "unknown function `" + path +
                         "`; available builtins are io::println, log::info, Phi::new, "
                         "Point3::<Frame>::new and Affine::<From,To>::flip_xy");
            }
            fail(e.pos, "E_NAME",
                 "unknown function `" + path + "`; define it with `fn " + path +
                     "(...)` or check the spelling");
        }
        const Function& fn = *it->second;
        const Signature& sig = analysis_.signatures.at(&fn);
        require_arity(e, path, sig.params.size(), e.args.size());
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Type t = check_expected(e.args[i], scope, sig.params[i]);
            require_signature_type(sig.params[i], t, e.args[i].pos,
                               "argument " + std::to_string(i + 1) + " (`" + fn.params[i].name +
                                   "`) of `" + fn.name + "`");
        }
        info.callee = &fn;
        callers_[&fn].push_back(current_function_);
        if (in_contract_) contract_calls_.emplace_back(e.pos, &fn);
        info.type = sig.result;
        return record(e, std::move(info));
    }

    void check_protect_constructor(const Expr& e, const std::string& path, const Scope& scope) {
        require_arity(e, path, 1, e.args.size());
        const Type t = check_expr(e.args[0], scope);
        if (is_protected(t)) {
            fail(e.args[0].pos, "E_TYPE",
                 "`" + path + "` expects str but receives already protected " + type_text(t) +
                     "; use `.clone()` to copy a protected value");
        }
        if (t.kind != Kind::Text && t.kind != Kind::Never) {
            require_value(t, e.args[0].pos, "`" + path + "`");
            fail(e.args[0].pos, "E_TYPE",
                 "`" + path + "` expects str but receives " + type_text(t));
        }
    }

    Type check_method(const Expr& e, const Scope& scope) {
        if (e.args.empty()) {
            fail(e.pos, "E_TYPE", "malformed method call without a receiver");
        }
        const Type receiver = check_expr(e.args[0], scope);
        require_value(receiver, e.args[0].pos, "method `." + e.text + "()`");
        const std::vector<Type> args = check_args(e, 1, scope);
        const std::string& name = e.text;
        ExprInfo info;

        if (receiver.kind == Kind::Never) return record(e, receiver);
        if (name == "clone") {
            require_arity(e, "." + name, 0, args.size());
            info.method = Method::Clone;
            info.type = receiver;
            return record(e, std::move(info));
        }

        if (name == "len" && receiver.kind == Kind::Array) {
            // Reports only the length, so it is allowed for protected elements too.
            require_arity(e, "." + name, 0, args.size());
            info.method = Method::Len;
            info.type = simple_type(Kind::Int32);
            return record(e, std::move(info));
        }

        if (name == "distance" && receiver.kind == Kind::Point) {
            require_arity(e, "." + name, 1, args.size());
            const Type& other = args[0];
            if (other.kind == Kind::Point && other.frame != receiver.frame) {
                fail(e.args[1].pos, "E_SPACE",
                     "cannot measure distance between " + type_text(receiver) + " and " +
                         type_text(other) + "; transform one point explicitly first, e.g. `Affine::<" +
                         frame_name(other.frame) + "," + frame_name(receiver.frame) +
                         ">::flip_xy() * point`");
            }
            require_assignable(receiver, other, e.args[1].pos, "argument of `.distance()`");
            info.method = Method::Distance;
            info.type = number_type(mm_, true);
            return record(e, std::move(info));
        }

        if (is_protected(receiver)) {
            fail(e.pos, "E_PHI",
                 type_text(receiver) + " has no method `." + name +
                     "()`; protected patient data cannot be extracted or inspected, only cloned");
        }
        fail(e.pos, "E_NAME", type_text(receiver) + " has no method `." + name + "()`");
    }

    Type check_unary(const Expr& e, const Scope& scope, bool want_i32) {
        const std::string op = compact(e.text);
        if (e.args.size() != 1) {
            fail(e.pos, "E_TYPE", "malformed unary expression");
        }
        const Expr& operand = e.args[0];
        // Only unary minus forwards integer context to a literal operand.
        const bool negate = op == "-";
        if (negate && want_i32 && is_bare_integer(operand)) {
            // The unsigned magnitude of INT32_MIN is not itself an i32 value.
            return record_i32_literal(e, operand.text, true);
        }
        const Type t = check_expr(operand, scope, negate && want_i32);
        if (t.kind == Kind::Never) return record(e, t);
        if (op == "!") {
            require_assignable(simple_type(Kind::Bool), t, e.pos, "unary `!`");
            return record(e, t);
        }
        if (op != "-" && op != "+") {
            fail(e.pos, "E_TYPE", "unsupported unary operator `" + op + "`");
        }
        require_value(t, e.args[0].pos, "unary `" + op + "`");
        if (is_protected(t)) {
            fail(e.pos, "E_PHI",
                 "arithmetic on protected " + type_text(t) + " is not allowed; patient data must stay opaque");
        }
        if (t.kind != Kind::Number && t.kind != Kind::Int32) {
            fail(e.pos, "E_TYPE",
                 "unary `" + op + "` requires an f64 or i32 operand but got " + type_text(t));
        }
        return record(e, t);
    }

    Type check_binary(const Expr& e, const Scope& scope, bool want_i32) {
        if (e.args.size() != 2) {
            fail(e.pos, "E_TYPE", "malformed binary expression");
        }
        const std::string op = compact(e.text);
        const bool comparison = is_comparison(op);
        const bool integer_context = want_i32 && !comparison;
        const Expr& lhs = e.args[0];
        const Expr& rhs = e.args[1];
        Type left = check_expr(lhs, scope, integer_context);
        const Type right = check_expr(rhs, scope, integer_context || left.kind == Kind::Int32);
        if (!integer_context && left.kind == Kind::Number && right.kind == Kind::Int32 &&
            is_integer_literal_tree(lhs)) {
            // A literal-only left operand takes i32 from a typed right operand.
            // Re-checking it in context is linear and never cascades: the
            // re-check is itself in integer context.
            left = check_expr(lhs, scope, true);
        }
        if (!comparison && op != "+" && op != "-" && op != "*" && op != "/") {
            fail(e.pos, "E_TYPE", "unsupported operator `" + op + "`");
        }
        require_value(left, e.args[0].pos, "operator `" + op + "`");
        require_value(right, e.args[1].pos, "operator `" + op + "`");
        if (is_protected(left) || is_protected(right)) {
            const Type& p = is_protected(left) ? left : right;
            fail(e.pos, "E_PHI",
                 "operator `" + op + "` cannot be applied to protected " + type_text(p) +
                     "; patient data must stay opaque, remove it from the computation");
        }
        if (left.kind == Kind::Never || right.kind == Kind::Never) return record(e, simple_type(Kind::Never));

        if (comparison) {
            require_assignable(left, right, e.pos, "comparison `" + op + "`");
            const bool equality = op == "==" || op == "!=";
            if (left.kind != Kind::Int32 && left.kind != Kind::Number &&
                !(equality && (left.kind == Kind::Bool || left.kind == Kind::Text))) {
                fail(e.pos, "E_TYPE", "comparison `" + op + "` is not defined for " + type_text(left));
            }
            return record(e, simple_type(Kind::Bool));
        }

        if (left.kind == Kind::Int32 || right.kind == Kind::Int32) {
            if (left.kind != right.kind) {
                fail(e.pos, "E_TYPE",
                     "operator `" + op + "` needs two i32 operands for integer arithmetic, got " +
                         type_text(left) + " and " + type_text(right));
            }
            return record(e, simple_type(Kind::Int32));
        }

        if (left.kind == Kind::Affine) {
            if (op == "*" && right.kind == Kind::Point) {
                if (right.frame != left.frame) {
                    fail(e.pos, "E_SPACE",
                         type_text(left) + " transforms points in " + frame_name(left.frame) +
                             " but the point is " + type_text(right) + "; use `Affine::<" +
                             frame_name(right.frame) + "," + frame_name(left.target) +
                             ">::flip_xy()` or transform the point into " + frame_name(left.frame) +
                             " first");
                }
                return record(e, point_type(left.target));
            }
            fail(e.pos, "E_TYPE",
                 "an affine transform can only be applied as `transform * point`, not `" +
                     type_text(left) + " " + op + " " + type_text(right) + "`");
        }

        if (left.kind == Kind::Point || right.kind == Kind::Point) {
            if (left.kind == Kind::Point && right.kind == Kind::Point && left.frame != right.frame) {
                fail(e.pos, "E_SPACE",
                     "operator `" + op + "` mixes " + type_text(left) + " and " + type_text(right) +
                         "; points from different frames must be transformed explicitly, e.g. with "
                         "Affine::<From,To>::flip_xy()");
            }
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` is not defined for " + type_text(left) + " and " +
                     type_text(right) + "; use `.distance()` or an Affine transform");
        }

        if (left.kind != Kind::Number || right.kind != Kind::Number) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` requires f64 operands but got " + type_text(left) + " and " +
                     type_text(right) + (left.kind == Kind::Text || right.kind == Kind::Text
                                             ? "; build text with an f-string instead"
                                             : ""));
        }

        // The result is a quantity if either operand is, even when the units
        // cancel completely (mg/mg is f64[1], not a bare f64).
        const bool quantity = left.quantity || right.quantity;
        if (op == "+" || op == "-") {
            if (!(left.unit == right.unit)) {
                const std::string verb = op == "+" ? "add" : "subtract";
                const std::string advice = left.quantity ? unit_advice(left, right, e.pos)
                                                         : unit_advice(right, left, e.pos);
                fail(e.pos, "E_UNIT",
                     "cannot " + verb + " " + type_text(left) + " and " + type_text(right) + "; " +
                         advice);
            }
            return record(e, number_type(left.unit, quantity));
        }
        return record(e, number_type(combine_units(left.unit, right.unit, op == "/", e.pos),
                                     quantity));
    }

    // -- Arrays ---------------------------------------------------------------

    // Checks one array element. `want` is the expected element type (from the
    // context or an earlier element), or null when nothing constrains it.
    Type check_element(const Expr& arg, const Scope& scope, const Type* want) {
        const Type t = want ? check_expected(arg, scope, *want) : check_expr(arg, scope);
        require_value(t, arg.pos, "an array element");
        return t;
    }

    Type check_array(const Expr& e, const Scope& scope, const Type* expect) {
        const Type* want = expect != nullptr ? expect->element.get() : nullptr;
        if (e.args.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
            fail(e.pos, "E_TYPE", "array literal has too many elements");
        }
        // A repeat has one initializer regardless of its logical length.
        const auto length = e.kind == Expr::Kind::Repeat ? parse_i32_literal(e.text, false, e.pos)
                                                        : static_cast<std::int32_t>(e.args.size());
        if (e.args.empty()) {
            if (want == nullptr) {
                fail(e.pos, "E_TYPE",
                     "cannot infer the element type of the empty array `[]`; give it a type, e.g. "
                     "`let values: [f64;0] = [];`");
            }
            return record(e, array_type(*want, 0, e.pos));
        }
        Type element = want ? *want : simple_type(Kind::Never);
        bool exits = false;
        bool earlier_integer_literals = true;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Expr& arg = e.args[i];
            const Type* peer = element.kind == Kind::Never ? nullptr : &element;
            const Type t = check_element(arg, scope, peer);
            if (t.kind == Kind::Never) {
                exits = true;
                continue;
            }
            if (element.kind == Kind::Never) {
                element = t;
            } else if (!want && earlier_integer_literals &&
                       element.kind == Kind::Number && t.kind == Kind::Int32) {
                // A later i32 supplies the same context as an earlier i32 peer.
                for (std::size_t j = 0; j < i; ++j) {
                    if (analysis_.exprs.at(&e.args[j]).type.kind == Kind::Number) {
                        check_expr(e.args[j], scope, true);
                    }
                }
                element = t;
            } else {
                if (!want && is_protected(element) != is_protected(t)) {
                    fail(arg.pos, "E_PHI", "all elements of an array must keep patient data protected");
                }
                require_assignable(element, t, arg.pos, "array element");
                element = join_types(element, t);
            }
            earlier_integer_literals = earlier_integer_literals && t.kind == Kind::Number &&
                                       is_integer_literal_tree(arg);
        }
        if (exits) return record(e, simple_type(Kind::Never));
        return record(e, array_type(std::move(element), length, e.pos));
    }

    Type check_index(const Expr& e, const Scope& scope) {
        if (e.args.size() != 2) {
            fail(e.pos, "E_TYPE", "malformed index expression");
        }
        // Both operands are checked even when one of them returns early.
        const Type receiver = check_expr(e.args[0], scope);
        const Type index = check_expr(e.args[1], scope, true);
        require_value(receiver, e.args[0].pos, "indexing");
        if (receiver.kind != Kind::Never && receiver.kind != Kind::Array) {
            if (is_protected(receiver)) {
                fail(e.pos, "E_PHI",
                     "protected " + type_text(receiver) +
                         " cannot be indexed; patient data cannot be extracted or inspected");
            }
            fail(e.pos, "E_TYPE",
                 "cannot index " + type_text(receiver) + "; only arrays `[T;N]` can be indexed");
        }
        require_assignable(simple_type(Kind::Int32), index, e.args[1].pos, "array index");
        if (receiver.kind == Kind::Never || index.kind == Kind::Never) {
            return record(e, simple_type(Kind::Never));
        }
        return record(e, *receiver.element);
    }

    Type check_cast(const Expr& e, const Scope& scope) {
        if (e.args.size() != 1) {
            fail(e.pos, "E_TYPE", "malformed cast expression");
        }
        // `as i32` supplies integer context to literal arithmetic, and an
        // array target is the expected-type context of an array literal.
        const Type target = parse_type(e.text, e.pos);
        const Type source = check_expected(e.args[0], scope, target);
        if (target.kind == Kind::Void) {
            fail(e.pos, "E_TYPE", "cannot cast to void");
        }
        require_value(source, e.args[0].pos, "a cast");
        if (source.kind == Kind::Never) return record(e, source);

        ExprInfo info;
        info.type = target;
        info.number = 1.0;

        if (is_protected(source)) {
            if (same_type(source, target)) {
                return record(e, std::move(info));
            }
            if (!is_protected(target)) {
                fail(e.pos, "E_PHI",
                     "casting protected " + type_text(source) + " to " + type_text(target) +
                         " would expose patient data; keep it protected");
            }
            fail(e.pos, "E_TYPE",
                 "cannot cast " + type_text(source) + " to " + type_text(target));
        }
        if (is_protected(target)) {
            fail(e.pos, "E_TYPE",
                 "a cast cannot create protected data from " + type_text(source) +
                     "; construct it with `Phi::new(...)`");
        }

        if (source.kind == Kind::Array || target.kind == Kind::Array) {
            require_assignable(target, source, e.pos, "array cast");
            info.type = join_types(target, source);
            return record(e, std::move(info));
        }

        if (target.kind == Kind::Int32) {
            if (source.kind == Kind::Int32) {
                return record(e, std::move(info)); // Identity.
            }
            fail(e.pos, "E_TYPE",
                 "cannot cast " + type_text(source) +
                     " to i32; only integer literals and i32 values can be used as i32, "
                     "f64 values and quantities are never narrowed");
        }
        if (source.kind == Kind::Int32) {
            if (target.kind == Kind::Number) {
                // Exact widening; f64[unit] then attaches the indicated unit.
                return record(e, std::move(info));
            }
            fail(e.pos, "E_TYPE", "cannot cast i32 to " + type_text(target));
        }

        if (source.kind == Kind::Point && target.kind == Kind::Point) {
            if (source.frame != target.frame) {
                fail(e.pos, "E_SPACE",
                     "`as` cannot relabel " + type_text(source) + " as " + type_text(target) +
                         "; transform it explicitly with `Affine::<" + frame_name(source.frame) + "," +
                         frame_name(target.frame) + ">::flip_xy() * point`");
            }
            return record(e, std::move(info));
        }

        if (source.kind == Kind::Affine && target.kind == Kind::Affine) {
            if (!same_type(source, target)) {
                fail(e.pos, "E_SPACE",
                     "`as` cannot relabel " + type_text(source) + " as " + type_text(target) +
                         "; construct the intended transform directly");
            }
            return record(e, std::move(info));
        }

        if (source.kind == Kind::Number && target.kind == Kind::Number) {
            // A bare f64 has no scale, so `as` attaches the target unit verbatim.
            // A quantity (f64[1] included) is converted exactly; the unit library
            // reports a dimension mismatch or an unrepresentable scale factor.
            if (source.quantity && !(source.unit == target.unit)) {
                info.number = conversion_factor(source.unit, target.unit, e.pos);
            }
            info.type.quantity = source.quantity || target.quantity;
            return record(e, std::move(info));
        }

        if (source.kind == target.kind) {
            return record(e, std::move(info)); // e.g. str as String.
        }

        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target));
    }

    const Program& program_;
    const Function* current_function_ = nullptr;
    bool in_contract_ = false;
    std::unordered_map<const Function*, std::vector<const Function*>> callers_;
    std::unordered_set<const Function*> writes_output_;
    std::vector<std::pair<Position, const Function*>> contract_calls_;
    Analysis analysis_;
    Unit mm_;
};

// ---------------------------------------------------------------------------
// Interpreter
// ---------------------------------------------------------------------------

struct Value {
    double number = 0.0;
    std::int32_t integer = 0; // i32 values; never routed through double.
    bool boolean = false;
    std::string text; // Plain text, or the (never displayed) contents of protected data.
    std::array<double, 3> xyz{};
    // Array elements, shared and immutable so copies are shallow. A repeat
    // `[v; N]` stores the single value v; its logical length is in its type.
    std::shared_ptr<const std::vector<Value>> items;
};

std::string display(const Value& value, const Type& type) {
    switch (type.kind) {
    case Kind::Number: {
        std::string s = format_number(value.number);
        if (!type.unit.symbols.empty()) {
            s += " " + unit_text(type.unit);
        }
        return s;
    }
    case Kind::Int32:
        return std::to_string(value.integer);
    case Kind::Bool:
        return value.boolean ? "true" : "false";
    case Kind::Text:
        return value.text;
    case Kind::Point:
        return "Point3<" + frame_name(type.frame) + ">(" + format_number(value.xyz[0]) + " mm, " +
               format_number(value.xyz[1]) + " mm, " + format_number(value.xyz[2]) + " mm)";
    case Kind::Affine:
        return "Affine<" + frame_name(type.frame) + "," + frame_name(type.target) + ">::flip_xy";
    default:
        // Unreachable for checked programs; never reveal protected contents.
        return "<redacted>";
    }
}

class Interpreter {
public:
    Interpreter(const Analysis& analysis, std::ostream& out) : analysis_(analysis), out_(out) {}

    void run() { call(*analysis_.main, {}, analysis_.main->pos); }

private:
    using Env = Bindings<Value>;
    struct FunctionReturn { Value value; };

    static constexpr int max_depth = 256;

    const ExprInfo& info(const Expr& e) const { return analysis_.exprs.at(&e); }

    static double finite(double value, Position pos, const std::string& what) {
        if (!std::isfinite(value)) {
            fail(pos, "E_RUNTIME", "numeric overflow: " + what + " is not a finite f64");
        }
        return value;
    }

    Value call(const Function& fn, std::vector<Value> args, Position pos) {
        if (depth_ >= max_depth) {
            fail(pos, "E_RUNTIME",
                 "recursion limit of " + std::to_string(max_depth) + " nested calls exceeded in `" +
                     fn.name + "`");
        }
        struct DepthGuard {
            int& depth;
            explicit DepthGuard(int& d) : depth(d) { ++depth; }
            ~DepthGuard() { --depth; }
        } guard(depth_);

        Env env;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            env.locals.emplace(fn.params[i].name, std::move(args[i]));
        }
        for (const Contract& clause : fn.contracts) {
            if (clause.kind == Contract::Kind::Pre && !eval(clause.predicate, env).boolean) {
                fail(clause.pos, "E_RUNTIME", "precondition failed in `" + fn.name + "`");
            }
        }
        Value result;
        try {
            Env body{&env, {}};
            result = eval_statements(fn.body, body);
        } catch (FunctionReturn& returned) {
            result = std::move(returned.value);
        }
        for (const Contract& clause : fn.contracts) {
            if (clause.kind != Contract::Kind::Post) continue;
            Env predicate_scope{&env, {}};
            if (!clause.binding.empty()) predicate_scope.locals.emplace(clause.binding, result);
            if (!eval(clause.predicate, predicate_scope).boolean) {
                fail(clause.pos, "E_RUNTIME", "postcondition failed in `" + fn.name + "`");
            }
        }
        return result;
    }

    Value eval_statements(const std::vector<Statement>& statements, Env& env) {
        for (const Statement& st : statements) {
            switch (st.kind) {
            case Statement::Kind::Let:
                env.locals.emplace(st.name, eval(st.values.front(), env));
                break;
            case Statement::Kind::Expression:
                eval(st.values.front(), env);
                break;
            case Statement::Kind::Return:
                throw FunctionReturn{st.values.empty() ? Value{} : eval(st.values.front(), env)};
            case Statement::Kind::Tail:
                return eval(st.values.front(), env);
            }
        }
        return Value{};
    }

    Value eval(const Expr& e, Env& env) {
        const ExprInfo& meta = info(e);
        if (meta.i32_literal) {
            Value v;
            v.integer = *meta.i32_literal;
            return v;
        }
        switch (e.kind) {
        case Expr::Kind::Boolean: {
            Value v;
            v.boolean = e.text == "true";
            return v;
        }
        case Expr::Kind::If:
            if (eval(e.args[0], env).boolean) return eval(e.args[1], env);
            return e.args.size() == 3 ? eval(e.args[2], env) : Value{};
        case Expr::Kind::Block: {
            Env local{&env, {}};
            return eval_statements(e.body, local);
        }
        case Expr::Kind::Number: {
            Value v;
            v.number = finite(meta.number, e.pos, "the numeric literal");
            return v;
        }
        case Expr::Kind::String: {
            Value v;
            v.text = e.text;
            return v;
        }
        case Expr::Kind::Name:
            if (const Value* value = env.find(e.text)) return *value;
            fail(e.pos, "E_RUNTIME", "no value for checked binding `" + e.text + "`");
        case Expr::Kind::Format: {
            Value v;
            for (const Expr& part : e.args) {
                if (part.kind == Expr::Kind::String) {
                    v.text += part.text;
                } else {
                    v.text += display(eval(part, env), info(part).type);
                }
            }
            return v;
        }
        case Expr::Kind::Call:
            return eval_call(e, meta, env);
        case Expr::Kind::Method:
            return eval_method(e, meta, env);
        case Expr::Kind::Unary: {
            Value v = eval(e.args[0], env);
            if (e.text == "!") {
                v.boolean = !v.boolean;
            } else if (e.text == "-") {
                if (meta.type.kind == Kind::Int32) {
                    v.integer = eval_i32('-', 0, v.integer, e.pos);
                } else {
                    v.number = -v.number;
                }
            }
            return v;
        }
        case Expr::Kind::Binary:
            return eval_binary(e, env);
        case Expr::Kind::Cast: {
            Value v = eval(e.args[0], env);
            if (info(e.args[0]).type.kind == Kind::Int32) {
                if (meta.type.kind == Kind::Number) {
                    v.number = static_cast<double>(v.integer); // Exact for every i32.
                }
                return v;
            }
            if (meta.type.kind == Kind::Number) {
                v.number = finite(v.number * meta.number, e.pos, "the unit conversion result");
            }
            return v;
        }
        case Expr::Kind::Array:
        case Expr::Kind::Repeat: {
            // Repeat has one argument to evaluate, even when its length is zero.
            auto items = std::make_shared<std::vector<Value>>();
            items->reserve(e.args.size());
            for (const Expr& element : e.args) {
                items->push_back(eval(element, env)); // Left to right, once each.
            }
            Value v;
            v.items = std::move(items);
            return v;
        }
        case Expr::Kind::Index:
            return eval_index(e, env);
        }
        return Value{};
    }

    Value eval_index(const Expr& e, Env& env) {
        const Value receiver = eval(e.args[0], env);
        const Value index = eval(e.args[1], env);
        const std::int32_t length = info(e.args[0]).type.length;
        if (index.integer < 0 || index.integer >= length) {
            fail(e.pos, "E_RUNTIME", "array index out of bounds");
        }
        const std::vector<Value>& items = *receiver.items;
        const std::size_t slot = items.size() == 1 ? 0 : static_cast<std::size_t>(index.integer);
        return items.at(slot);
    }

    Value eval_call(const Expr& e, const ExprInfo& meta, Env& env) {
        switch (meta.builtin) {
        case Builtin::Assert:
            if (!eval(e.args[0], env).boolean) fail(e.pos, "E_RUNTIME", "assertion failed");
            return Value{};
        case Builtin::Println:
        case Builtin::LogInfo: {
            const Value v = eval(e.args[0], env);
            out_ << display(v, info(e.args[0]).type) << '\n';
            return Value{};
        }
        case Builtin::PhiNew:
            return eval(e.args[0], env);
        case Builtin::PointNew: {
            Value p;
            for (std::size_t i = 0; i < 3; ++i) {
                p.xyz[i] = eval(e.args[i], env).number;
            }
            return p;
        }
        case Builtin::AffineFlip:
            return Value{};
        case Builtin::None:
            break;
        }
        std::vector<Value> args;
        args.reserve(e.args.size());
        for (const Expr& arg : e.args) {
            args.push_back(eval(arg, env));
        }
        return call(*meta.callee, std::move(args), e.pos);
    }

    Value eval_method(const Expr& e, const ExprInfo& meta, Env& env) {
        Value receiver = eval(e.args[0], env);
        std::vector<Value> args;
        for (std::size_t i = 1; i < e.args.size(); ++i) {
            args.push_back(eval(e.args[i], env));
        }
        switch (meta.method) {
        case Method::Distance: {
            const Value& other = args.at(0);
            Value d;
            d.number = finite(std::hypot(receiver.xyz[0] - other.xyz[0],
                                         receiver.xyz[1] - other.xyz[1],
                                         receiver.xyz[2] - other.xyz[2]),
                              e.pos, "the distance");
            return d;
        }
        case Method::Len: {
            Value n;
            n.integer = info(e.args[0]).type.length;
            return n;
        }
        case Method::Clone:
        case Method::None:
            break;
        }
        return receiver;
    }

    template<class T>
    static bool compare_numbers(std::string_view op, T left, T right) {
        if (op == "==") return left == right;
        if (op == "!=") return left != right;
        if (op == "<") return left < right;
        if (op == "<=") return left <= right;
        if (op == ">") return left > right;
        return left >= right;
    }

    Value eval_binary(const Expr& e, Env& env) {
        const std::string op = compact(e.text);
        const Value left = eval(e.args[0], env);
        const Value right = eval(e.args[1], env);

        const Kind operand = info(e.args[0]).type.kind;
        if (operand == Kind::Affine) {
            Value p;
            p.xyz = {-right.xyz[0], -right.xyz[1], right.xyz[2]};
            return p;
        }

        Value v;
        if (info(e).type.kind == Kind::Bool) {
            if (operand == Kind::Int32) v.boolean = compare_numbers(op, left.integer, right.integer);
            else if (operand == Kind::Number) v.boolean = compare_numbers(op, left.number, right.number);
            else {
                const bool equal = operand == Kind::Bool ? left.boolean == right.boolean : left.text == right.text;
                v.boolean = op == "==" ? equal : !equal;
            }
            return v;
        }
        if (info(e).type.kind == Kind::Int32) {
            v.integer = eval_i32(op.front(), left.integer, right.integer, e.pos);
            return v;
        }
        if (op == "+") {
            v.number = left.number + right.number;
        } else if (op == "-") {
            v.number = left.number - right.number;
        } else if (op == "*") {
            v.number = left.number * right.number;
        } else {
            if (right.number == 0.0) {
                fail(e.pos, "E_RUNTIME", "division by zero");
            }
            v.number = left.number / right.number;
        }
        v.number = finite(v.number, e.pos, "the result of `" + op + "`");
        return v;
    }

    const Analysis& analysis_;
    std::ostream& out_;
    int depth_ = 0;
};

} // namespace

void check(const Program& program) {
    Checker(program).run();
}

// Performs the complete static check itself, so callers must not call check()
// first; an invalid program is rejected before any output is produced.
void execute(const Program& checked_program, std::ostream& out) {
    const Analysis analysis = Checker(checked_program).run();
    Interpreter(analysis, out).run();
}

} // namespace salus
