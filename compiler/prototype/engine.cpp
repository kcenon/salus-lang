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

#include "analysis.hpp"
#include "i32.hpp"
#include "ownership.hpp"
#include "pattern_coverage.hpp"
#include "repl.hpp"
#include "scalar_io.hpp"
#include "scheduler.hpp"
#include "spatial.hpp"
#include "syntax.hpp"
#include "units.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus {
namespace {

using namespace detail;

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

constexpr int max_array_rank = 256;
constexpr const char* atomic_name = "AtomicI32";

Type struct_type(const StructInfo& structure) {
    Type t;
    t.kind = Kind::Struct;
    t.structure = &structure;
    return t;
}

bool is_enum(const Type& type) {
    return type.kind == Kind::Struct && type.structure->decl->variants.has_value();
}

const Type& leaf_type(const Type& type) {
    const Type* t = &type;
    while (t->kind == Kind::Array) t = t->element.get();
    return *t;
}

bool is_owned(const Type& type) {
    return leaf_type(type).kind == Kind::Struct;
}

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
    case Kind::Struct:
        return a.structure == b.structure;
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
    const Type& leaf = leaf_type(t);
    if (leaf.kind == Kind::Struct) return leaf.structure->protected_fields;
    return leaf.kind == Kind::Phi || leaf.kind == Kind::PatientId;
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
    case Kind::Range:
        return "Range<i32>";
    case Kind::JobPriority:
        return "task::Priority";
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
    case Kind::Struct:
        return t.structure->decl->name;
    case Kind::Channel:
        return "Channel<i32>";
    case Kind::TaskScope:
        return "task scope";
    case Kind::Atomic:
        return atomic_name;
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
Type parse_type(std::string_view raw, Position pos, const StructTable& structures, int rank = 0) {
    if (raw.starts_with('[')) {
        if (rank >= max_array_rank) fail(pos, "E_TYPE", "array type is nested too deeply");
        // The parser spells arrays as [T;N]. The outer separator is always
        // last, even when T is another array or contains a unit expression.
        const auto semi = raw.rfind(';');
        if (semi == std::string_view::npos || !raw.ends_with(']')) {
            fail(pos, "E_TYPE", "malformed array type; write `[T;N]`, e.g. `[f64[mg];3]`");
        }
        Type element = parse_type(raw.substr(1, semi - 1), pos, structures, rank + 1);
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
    const auto named = structures.find(s);
    if (named != structures.end()) return struct_type(named->second);
    if (s.empty() || s == "void") {
        return void_type();
    }
    if (s == "f64") {
        return number_type(Unit{}, false);
    }
    if (s == "i32") {
        return simple_type(Kind::Int32);
    }
    if (s == "task::Priority") return simple_type(Kind::JobPriority);
    if (s == "Range<i32>") return simple_type(Kind::Range);
    if (s == "Range" || s.starts_with("Range<"))
        fail(pos, "E_TYPE", "unsupported range type `" + s + "`; write Range<i32>");
    if (s == "bool") {
        return simple_type(Kind::Bool);
    }
    if (s == "&str" || s == "str" || s == "String") {
        return simple_type(Kind::Text);
    }
    if (s == "PatientId") {
        return simple_type(Kind::PatientId);
    }
    if (s.starts_with("Channel<") && s.ends_with('>')) {
        const std::string element = s.substr(8, s.size() - 9);
        if (element == "i32") return simple_type(Kind::Channel);
        fail(pos, "E_TYPE",
             "unsupported channel type `" + s + "`; channels carry only i32, write Channel<i32>");
    }
    if (s == "Channel") {
        fail(pos, "E_TYPE", "`Channel` needs its element type; write Channel<i32>");
    }
    if (s == atomic_name) {
        return simple_type(Kind::Atomic);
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
             "Point3<Lps>, Point3<Ras>, Affine<From,To>, Phi<str>, PatientId, Channel<i32>, AtomicI32, arrays [T;N] and declared structs or enums");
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

// ---------------------------------------------------------------------------
// Analysis results shared between checker and interpreter
// ---------------------------------------------------------------------------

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
    if (e.kind == Expr::Kind::Match || e.kind == Expr::Kind::IfLet) {
        return std::ranges::all_of(e.arms, [&](const MatchArm& arm) {
            return is_integer_literal_tree(e.args[arm.value]);
        });
    }
    return is_bare_integer(e);
}

// ---------------------------------------------------------------------------
// Checker
// ---------------------------------------------------------------------------

enum class ModuleCheck { Program, Library, Editor };

struct BindingType : Type {
    explicit BindingType(Type type, bool writable = false) : Type(std::move(type)), is_mutable(writable) {}
    bool is_mutable;
};

class Checker {
public:
    Checker(const Program& program, Analysis& analysis) : program_(program), analysis_(analysis) {}

    void check_module(ModuleCheck mode, Callers* callers = nullptr,
                      std::vector<Diagnostic>* diagnostics = nullptr, std::size_t limit = 1) {
        mm_ = parse_unit("mm", Position{});
        collect_structures();
        collect_signatures();
        const auto independent = [&](auto inspect) {
            try { inspect(); }
            catch (const Diagnostic& diagnostic) {
                if (diagnostics) diagnostics->push_back(diagnostic);
                else if (mode != ModuleCheck::Editor) throw;
            }
        };
        const auto full = [&] { return diagnostics && diagnostics->size() >= limit; };
        if (mode == ModuleCheck::Program || (mode == ModuleCheck::Library && analysis_.functions.contains("main")))
            independent([&] { check_main(); });
        for (const Function& fn : program_.functions) {
            if (full()) return;
            independent([&] { check_body(fn); });
        }
        for (const Structure& structure : program_.structures) {
            if (full()) return;
            if (structure.destructor) independent([&] { check_body(*structure.destructor); });
        }
        // Cross-function effects need a complete set of checked bodies.
        if (mode != ModuleCheck::Editor && (!diagnostics || diagnostics->empty())) check_effects();
        if (callers) *callers = std::move(callers_);
    }

    Type check_cell(const Statement& st, Bindings<BindingType>& scope, const Function& console) {
        current_function_ = &console;
        in_cell_ = true;
        in_contract_ = false;
        immediate_ = nullptr;
        scope_depth_ = 0;
        restricted_calls_.clear();
        if (st.kind == Statement::Kind::Return) fail(st.pos, "E_TYPE", "return requires a function");
        const Type result = st.kind == Statement::Kind::Let ? check_let(st, scope) :
                            st.kind == Statement::Kind::LetElse ? check_pattern_let(st, scope) :
                            check_expr(single_value(st), scope);
        check_effects();
        return st.kind == Statement::Kind::Let ? scope.locals.at(st.name) : result;
    }

    MoveFacts move_facts(const Expr& expr) const {
        if (expr.kind == Expr::Kind::Number) {
            const auto it = analysis_.exprs.find(&expr);
            return {false, false, false, it != analysis_.exprs.end() && it->second.pattern_exhaustive};
        }
        const auto& info = analysis_.exprs.at(&expr);
        const auto& t = info.type;
        std::optional<std::int64_t> iterations;
        if (t.kind == Kind::Array) iterations = t.length;
        if (t.kind == Kind::Range && expr.kind == Expr::Kind::Range) {
            const auto first = analysis_.exprs.at(&expr.args[0]).i32_literal;
            const auto end = analysis_.exprs.at(&expr.args[1]).i32_literal;
            if (first && end) iterations = I32Range::bounded(*first, *end, is_inclusive_range(expr.text)).count();
        }
        return MoveFacts{is_owned(t), t.kind == Kind::Struct && t.structure->decl->destructor.has_value(),
                         t.kind == Kind::Never, info.pattern_exhaustive, iterations};
    }

private:
    using Scope = Bindings<BindingType>;

    // A task body or a predicate starts a new control-flow boundary. A loop
    // inside it can still handle its own jumps.
    struct LoopTarget {
        bool*& target;
        bool* previous;
        LoopTarget(bool*& current, bool* next) : target(current), previous(std::exchange(current, next)) {}
        ~LoopTarget() { target = previous; }
    };

    // -- Declarations -------------------------------------------------------

    Type resolve_type(const TypeRef& ref) const {
        return parse_type(ref.name, ref.pos, analysis_.structures);
    }

    const std::vector<const Function*>* destructors_of(const Type& type) const {
        const Type* t = &type;
        while (t->kind == Kind::Array) {
            if (t->length == 0) return nullptr;
            t = t->element.get();
        }
        return t->kind == Kind::Struct ? &t->structure->destructors : nullptr;
    }

    void resolve_layout(StructInfo& info, int nesting) {
        if (info.state == StructInfo::State::Ready) return;
        if (info.state == StructInfo::State::Resolving) {
            fail(info.decl->pos, "E_TYPE", "recursive by-value field in struct `" + info.decl->name + "`");
        }
        if (nesting >= max_array_rank) fail(info.decl->pos, "E_TYPE", "struct fields are nested too deeply");
        info.state = StructInfo::State::Resolving;
        info.depth = 1;
        std::unordered_set<const Function*> seen;
        if (info.decl->destructor) info.destructors.push_back(&*info.decl->destructor);
        const auto include = [&](const Type& field) {
            const Type& leaf = leaf_type(field);
            int levels = field.rank + 1;
            if (leaf.kind == Kind::Struct) {
                auto& child = analysis_.structures.at(leaf.structure->decl->name);
                resolve_layout(child, nesting + 1);
                levels += child.depth;
            }
            if (levels > max_array_rank) fail(info.decl->pos, "E_TYPE", "struct fields are nested too deeply");
            if (levels > info.depth) info.depth = levels;
            info.protected_fields |= is_protected(field);
            if (const auto* targets = destructors_of(field)) {
                for (const Function* dtor : *targets) {
                    if (seen.insert(dtor).second) info.destructors.push_back(dtor);
                }
            }
        };
        for (const Type& field : info.fields) include(field);
        for (const VariantInfo& variant : info.variants)
            for (const Type& field : variant.fields) include(field);
        info.state = StructInfo::State::Ready;
    }

    void collect_fields(FieldLayout& layout, const std::vector<Parameter>& fields, const std::string& name) {
        for (const Parameter& field : fields) {
            if (!field.name.empty() && !layout.field_indices.emplace(field.name, layout.fields.size()).second)
                fail(field.pos, "E_NAME", "duplicate field `" + field.name + "` in `" + name + "`");
            Type type = resolve_type(field.type);
            if (type.kind == Kind::Void) fail(field.pos, "E_TYPE", "a field cannot have type void");
            layout.fields.push_back(std::move(type));
        }
    }

    void collect_structures() {
        static const std::unordered_set<std::string> builtin_names = {
            "void", "f64", "i32", "bool", "str", "String", "PatientId", "Point3", "Affine", "Phi",
            atomic_name
        };
        for (const Structure& decl : program_.structures) {
            if (builtin_names.contains(decl.name)) {
                fail(decl.pos, "E_NAME", "type `" + decl.name + "` conflicts with a built-in type");
            }
            auto [entry, inserted] = analysis_.structures.try_emplace(decl.name);
            if (!inserted) fail(decl.pos, "E_NAME", "type `" + decl.name + "` is declared twice");
            entry->second.decl = &decl;
        }
        for (const Structure& decl : program_.structures) {
            StructInfo& info = analysis_.structures.at(decl.name);
            collect_fields(info, decl.fields, decl.name);
            if (!decl.variants) continue;
            for (const EnumVariant& variant : *decl.variants) {
                const auto tag = info.variants.size();
                if (tag >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
                    fail(variant.name.pos, "E_TYPE", "too many enum variants");
                if (!info.variant_indices.emplace(variant.name.name, tag).second)
                    fail(variant.name.pos, "E_NAME", "duplicate variant `" + variant.name.name + "` in `" + decl.name + "`");
                VariantInfo& layout = info.variants.emplace_back();
                layout.decl = &variant;
                layout.tag = static_cast<std::int32_t>(tag);
                collect_fields(layout, variant.fields, decl.name + "::" + variant.name.name);
            }
        }
        for (auto& entry : analysis_.structures) {
            auto& info = entry.second;
            resolve_layout(info, 0);
            if (info.decl->destructor) {
                analysis_.signatures.emplace(&*info.decl->destructor,
                                             Signature{{struct_type(info)}, void_type()});
            }
        }
    }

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
                Type t = resolve_type(param.type);
                if (t.kind == Kind::Void) {
                    fail(param.type.pos, "E_TYPE",
                         "parameter `" + param.name + "` of `" + fn.name +
                             "` cannot have type void; use a value type such as f64 or str");
                }
                sig.params.push_back(std::move(t));
            }
            sig.result = resolve_type(fn.result);
            if (fn.is_test && (!sig.params.empty() || (sig.result.kind != Kind::Void && sig.result.kind != Kind::Int32)))
                fail(fn.pos, "E_TYPE", "#[test] functions must take no parameters and return void or i32");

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
        if (sig.result.kind != Kind::Void && sig.result.kind != Kind::Int32) {
            fail(fn.result.pos, "E_TYPE",
                 "`main` must return void or i32 but is declared to return " + type_text(sig.result) +
                     "; remove the `-> " + type_text(sig.result) + "` annotation or declare `-> i32`");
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
        // An earlier body in the same editor check may have failed inside a predicate or task.
        immediate_ = nullptr;
        scope_depth_ = 0;
        in_contract_ = false;
        predicate_outer_ = nullptr;
        const Signature& sig = analysis_.signatures.at(&fn);
        Scope scope;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            scope.locals.emplace(fn.params[i].name, sig.params[i]);
            if (fn.params[i].name != "self") note_drops(sig.params[i], fn.params[i].pos);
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
        if (!analysis_.structures.empty()) {
            check_moves(fn, [this](const Expr& e) { return move_facts(e); });
        }
    }

    void check_predicate(const Expr& predicate, const Scope& scope) {
        const LoopTarget boundary(loop_break_, nullptr);
        const bool previous = std::exchange(in_contract_, true);
        const Scope* outer = std::exchange(predicate_outer_, &scope);
        const Type type = check_expr(predicate, scope);
        predicate_outer_ = outer;
        in_contract_ = previous;
        require_assignable(simple_type(Kind::Bool), type, predicate.pos, "contract predicate");
    }

    void note_call(const Function& callee, Position at) {
        // Console cells have no callers. Keep the checked module's effect graph across cells.
        if (!in_cell_) callers_[&callee].push_back(current_function_);
        if (in_contract_) restricted_calls_.push_back({at, &callee, "contract predicate"});
    }

    void note_drops(const Type& type, Position at) {
        if (const auto* targets = destructors_of(type)) {
            for (const Function* dtor : *targets) note_call(*dtor, at);
        }
    }

    // Work backwards from observable operations. This also finds indirect effects in
    // mutually recursive and forward-declared helpers and implicit destructors.
    void check_effects() {
        if (restricted_calls_.empty()) return;
        const auto output = reaching_callers(callers_, writes_output_);
        const auto tasks = reaching_callers(callers_, task_effects_);
        const auto input = reaching_callers(callers_, reads_input_);
        for (const auto& [pos, callee, context] : restricted_calls_) {
            const std::string who = std::string(context) + " calls `" + callee->name + "`, which can ";
            if (output.contains(callee)) {
                fail(pos, "E_TYPE", who + "write output");
            }
            if (input.contains(callee)) {
                fail(pos, "E_TYPE", who + "read input");
            }
            if (tasks.contains(callee)) {
                fail(pos, "E_TYPE", who + "run tasks, create channels, access atomics or read the clock");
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
                value = check_let(st, scope);
                break;
            case Statement::Kind::LetElse:
                value = check_pattern_let(st, scope);
                break;
            case Statement::Kind::Expression:
                value = check_expr(single_value(st), scope);
                break;
            case Statement::Kind::Return:
                if (in_cell_) fail(st.pos, "E_TYPE", "return requires a function");
                if (in_contract_) fail(st.pos, "E_TYPE", "a contract predicate cannot return from its enclosing function");
                if (scope_depth_ > 0) {
                    fail(st.pos, "E_TYPE",
                         "`return` inside a `task::scope` or `task::timeout_at` body is not supported; "
                         "let the body finish and return after the awaited scope");
                }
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

    void require_new_binding(const std::string& name, const Scope& scope, Position pos) const {
        if (scope.locals.contains(name))
            fail(pos, "E_NAME", "`" + name + "` is already declared in `" + current_function_->name +
                 "`; choose a new name for a second binding in the same scope");
    }

    Type binding_type(const Statement& st, const Scope& scope, bool want_i32) {
        const Expr& value = st.values.front();
        const std::string label = std::string(st.is_mutable ? "var " : "let ") + (st.name.empty() ? "pattern" : st.name);
        if (st.annotation.name.empty()) {
            const Type type = check_expr(value, scope, want_i32);
            if (type.kind == Kind::Void)
                fail(value.pos, "E_TYPE", "`" + label + "` cannot bind a void value; the expression produces no result");
            return type;
        }
        Type bound = resolve_type(st.annotation);
        if (bound.kind == Kind::Void)
            fail(st.annotation.pos, "E_TYPE", "`" + label + "` cannot be annotated as void; use a value type");
        const Type actual = check_expected(value, scope, bound);
        require_assignable(bound, actual, value.pos, label);
        return bound.kind == Kind::Array || st.is_mutable ? join_types(bound, actual) : bound;
    }

    Type check_let(const Statement& st, Scope& scope) {
        require_new_binding(st.name, scope, st.pos);
        Type bound = binding_type(st, scope, false);
        analysis_.locals.insert_or_assign(&st, bound);
        scope.locals.emplace(st.name, BindingType(std::move(bound), st.is_mutable));
        return analysis_.exprs.at(&st.values.front()).type;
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
            static_cast<void>(unit_conversion(have.unit, want.unit, pos));
        } catch (const Diagnostic& d) {
            return d.message;
        }
        return "both measure the same dimension at a different scale and Salus never converts "
               "implicitly; convert explicitly with `as " +
               type_text(want) + "`";
    }

    // Number with an affine (point) unit: Cel or [degF].
    static bool is_point_quantity(const Type& t) {
        return t.kind == Kind::Number && is_affine_unit(t.unit);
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
        if (t.kind == Kind::Struct) fail(pos, "E_TYPE", what + " needs a displayable field of " + type_text(t));
        if (t.kind == Kind::Atomic) {
            fail(pos, "E_TYPE",
                 what + " cannot display opaque " + type_text(t) + "; display its value with `.load()`");
        }
        if (t.kind == Kind::Channel || t.kind == Kind::TaskScope || t.kind == Kind::JobPriority) {
            fail(pos, "E_TYPE", what + " cannot display opaque " + type_text(t));
        }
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
        if (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Method ||
            e.kind == Expr::Kind::Format || e.kind == Expr::Kind::Construct) {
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
        if (known != analysis_.exprs.end()) {
            const bool same_context = known->second.i32_context == want_i32 &&
                                      expect == nullptr && !known->second.had_array_context;
            // A loop's result is independent of the surrounding value context.
            if (same_context || e.kind == Expr::Kind::While || e.kind == Expr::Kind::WhileLet ||
                e.kind == Expr::Kind::For)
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
        case Expr::Kind::While: case Expr::Kind::WhileLet:
            return check_while(e, scope);
        case Expr::Kind::For:
            return check_for(e, scope);
        case Expr::Kind::Break: case Expr::Kind::Continue: {
            const bool stop = e.kind == Expr::Kind::Break;
            if (!loop_break_) fail(e.pos, "E_TYPE", std::string(stop ? "`break`" : "`continue`") +
                                   " requires an enclosing loop in the same function, task body or predicate");
            if (stop) *loop_break_ = true;
            return record(e, simple_type(Kind::Never));
        }
        case Expr::Kind::Match: case Expr::Kind::IfLet:
            return check_match(e, scope, want_i32, expect);
        case Expr::Kind::Block: {
            Scope local{&scope, {}};
            return record(e, check_statements(e.body, local, want_i32, false, expect));
        }
        case Expr::Kind::Array:
        case Expr::Kind::Repeat:
            return check_array(e, scope, expect);
        case Expr::Kind::Range: {
            const Type i32 = simple_type(Kind::Int32);
            const Type first = check_expected(e.args[0], scope, i32);
            require_assignable(i32, first, e.args[0].pos, "range start");
            const Type end = check_expected(e.args[1], scope, i32);
            require_assignable(i32, end, e.args[1].pos, "range end");
            return record(e, simple_type(first.kind == Kind::Never || end.kind == Kind::Never ? Kind::Never : Kind::Range));
        }
        case Expr::Kind::Index:
            return check_index(e, scope);
        case Expr::Kind::Construct:
            return check_construct(e, scope);
        case Expr::Kind::Field:
            return check_field(e, scope);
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
            return check_binary(e, scope, want_i32, e.text);
        case Expr::Kind::Assign:
            return check_assign(e, scope);
        case Expr::Kind::Cast:
            return check_cast(e, scope);
        case Expr::Kind::Await:
            return check_await(e, scope);
        case Expr::Kind::Scope:
            return check_scope(e, scope);
        case Expr::Kind::Timeout:
            return check_timeout(e, scope);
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

    PatternInfo resolve_variant_pattern(const Pattern& p, const StructInfo& owner, Scope& names) {
        if (enum_owner(p.path) != &owner)
            fail(p.pos, "E_TYPE", "expected a variant of `" + owner.decl->name + "`, got `" + p.path + "`");
        const VariantInfo& v = lookup_variant(owner, p.path, p.variant_pos);
        if (p.form != v.decl->form) fail(p.pos, "E_TYPE", "pattern form does not match variant `" + p.path + "`");
        PatternInfo info{&v, {}};
        if (p.fields.size() > v.fields.size() && p.form == VariantForm::Tuple)
            fail(p.pos, "E_TYPE", "too many slots in tuple pattern `" + p.path + "`");
        std::vector<bool> seen(v.fields.size());
        for (std::size_t i = 0; i < p.fields.size(); ++i) {
            const PatternField& f = p.fields[i];
            std::size_t index = i;
            if (p.form == VariantForm::Record) {
                const auto it = v.field_indices.find(f.field.name);
                if (it == v.field_indices.end()) fail(f.field.pos, "E_NAME", "unknown pattern field `" + f.field.name + "`");
                index = it->second;
                if (seen[index]) fail(f.field.pos, "E_NAME", "repeated pattern field `" + f.field.name + "`");
            }
            seen[index] = true;
            if (f.binder.name == "_") continue;
            if (!names.locals.emplace(f.binder.name, v.fields[index]).second)
                fail(f.binder.pos, "E_NAME", "duplicate pattern binding `" + f.binder.name + "`");
            info.bindings.push_back({f.binder.name, index, v.fields[index]});
        }
        if (!p.rest && p.fields.size() != v.fields.size())
            fail(p.pos, "E_TYPE", "missing payload in pattern `" + p.path + "`; bind or discard each field");
        return info;
    }

    struct PatternDomain {
        Type type;
        std::int32_t low = 0, high = 0;
        PatternCoverage covered;
        std::unordered_set<std::string_view> strings;

        explicit PatternDomain(Type t) : type(std::move(t)) {
            if (is_enum(type)) high = static_cast<std::int32_t>(type.structure->variants.size()) - 1;
            else if (type.kind == Kind::Bool) high = 1;
            else if (type.kind == Kind::JobPriority) high = static_cast<std::int32_t>(JobPriority::High);
            else if (type.kind == Kind::Int32) {
                low = std::numeric_limits<std::int32_t>::min();
                high = std::numeric_limits<std::int32_t>::max();
            }
        }

        // For str the interval [0, 0] represents the open remainder. Only a
        // catch-all can cover it. Literal keys borrow the parsed program's bytes.
        bool include(const Pattern& pattern, std::int32_t lo, std::int32_t hi, bool guarded) {
            if (lo > hi || !covered.first_missing(lo, hi)) return false;
            if (pattern.kind == Pattern::Kind::String)
                return guarded ? !strings.contains(pattern.literal) : strings.insert(pattern.literal).second;
            if (!guarded) covered.add(lo, hi);
            return true;
        }

        std::optional<std::int64_t> missing() const {
            return low <= high ? covered.first_missing(low, high) : std::nullopt;
        }

        std::string witness(std::int64_t value) const {
            if (is_enum(type)) return type.structure->decl->name + "::" +
                type.structure->variants.at(value).decl->name.name;
            if (type.kind == Kind::Bool) return value ? "true" : "false";
            if (type.kind == Kind::JobPriority)
                return "task::Priority::" + std::string(job_priority_names.at(value));
            if (type.kind == Kind::Text) return "other strings";
            return std::to_string(value);
        }
    };

    static bool integer_patterns(const std::vector<Pattern>& patterns) {
        return std::ranges::any_of(patterns, [](const Pattern& p) { return p.kind == Pattern::Kind::Integer; });
    }

    // A returning subject has no runtime value. Its written patterns still determine the arm types.
    void infer_pattern_type(Type& type, const std::vector<Pattern>& patterns) const {
        for (const Pattern& p : patterns) {
            if (p.kind == Pattern::Kind::Boolean) type = simple_type(Kind::Bool);
            if (p.kind == Pattern::Kind::JobPriority) type = simple_type(Kind::JobPriority);
            if (p.kind == Pattern::Kind::String) type = simple_type(Kind::Text);
            if (p.kind == Pattern::Kind::Variant)
                if (const auto* owner = enum_owner(p.path)) type = struct_type(*owner);
        }
    }

    void align_alternatives(const Pattern& p, const Pattern& first, const Scope& names, const Scope& expected) {
        const auto mismatch = [&] { fail(p.pos, "E_MATCH", "match alternatives must bind the same names and types"); };
        if (expected.locals.size() != names.locals.size()) mismatch();
        for (const auto& [name, type] : names.locals) {
            const auto it = expected.locals.find(name);
            if (it == expected.locals.end() || !same_type(it->second, type) ||
                leaf_type(it->second).quantity != leaf_type(type).quantity) mismatch();
        }
        if (names.locals.empty()) return;
        // Keep one declaration/drop order, even when the alternatives list fields in different orders.
        auto& current = analysis_.patterns.at(&p).bindings;
        std::unordered_map<std::string, std::size_t> offsets;
        for (const auto& binding : current) offsets.emplace(binding.name, binding.index);
        current = analysis_.patterns.at(&first).bindings;
        for (auto& binding : current) binding.index = offsets.at(binding.name);
    }

    Scope check_alternatives(const std::vector<Pattern>& patterns, PatternDomain& domain,
                             const Scope& outer, bool guarded, bool& reachable) {
        Scope common{&outer, {}};
        for (const Pattern& p : patterns) {
            Scope names{&outer, {}};
            auto lo = domain.low, hi = domain.high;
            if (p.kind == Pattern::Kind::Binding) {
                names.locals.emplace(p.path, domain.type);
                analysis_.patterns[&p] = {nullptr, {{p.path, 0, domain.type}}};
            } else if (p.kind != Pattern::Kind::Wildcard) {
                const Type& t = domain.type;
                if (is_enum(t) && p.kind == Pattern::Kind::Variant) {
                    PatternInfo info = resolve_variant_pattern(p, *t.structure, names);
                    lo = hi = info.variant->tag;
                    analysis_.patterns[&p] = std::move(info);
                } else if ((t.kind == Kind::Bool && p.kind == Pattern::Kind::Boolean) ||
                           (t.kind == Kind::JobPriority && p.kind == Pattern::Kind::JobPriority) ||
                           (t.kind == Kind::Int32 && p.kind == Pattern::Kind::Integer) ||
                           (t.kind == Kind::Text && p.kind == Pattern::Kind::String)) {
                    lo = p.lo;
                    hi = p.hi;
                } else if (is_protected(t) && !is_enum(t)) {
                    fail(p.pos, "E_PHI", "a pattern cannot inspect a protected value");
                } else {
                    fail(p.pos, "E_TYPE", is_enum(t) ? "expected a variant of `" + type_text(t) + "` or `_`" :
                         t.kind == Kind::Bool ? "expected a bool pattern" :
                         t.kind == Kind::Int32 ? "expected an i32 pattern" :
                         t.kind == Kind::Text ? "expected a string literal or `_`" : "cannot inspect " + type_text(t) + " with this pattern");
                }
            }
            if (&p == &patterns.front()) common.locals = std::move(names.locals);
            else align_alternatives(p, patterns.front(), names, common);
            if (domain.include(p, lo, hi, guarded)) reachable = true;
        }
        return common;
    }

    Type check_while(const Expr& e, const Scope& scope) {
        bool has_break = false;
        const LoopTarget target(loop_break_, &has_break);
        const Expr& head = e.args.front();
        const bool patterned = e.kind == Expr::Kind::WhileLet;
        const Type subject = check_expr(head, scope, patterned && integer_patterns(e.arms.front().patterns));
        Scope body{&scope, {}};
        bool always = head.kind == Expr::Kind::Boolean && head.text == "true";
        if (patterned) {
            if (subject.kind == Kind::Void) fail(head.pos, "E_TYPE", "a pattern requires a value");
            const auto& patterns = e.arms.front().patterns;
            Type type = subject;
            if (type.kind == Kind::Never) {
                type = simple_type(Kind::Int32);
                infer_pattern_type(type, patterns);
            }
            PatternDomain domain(type);
            bool reachable = false;
            body = check_alternatives(patterns, domain, scope, false, reachable);
            always = !domain.missing();
            analysis_.exprs.at(&head).pattern_exhaustive = always;
        } else {
            require_assignable(simple_type(Kind::Bool), subject, head.pos, "`while` condition");
        }
        const Expr& block = e.args.back();
        require_assignable(void_type(), check_expr(block, body), block.pos, "loop body");
        return record(e, !has_break && (always || subject.kind == Kind::Never) ? simple_type(Kind::Never) : void_type());
    }

    Type check_for(const Expr& e, const Scope& scope) {
        const Expr& iterable = e.args.front();
        const Type sequence = check_expr(iterable, scope);
        const auto& patterns = e.arms.front().patterns;
        Type element;
        if (sequence.kind == Kind::Array) {
            element = *sequence.element;
        } else if (sequence.kind == Kind::Range) {
            element = simple_type(Kind::Int32);
        } else if (sequence.kind == Kind::Never) {
            element = simple_type(Kind::Int32);
            infer_pattern_type(element, patterns);
        } else {
            fail(iterable.pos, is_protected(sequence) ? "E_PHI" : "E_TYPE",
                 "`for` expects a fixed array [T; N] or Range<i32>, found " + type_text(sequence));
        }
        PatternDomain domain(element);
        bool reachable = false;
        const Scope body = check_alternatives(patterns, domain, scope, false, reachable);
        if (const auto missing = domain.missing()) {
            fail(patterns.front().pos, "E_MATCH", "refutable for pattern: missing " +
                 domain.witness(*missing) + ". Use `if let` in the loop body to filter elements");
        }
        bool has_break = false;
        const LoopTarget target(loop_break_, &has_break);
        const Expr& block = e.args.back();
        require_assignable(void_type(), check_expr(block, body), block.pos, "loop body");
        return record(e, sequence.kind == Kind::Never ? sequence : void_type());
    }

    Type check_pattern_let(const Statement& st, Scope& scope) {
        Type type = binding_type(st, scope, integer_patterns(st.patterns));
        if (type.kind == Kind::Never) {
            type = simple_type(Kind::Int32);
            infer_pattern_type(type, st.patterns);
        }
        PatternDomain domain(type);
        bool reachable = false;
        const Scope names = check_alternatives(st.patterns, domain, scope, false, reachable);
        const auto missing = domain.missing();
        analysis_.exprs.at(&st.values.front()).pattern_exhaustive = !missing;
        if (st.values.size() == 2) {
            const Expr& fallback = st.values[1];
            if (check_expr(fallback, scope).kind != Kind::Never) {
                const char* hint = loop_break_ ? "Use a break, continue or return, or use `if let`" :
                                                 "Add a return or use `if let`";
                fail(fallback.pos, "E_MATCH", std::string("the `else` block of a pattern binding must exit. ") + hint);
            }
        } else if (missing) {
            fail(st.patterns.front().pos, "E_MATCH", "refutable let pattern: missing " + domain.witness(*missing) +
                 ". Add an `else` block that exits");
        }
        for (const auto& [name, bound] : names.locals) {
            require_new_binding(name, scope, st.patterns.front().pos);
            scope.locals.emplace(name, BindingType(bound, st.is_mutable));
        }
        return analysis_.exprs.at(&st.values.front()).type;
    }

    Type check_match(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        const bool conditional = e.kind == Expr::Kind::IfLet;
        const Type subject = check_expr(e.args.front(), scope, !conditional || integer_patterns(e.arms.front().patterns));
        if (!conditional && is_protected(subject) && !is_enum(subject))
            fail(e.args.front().pos, "E_PHI", "match cannot inspect a protected subject");
        if (!conditional && subject.kind != Kind::Bool && subject.kind != Kind::Int32 && subject.kind != Kind::Text &&
            subject.kind != Kind::Never && subject.kind != Kind::JobPriority && !is_enum(subject))
            fail(e.args.front().pos, "E_TYPE", "match subject must be bool, i32, str or an enum, got " + type_text(subject));
        if (subject.kind == Kind::Void) fail(e.args.front().pos, "E_TYPE", "a pattern requires a value");
        Type type = subject;
        if (type.kind == Kind::Never) {
            if (e.arms.empty()) return record(e, subject);
            type = simple_type(Kind::Int32);
            for (const MatchArm& arm : e.arms) infer_pattern_type(type, arm.patterns);
        }
        PatternDomain domain(type);
        std::vector<Scope> scopes;
        for (const MatchArm& arm : e.arms) {
            bool reachable = false;
            scopes.push_back(check_alternatives(arm.patterns, domain, scope, arm.guard.has_value(), reachable));
            if (conditional && &arm == &e.arms.front())
                analysis_.exprs.at(&e.args.front()).pattern_exhaustive = !domain.missing();
            if (!reachable && !conditional) fail(arm.patterns.front().pos, "E_MATCH", "unreachable match arm");
        }
        if (!conditional) {
            if (const auto missing = domain.missing())
                fail(e.pos, "E_MATCH", "non-exhaustive match: missing " + domain.witness(*missing) +
                     (type.kind == Kind::Text ? "; add an unguarded `_` arm" : "; add an unguarded arm"));
        }

        std::vector<Type> values;
        const Type* array = expect;
        bool integer = want_i32;
        for (const MatchArm& arm : e.arms) {
            const Scope& local = scopes[values.size()];
            if (arm.guard) {
                const Expr& guard = e.args[*arm.guard];
                require_assignable(simple_type(Kind::Bool), check_expr(guard, local), guard.pos, "match guard");
            }
            values.push_back(check_expr(e.args[arm.value], local, integer, array));
            const Type& value = values.back();
            integer |= value.kind == Kind::Int32;
            if (!array && value.kind == Kind::Array) array = &analysis_.exprs.at(&e.args[arm.value]).type;
        }
        Type result = simple_type(Kind::Never);
        if (e.implicit_else)
            require_assignable(void_type(), values.front(), e.args[1].pos, "`if let` without `else`");
        for (std::size_t i = 0; i < e.arms.size(); ++i) {
            const Expr& arm = e.args[e.arms[i].value];
            Type value = values[i];
            if (integer && value.kind == Kind::Number && is_integer_literal_tree(arm))
                value = check_expr(arm, scopes[i], true);
            if (value.kind == Kind::Never) continue;
            if (result.kind == Kind::Never) { result = value; continue; }
            if (is_protected(result) != is_protected(value))
                fail(arm.pos, "E_PHI", conditional ? "both branches of an `if let` must keep patient data protected" :
                                                   "all match arms must keep patient data protected");
            require_assignable(result, value, arm.pos, conditional ? "`if let` branch" : "match arm");
            result = join_types(result, value);
        }
        return record(e, subject.kind == Kind::Never ? subject : result);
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

    const StructInfo* enum_owner(const std::string& path) const {
        const auto sep = path.find("::");
        if (sep == std::string::npos) return nullptr;
        const auto it = analysis_.structures.find(path.substr(0, sep));
        return it != analysis_.structures.end() && it->second.decl->variants ? &it->second : nullptr;
    }

    const VariantInfo& lookup_variant(const StructInfo& owner, const std::string& path, Position pos) const {
        const auto it = owner.variant_indices.find(path.substr(owner.decl->name.size() + 2));
        if (it == owner.variant_indices.end()) fail(pos, "E_NAME", "unknown enum variant `" + path + "`");
        return owner.variants[it->second];
    }

    Type check_name(const Expr& e, const Scope& scope) {
        constexpr std::string_view prefix = "task::Priority::";
        if (e.text.starts_with(prefix)) {
            const auto level = job_priority_named(std::string_view(e.text).substr(prefix.size()));
            if (!level) fail(e.pos, "E_NAME", "unknown job priority; use task::Priority::Low, Normal or High");
            ExprInfo info;
            info.type = simple_type(Kind::JobPriority);
            info.i32_literal = static_cast<std::int32_t>(*level);
            return record(e, std::move(info));
        }
        if (const auto* owner = enum_owner(e.text)) return check_variant(e, scope, *owner, VariantForm::Unit);
        if (e.text.find("::") != std::string::npos)
            fail(e.pos, "E_SYNTAX", "qualified function path `" + e.text + "` requires an argument list");
        if (const auto* type = scope.find(e.text)) {
            if (type->kind == Kind::TaskScope) {
                fail(e.pos, "E_TYPE",
                     "task scope `" + e.text + "` can only be used as the receiver of a scope method; "
                     "it cannot be copied, stored, passed, returned or used as a value");
            }
            ExprInfo info;
            info.type = *type;
            info.mutable_binding = type->is_mutable;
            return record(e, std::move(info));
        }
        if (analysis_.functions.count(e.text) != 0) {
            fail(e.pos, "E_NAME",
                 "`" + e.text + "` is a function, not a value; call it with `" + e.text + "(...)`");
        }
        fail(e.pos, "E_NAME",
             "unknown name `" + e.text + "`; declare it with `let` or as a parameter before use");
    }

    Type check_construct(const Expr& e, const Scope& scope) {
        if (const auto* owner = enum_owner(e.text)) return check_variant(e, scope, *owner, VariantForm::Record);
        const auto entry = analysis_.structures.find(e.text);
        if (entry == analysis_.structures.end()) fail(e.pos, "E_NAME", "unknown struct `" + e.text + "`");
        const StructInfo& structure = entry->second;
        if (structure.decl->variants) fail(e.pos, "E_TYPE", "construct an enum through one of its named variants");
        ExprInfo info;
        info.type = struct_type(structure);
        check_initializers(e, scope, structure, structure.decl->fields, info);
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }

    Type check_variant(const Expr& e, const Scope& scope, const StructInfo& owner, VariantForm form) {
        const VariantInfo& variant = lookup_variant(owner, e.text, e.pos);
        if (variant.decl->form != form) fail(e.pos, "E_TYPE", "constructor form does not match variant `" + e.text + "`");
        ExprInfo info;
        info.type = struct_type(owner);
        info.variant = &variant;
        check_initializers(e, scope, variant, variant.decl->fields, info);
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }

    void check_initializers(const Expr& e, const Scope& scope, const FieldLayout& layout,
                            const std::vector<Parameter>& fields, ExprInfo& info) {
        if (e.kind == Expr::Kind::Call) require_arity(e, e.text, layout.fields.size(), e.args.size());
        std::vector<bool> initialized(layout.fields.size());
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            std::size_t index = i;
            if (e.kind == Expr::Kind::Construct) {
                const FieldName& field = e.fields.at(i);
                const auto found = layout.field_indices.find(field.name);
                if (found == layout.field_indices.end())
                    fail(field.pos, "E_NAME", "`" + e.text + "` has no field `" + field.name + "`");
                index = found->second;
                if (initialized[index]) fail(field.pos, "E_NAME", "field `" + field.name + "` is initialized twice");
            }
            initialized[index] = true;
            const Type& target = layout.fields[index];
            const Type value = check_expected(e.args[i], scope, target);
            const std::string label = fields[index].name.empty() ? "payload " + std::to_string(index + 1)
                                                                 : "field `" + fields[index].name + "`";
            require_signature_type(target, value, e.args[i].pos, label);
            if (target.kind == Kind::Number && value.quantity && !target.quantity)
                fail(e.args[i].pos, "E_UNIT", "declare " + label + " as f64[1] to retain its unit");
            info.field_indices.push_back(index);
        }
        for (std::size_t i = 0; i < initialized.size(); ++i) {
            if (!initialized[i]) {
                fail(e.pos, "E_TYPE", "missing field `" + fields[i].name + "` in `" + e.text + "`");
            }
        }
    }

    Type check_field(const Expr& e, const Scope& scope) {
        const Type receiver = check_expr(e.args.front(), scope);
        if (receiver.kind == Kind::Never) return record(e, receiver);
        if (receiver.kind != Kind::Struct) {
            fail(e.pos, is_protected(receiver) ? "E_PHI" : "E_TYPE",
                 "field `" + e.text + "` is not available on " + type_text(receiver));
        }
        const auto& structure = *receiver.structure;
        const auto found = structure.field_indices.find(e.text);
        if (found == structure.field_indices.end()) {
            fail(e.pos, "E_NAME", "`" + structure.decl->name + "` has no field `" + e.text + "`");
        }
        ExprInfo info;
        info.field_index = found->second;
        info.type = structure.fields[info.field_index];
        return record(e, std::move(info));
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
        const auto* owner = enum_owner(path);
        if (owner && owner->variant_indices.contains(path.substr(owner->decl->name.size() + 2)))
            return check_variant(e, scope, *owner, VariantForm::Tuple);
        ExprInfo info;

        if (path == "assert") {
            require_arity(e, path, 1, e.args.size());
            check_predicate(e.args[0], scope);
            info.builtin = Builtin::Assert;
            const Expr& test = e.args.front();
            info.type = test.kind == Expr::Kind::Boolean && test.text == "false" ? simple_type(Kind::Never) : void_type();
            return record(e, std::move(info));
        }
        if (path == "io::println" || path == "log::info" || path == "trace::audit") {
            require_arity(e, path, 1, e.args.size());
            const Type t = check_expr(e.args[0], scope);
            require_value(t, e.args[0].pos, "`" + path + "`");
            if (is_protected(t)) {
                fail(e.args[0].pos, "E_PHI",
                     "`" + path + "` would output protected " + type_text(t) +
                         "; remove the protected value from the output");
            }
            if (path == "trace::audit") {
                require_assignable(simple_type(Kind::Text), t, e.args[0].pos, "audit event label");
                info.builtin = Builtin::TraceAudit;
            } else {
                require_displayable(t, e.args[0].pos, "`" + path + "`");
                info.builtin = path == "io::println" ? Builtin::Println : Builtin::LogInfo;
            }
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot write output");
            writes_output_.insert(current_function_);
            info.type = void_type();
            return record(e, std::move(info));
        }

        if (path == "channel::bounded") {
            require_arity(e, path, 1, e.args.size());
            const Type i32 = simple_type(Kind::Int32);
            const Type t = check_expected(e.args[0], scope, i32);
            require_assignable(i32, t, e.args[0].pos, "capacity of `channel::bounded`");
            // Validity of the capacity is checked when it is evaluated.
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot create a channel");
            task_effects_.insert(current_function_);
            info.builtin = Builtin::ChannelBounded;
            info.type = simple_type(Kind::Channel);
            return record(e, std::move(info));
        }

        if (path == "time::sleep_until") {
            require_arity(e, path, 1, e.args.size());
            if (immediate_ != &e) {
                fail(e.pos, "E_TYPE",
                     "`time::sleep_until(...)` must be awaited directly in an async function: write "
                     "`time::sleep_until(deadline).await`; a sleep is not a value and cannot be stored, "
                     "passed or spawned");
            }
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract or assert predicate cannot sleep");
            const Type i32 = simple_type(Kind::Int32);
            const Type t = check_expected(e.args[0], scope, i32);
            require_assignable(i32, t, e.args[0].pos, "deadline of `time::sleep_until`");
            // A negative deadline is reported when it is evaluated.
            task_effects_.insert(current_function_);
            info.builtin = Builtin::SleepUntil;
            info.type = void_type();
            return record(e, std::move(info));
        }

        if (path == "time::now") {
            require_arity(e, path, 0, e.args.size());
            // Reading the clock never suspends, but it observes the scheduler.
            if (in_contract_) {
                fail(e.pos, "E_TYPE",
                     "a contract or assert predicate cannot read the clock with `time::now()`");
            }
            task_effects_.insert(current_function_);
            info.builtin = Builtin::ClockNow;
            info.type = simple_type(Kind::Int32);
            return record(e, std::move(info));
        }

        if (path == "io::read_line") {
            require_arity(e, path, 0, e.args.size());
            if (in_contract_) {
                fail(e.pos, "E_TYPE",
                     "a contract or assert predicate cannot read input with `io::read_line()`");
            }
            reads_input_.insert(current_function_);
            info.builtin = Builtin::ReadLine;
            info.type = simple_type(Kind::Text);
            return record(e, std::move(info));
        }

        if (path == "text::field" || path == "text::field_count" || path == "text::byte_len" ||
            path == "text::contains_only") {
            return check_text_call(e, path, scope);
        }

        if (path == "AtomicI32::new") {
            require_arity(e, path, 1, e.args.size());
            const Type i32 = simple_type(Kind::Int32);
            const Type t = check_expected(e.args[0], scope, i32);
            require_assignable(i32, t, e.args[0].pos, "initial value of `AtomicI32::new`");
            note_atomic_effect(e.pos, "create an AtomicI32");
            info.builtin = Builtin::AtomicNew;
            info.type = simple_type(Kind::Atomic);
            return record(e, std::move(info));
        }
        if (path == "Cel::from_absolute" || path == "DegF::from_absolute") {
            return check_from_absolute(e, path, scope);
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
            if (owner) fail(e.pos, "E_NAME", "unknown enum variant `" + path + "`");
            if (path.find("::") != std::string::npos) {
                fail(e.pos, "E_NAME",
                     "unknown function `" + path +
                         "`; available builtins include io::println, io::read_line, text::field, text::field_count, "
                         "text::byte_len, text::contains_only, log::info, Phi::new, "
                         "Point3::<Frame>::new, Affine::<From,To>::flip_xy, channel::bounded, "
                         "AtomicI32::new, time::now, time::sleep_until, Cel::from_absolute and "
                         "DegF::from_absolute");
            }
            fail(e.pos, "E_NAME",
                 "unknown function `" + path + "`; define it with `fn " + path +
                     "(...)` or check the spelling");
        }
        const Function& fn = *it->second;
        const Signature& sig = analysis_.signatures.at(&fn);
        if (fn.is_async && immediate_ != &e) {
            fail(e.pos, "E_TYPE",
                 "`" + fn.name + "` is an async function; await the call directly (`" + fn.name +
                     "(...).await`) or spawn it in a task scope, futures are not values");
        }
        require_arity(e, path, sig.params.size(), e.args.size());
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Type t = check_expected(e.args[i], scope, sig.params[i]);
            require_signature_type(sig.params[i], t, e.args[i].pos,
                               "argument " + std::to_string(i + 1) + " (`" + fn.params[i].name +
                                   "`) of `" + fn.name + "`");
        }
        info.callee = &fn;
        note_call(fn, e.pos);
        info.type = sig.result;
        return record(e, std::move(info));
    }

    // Pure text builtins. Every argument is checked in order against its
    // parameter type (the field index in i32 context), so protected data is
    // rejected with E_PHI and an early-returning argument makes the call never.
    Type check_text_call(const Expr& e, const std::string& path, const Scope& scope) {
        const Type str = simple_type(Kind::Text);
        const Type i32 = simple_type(Kind::Int32);
        ExprInfo info;
        std::vector<Type> params;
        if (path == "text::field") {
            params = {str, str, i32};
            info.builtin = Builtin::TextField;
            info.type = str;
        } else if (path == "text::field_count") {
            params = {str, str};
            info.builtin = Builtin::TextFieldCount;
            info.type = i32;
        } else if (path == "text::byte_len") {
            params = {str};
            info.builtin = Builtin::TextByteLen;
            info.type = i32;
        } else {
            params = {str, str};
            info.builtin = Builtin::TextContainsOnly;
            info.type = simple_type(Kind::Bool);
        }
        require_arity(e, path, params.size(), e.args.size());
        for (std::size_t i = 0; i < params.size(); ++i) {
            const Type t = check_expected(e.args[i], scope, params[i]);
            require_assignable(params[i], t, e.args[i].pos,
                               "argument " + std::to_string(i + 1) + " of `" + path + "`");
        }
        return record(e, std::move(info));
    }

    // `Cel::from_absolute(t)` => f64[Cel] and `DegF::from_absolute(t)` =>
    // f64[[degF]]: the only way to turn a ratio (absolute) temperature such as
    // f64[K] or f64[[degR]] into a point. The single argument must be an
    // unprotected ratio quantity of the temperature dimension; a bare f64, a
    // point, another dimension or any other type is rejected. The argument is
    // evaluated once and converted with the exact scale and offset.
    Type check_from_absolute(const Expr& e, const std::string& path, const Scope& scope) {
        require_arity(e, path, 1, e.args.size());
        const Expr& arg = e.args[0];
        const Type t = check_expr(arg, scope);
        require_value(t, arg.pos, "`" + path + "`");
        ExprInfo info;
        info.builtin = Builtin::FromAbsolute;
        info.type = number_type(parse_unit(path == "Cel::from_absolute" ? "Cel" : "[degF]", e.pos), true);
        if (t.kind == Kind::Never) return record(e, std::move(info));
        if (is_protected(t)) {
            fail(arg.pos, "E_PHI",
                 "`" + path + "` expects an unprotected ratio temperature but receives protected " +
                     type_text(t) + "; patient data must stay opaque");
        }
        if (t.kind != Kind::Number) {
            fail(arg.pos, "E_TYPE",
                 "`" + path + "` expects a ratio temperature quantity such as f64[K] but receives " +
                     type_text(t));
        }
        if (!t.quantity) {
            fail(arg.pos, "E_UNIT",
                 "`" + path + "` expects a ratio temperature quantity but receives a bare f64 without a unit; "
                 "write the value with its unit, e.g. 310.15[K]");
        }
        const UnitConversion conversion = unit_conversion(t.unit, info.type.unit, arg.pos, true);
        info.number = conversion.scale;
        info.offset = conversion.offset;
        return record(e, std::move(info));
    }

    // Atomic operations are synchronous but observable, so they are impure.
    void note_atomic_effect(Position pos, const std::string& what) {
        if (in_contract_) fail(pos, "E_TYPE", "a contract or assert predicate cannot " + what);
        task_effects_.insert(current_function_);
    }

    // `.load()` => i32 and `.store(i32)` => void; both sequentially consistent.
    Type check_atomic_method(const Expr& e, const Scope& scope) {
        const std::string& name = e.text;
        ExprInfo info;
        if (name == "load") {
            require_arity(e, ".load", 0, e.args.size() - 1);
            note_atomic_effect(e.pos, "load an AtomicI32");
            info.method = Method::AtomicLoad;
            info.type = simple_type(Kind::Int32);
        } else {
            require_arity(e, ".store", 1, e.args.size() - 1);
            const Type i32 = simple_type(Kind::Int32);
            const Type t = check_expected(e.args[1], scope, i32);
            require_assignable(i32, t, e.args[1].pos, "value stored in AtomicI32");
            note_atomic_effect(e.pos, "store an AtomicI32");
            info.method = Method::AtomicStore;
            info.type = void_type();
        }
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
        // Scope methods borrow their lexical binder directly.
        if (e.args[0].kind == Expr::Kind::Name) {
            const Type* bound = scope.find(e.args[0].text);
            if (bound != nullptr && bound->kind == Kind::TaskScope) return check_scope_method(e, scope, *bound);
        }
        const Type receiver = check_expr(e.args[0], scope);
        require_value(receiver, e.args[0].pos, "method `." + e.text + "()`");
        const std::string& name = e.text;
        if (receiver.kind == Kind::Channel && (name == "send" || name == "recv")) {
            return check_channel_method(e, scope);
        }
        if (receiver.kind == Kind::Atomic && (name == "load" || name == "store")) {
            return check_atomic_method(e, scope);
        }
        const std::vector<Type> args = check_args(e, 1, scope);
        ExprInfo info;

        if (receiver.kind == Kind::Never) return record(e, receiver);
        if (name == "clone") {
            require_arity(e, "." + name, 0, args.size());
            if (is_owned(receiver)) fail(e.pos, "E_MOVE", "cannot clone move-only " + type_text(receiver));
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

    // -- Tasks and channels ---------------------------------------------------

    // `.await`, task::scope and spawn are available only in the body of an
    // async fn, never in contract or assert predicates or destructors.
    void require_task_context(Position pos, const std::string& what) {
        if (in_contract_) {
            fail(pos, "E_TYPE", "a contract or assert predicate cannot use " + what);
        }
        const Function& fn = *current_function_;
        if (!fn.name.empty() && fn.name.front() == '~') {
            fail(pos, "E_TYPE", "a destructor cannot use " + what);
        }
        if (!fn.is_async) {
            fail(pos, "E_TYPE",
                 what + " is only available in an async function; declare `async fn " + fn.name + "`");
        }
        task_effects_.insert(current_function_);
    }

    // The operand is checked as the immediately consumed async operation.
    Type check_operand(const Expr& operand, const Scope& scope) {
        const Expr* saved = std::exchange(immediate_, &operand);
        const Type t = check_expr(operand, scope);
        immediate_ = saved;
        return t;
    }

    Type check_await(const Expr& e, const Scope& scope) {
        if (e.args.size() != 1) fail(e.pos, "E_TYPE", "malformed `.await` expression");
        require_task_context(e.pos, "`.await`");
        const Expr& operand = e.args[0];
        const Type t = check_operand(operand, scope);
        if (t.kind != Kind::Never) {
            const ExprInfo& inner = analysis_.exprs.at(&operand);
            const bool awaitable =
                (operand.kind == Expr::Kind::Call && inner.callee != nullptr && inner.callee->is_async) ||
                (operand.kind == Expr::Kind::Call && inner.builtin == Builtin::SleepUntil) ||
                (operand.kind == Expr::Kind::Method &&
                 (inner.method == Method::ChannelSend || inner.method == Method::ChannelRecv ||
                  inner.method == Method::NextJob)) ||
                operand.kind == Expr::Kind::Scope || operand.kind == Expr::Kind::Timeout;
            if (!awaitable && operand.kind == Expr::Kind::Call && inner.builtin == Builtin::ClockNow) {
                fail(e.pos, "E_TYPE",
                     "`time::now()` reads the clock immediately and returns i32; remove the `.await`");
            }
            if (!awaitable) {
                fail(e.pos, "E_TYPE",
                     "`.await` applies only to a call of an async function, a channel `.send(value)` or "
                     "`.recv()`, a scope's `.join_next()`, `time::sleep_until(deadline)`, `task::scope(...)` or "
                     "`task::timeout_at(...)`");
            }
        }
        return record(e, t);
    }

    Type check_scope(const Expr& e, const Scope& scope) {
        if (immediate_ != &e) {
            fail(e.pos, "E_TYPE",
                 "`task::scope(...)` must be awaited directly: write `task::scope(async |" + e.text +
                     "| { ... }).await`");
        }
        require_task_context(e.pos, "`task::scope`");
        if (e.args.size() != 1 || e.args[0].kind != Expr::Kind::Block) {
            fail(e.pos, "E_TYPE", "malformed `task::scope` expression");
        }
        check_scope_body(e, e.args[0], scope, "task::scope");
        return record(e, void_type());
    }

    // Checks the body of task::scope or task::timeout_at under a fresh
    // binder (type TaskScope) that shadows outer names; the body is void.
    void check_scope_body(const Expr& e, const Expr& block, const Scope& scope, const char* what) {
        const LoopTarget boundary(loop_break_, nullptr);
        Scope binder{&scope, {}};
        binder.locals.emplace(e.text, simple_type(Kind::TaskScope));
        ++scope_depth_;
        const Type body = check_expr(block, binder);
        --scope_depth_;
        if (body.kind != Kind::Void && body.kind != Kind::Never) {
            const Position at = !block.body.empty() && block.body.back().kind == Statement::Kind::Tail
                                    ? single_value(block.body.back()).pos
                                    : block.pos;
            fail(at, "E_TYPE",
                 std::string("a `") + what + "` body returns void but this produces " + type_text(body) +
                     "; end the final expression with `;`");
        }
    }

    // `task::timeout_at(deadline, async |s| { ... }).await` => bool: true when
    // the body completed, false when the deadline expired first. The deadline
    // is an absolute i32 tick checked in the caller's scope, before the binder
    // exists; its range is validated when it is evaluated.
    Type check_timeout(const Expr& e, const Scope& scope) {
        if (immediate_ != &e) {
            fail(e.pos, "E_TYPE",
                 "`task::timeout_at(...)` must be awaited directly: write `task::timeout_at(deadline, "
                 "async |" + e.text + "| { ... }).await`, which yields a bool");
        }
        require_task_context(e.pos, "`task::timeout_at`");
        if (e.args.size() != 2 || e.args[1].kind != Expr::Kind::Block) {
            fail(e.pos, "E_TYPE", "malformed `task::timeout_at` expression");
        }
        const Expr& deadline = e.args[0];
        const Type i32 = simple_type(Kind::Int32);
        const Type when = check_expected(deadline, scope, i32);
        require_assignable(i32, when, deadline.pos, "deadline of `task::timeout_at`");
        check_scope_body(e, e.args[1], scope, "task::timeout_at");
        return record(e, when.kind == Kind::Never ? when : simple_type(Kind::Bool));
    }

    Type check_channel_method(const Expr& e, const Scope& scope) {
        const std::string& name = e.text;
        if (immediate_ != &e) {
            fail(e.pos, "E_TYPE",
                 "channel `." + name + "(...)` must be awaited directly, e.g. `channel." + name +
                     (name == "send" ? "(value)" : "()") + ".await`");
        }
        ExprInfo info;
        if (name == "send") {
            require_arity(e, ".send", 1, e.args.size() - 1);
            const Type i32 = simple_type(Kind::Int32);
            const Type t = check_expected(e.args[1], scope, i32);
            require_assignable(i32, t, e.args[1].pos, "value sent on Channel<i32>");
            info.method = Method::ChannelSend;
            info.type = void_type();
        } else {
            require_arity(e, ".recv", 0, e.args.size() - 1);
            info.method = Method::ChannelRecv;
            info.type = simple_type(Kind::Int32);
        }
        task_effects_.insert(current_function_);
        return record(e, std::move(info));
    }

    Type check_scope_method(const Expr& e, const Scope& scope, const Type& binder) {
        const std::string& scope_name = e.args[0].text;
        record(e.args[0], binder);
        if (e.text == "join_next") {
            require_task_context(e.pos, "`.join_next()`");
            require_arity(e, ".join_next", 0, e.args.size() - 1);
            if (immediate_ != &e)
                fail(e.pos, "E_TYPE", "collect a CPU job with `" + scope_name + ".join_next().await`");
            ExprInfo info;
            info.method = Method::NextJob;
            info.type = simple_type(Kind::Int32);
            return record(e, std::move(info));
        }
        const bool job = e.text == "spawn_parallel";
        if (e.text != "spawn" && !job) {
            fail(e.pos, "E_TYPE",
                 "task scope `" + scope_name + "` has no method `." + e.text +
                     "()`; use `.spawn(...)`, `.spawn_parallel(...)` or `.join_next().await`");
        }
        require_task_context(e.pos, "`." + e.text + "(...)`");
        if (job && e.args.size() > 3)
            fail(e.pos, "E_TYPE", "`.spawn_parallel` accepts a CPU job and one optional task::Priority");
        if (!job || e.args.size() != 3) require_arity(e, "." + e.text, 1, e.args.size() - 1);
        const Expr& task = e.args[1];
        if (task.kind != Expr::Kind::Call) {
            if (job) fail(task.pos, "E_TYPE", "a CPU job needs a direct call of a synchronous function returning i32");
            fail(task.pos, "E_TYPE",
                 "`.spawn` needs a direct call of an async function returning void, e.g. `" + scope_name +
                     ".spawn(worker(channel))`");
        }
        check_operand(task, scope);
        const ExprInfo& inner = analysis_.exprs.at(&task);
        if (job) {
            if (!inner.callee || inner.callee->is_async || inner.type.kind != Kind::Int32)
                fail(task.pos, "E_TYPE", "a CPU job needs a synchronous Salus function returning i32");
            restricted_calls_.push_back({task.pos, inner.callee, "CPU job submission"});
        } else if (inner.callee == nullptr || !inner.callee->is_async) {
            fail(task.pos, "E_TYPE",
                 "`.spawn` needs a call of an async function; `" + compact(task.text) + "` is not async");
        }
        const Signature& sig = analysis_.signatures.at(inner.callee);
        if (!job && sig.result.kind != Kind::Void) {
            fail(task.pos, "E_TYPE",
                 "a spawned task must return void, but `" + inner.callee->name + "` returns " +
                     type_text(sig.result) + "; await it directly instead");
        }
        // Owned structs and arrays of owned elements, however they are reached.
        for (std::size_t i = 0; i < task.args.size() && i < sig.params.size(); ++i) {
            const Kind leaf = leaf_type(sig.params[i]).kind;
            if (job && inner.callee->params[i].type.name.find('&') != std::string::npos)
                fail(task.args[i].pos, "E_TYPE", "a CPU job requires a value parameter; use str instead of &str");
            if (job && (leaf == Kind::Channel || leaf == Kind::Atomic))
                fail(task.args[i].pos, "E_TYPE", "a CPU job cannot capture a shared " + type_text(sig.params[i]));
            if (is_owned(sig.params[i])) {
                fail(task.args[i].pos, "E_MOVE",
                     "cannot pass move-only " + type_text(sig.params[i]) +
                         (job ? " to a CPU job in the reference executor" :
                                " to a spawned task; spawned tasks receive copies only"));
            }
        }
        ExprInfo info;
        if (job && e.args.size() == 3) {
            const auto priority = simple_type(Kind::JobPriority);
            const Expr& arg = e.args[2];
            require_assignable(priority, check_expected(arg, scope, priority), arg.pos, "CPU job priority");
        }
        info.method = job ? Method::SpawnJob : Method::Spawn;
        info.type = void_type();
        return record(e, std::move(info));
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
        // A point on an affine scale has no additive inverse: -(10[Cel]) as a
        // computed value is not -10 °C of anything. Only a negative absolute
        // literal such as -40[Cel] is written with a minus; `+` is the identity.
        if (negate && is_point_quantity(t) && operand.kind != Expr::Kind::Number) {
            fail(e.pos, "E_UNIT",
                 "unary `-` cannot negate a computed " + type_text(t) +
                     " temperature point; write a negative point as a literal (e.g. -40[Cel]), "
                     "or subtract points to get a " + type_text(number_type(difference_unit(t.unit), true)) +
                     " difference and negate that");
        }
        return record(e, t);
    }

    Type check_assign(const Expr& e, const Scope& scope) {
        const Expr& target = e.args.front();
        if (target.kind != Expr::Kind::Name || target.text.find("::") != std::string::npos)
            fail(target.pos, "E_TYPE", "assignment requires a named local declared with `var`");
        const Type expected = check_expr(target, scope);
        const auto* binding = scope.find(target.text);
        if (!binding->is_mutable)
            fail(target.pos, "E_TYPE", "cannot assign to immutable binding `" + target.text + "`; declare it with `var`");
        if (in_contract_ && predicate_outer_->find(target.text) == binding)
            fail(target.pos, "E_TYPE", "a contract or assert predicate cannot assign to an enclosing binding");
        const Type actual = e.text == "=" ? check_expected(e.args[1], scope, expected) :
            check_binary(e, scope, expected.kind == Kind::Int32, e.text.substr(0, 1));
        const std::string label = "assignment to `" + target.text + "`";
        require_signature_type(expected, actual, e.pos, label);
        if (actual.kind == Kind::Number && actual.quantity && !expected.quantity)
            fail(e.pos, "E_UNIT", label + " would erase a dimensionless unit; declare the binding as f64[1]");
        return record(e, actual.kind == Kind::Never ? actual : void_type());
    }

    Type check_binary(const Expr& e, const Scope& scope, bool want_i32, const std::string& op) {
        if (e.args.size() != 2) {
            fail(e.pos, "E_TYPE", "malformed binary expression");
        }
        const Expr& lhs = e.args[0];
        const Expr& rhs = e.args[1];
        if (is_short_circuit(op)) {
            const Type boolean = simple_type(Kind::Bool);
            const Type left = check_expr(lhs, scope);
            require_assignable(boolean, left, lhs.pos, "left operand of `" + op + "`");
            const Type right = check_expr(rhs, scope);
            require_assignable(boolean, right, rhs.pos, "right operand of `" + op + "`");
            // A diverging right operand still leaves the short-circuit path.
            return record(e, left.kind == Kind::Never ? left : boolean);
        }
        const bool comparison = is_comparison(op);
        const bool integer_context = want_i32 && !comparison;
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
                !(equality && (left.kind == Kind::Bool || left.kind == Kind::Text || left.kind == Kind::JobPriority))) {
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

        if ((op == "+" || op == "-") && (is_point_quantity(left) || is_point_quantity(right))) {
            return record(e, check_point_arithmetic(e, op, left, right));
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

    // Arithmetic involving a temperature point (affine unit: Cel or [degF]).
    // Both operands are numbers and at least one is a point. Allowed are only
    //   P - P => native interval of P (Cel => K, [degF] => [degR])
    //   P + D, D + P, P - D => P, where D is exactly P's native interval.
    // Other point sums and differences are rejected. Values are
    // combined with the ordinary f64 `+`/`-`, since both sides are on P's scale.
    static Type check_point_arithmetic(const Expr& e, const std::string& op, const Type& left,
                                       const Type& right) {
        const Type& point = is_point_quantity(left) ? left : right;
        const Type interval = number_type(difference_unit(point.unit), true);
        const std::string pair = type_text(left) + " and " + type_text(right);
        const bool left_point = is_point_quantity(left);
        const bool right_point = is_point_quantity(right);
        if (left_point && right_point) {
            if (!(left.unit == right.unit)) {
                fail(e.pos, "E_UNIT",
                     "cannot " + std::string(op == "+" ? "add " : "subtract ") + pair +
                         ": the temperature points are on different scales and Salus never converts "
                         "implicitly; convert one explicitly with `as " + type_text(left) + "`");
            }
            if (op == "+") {
                fail(e.pos, "E_UNIT",
                     "cannot add two " + type_text(left) +
                         " temperature points; subtract them to get a " + type_text(interval) +
                         " difference, or add a " + type_text(interval) + " difference to one point");
            }
            return interval; // P - P
        }
        if (right_point && op == "-") {
            fail(e.pos, "E_UNIT",
                 "cannot subtract temperature point " + type_text(right) + " from " + type_text(left) +
                     "; only `point - point` and `point - " + type_text(interval) + "` are defined");
        }
        const Type& other = left_point ? right : left;
        if (!(other.unit == interval.unit) || !other.quantity) {
            std::string advice;
            if (!other.quantity) {
                advice = "a bare f64 carries no unit; write the difference with its unit, e.g. 1.0[" +
                         unit_text(interval.unit) + "]";
            } else {
                try {
                    static_cast<void>(unit_conversion(other.unit, interval.unit, e.pos));
                    advice = "a " + type_text(point) + " point only moves by its native " + type_text(interval) +
                             " difference; convert the difference explicitly with `as " + type_text(interval) +
                             "`";
                } catch (const Diagnostic& d) {
                    advice = d.message;
                }
            }
            fail(e.pos, "E_UNIT",
                 std::string("cannot ") + (op == "+" ? "add " : "subtract ") + pair + "; " + advice);
        }
        return point; // P + D, D + P, P - D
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
        if (e.kind == Expr::Kind::Repeat && length > 1 && is_owned(element)) {
            fail(e.pos, "E_MOVE", "array repetition would copy move-only " + type_text(element));
        }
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
        const Type target = parse_type(e.text, e.pos, analysis_.structures);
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
        if (source.kind == Kind::JobPriority || target.kind == Kind::JobPriority) {
            require_assignable(target, source, e.pos, "job priority cast");
            return record(e, std::move(info));
        }
        if ((source.kind == Kind::Atomic) != (target.kind == Kind::Atomic)) {
            fail(e.pos, "E_TYPE",
                 "cannot cast " + type_text(source) + " to " + type_text(target) +
                     "; AtomicI32 is opaque, use `AtomicI32::new(value)` and `.load()`");
        }

        if (source.kind == Kind::Range || target.kind == Kind::Range ||
            source.kind == Kind::Array || target.kind == Kind::Array ||
            source.kind == Kind::Struct || target.kind == Kind::Struct) {
            require_assignable(target, source, e.pos, "aggregate cast");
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
            // A temperature point (Cel, [degF]) converts to another scale with
            // an exact scale and offset. A ratio quantity never becomes a point
            // through `as`, even when the dimensions agree: that needs the
            // explicit Cel::from_absolute / DegF::from_absolute constructor.
            if (source.quantity && !(source.unit == target.unit)) {
                const UnitConversion conversion = unit_conversion(source.unit, target.unit, e.pos);
                info.number = conversion.scale;
                info.offset = conversion.offset;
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
    const Scope* predicate_outer_ = nullptr; // Bindings a running predicate may only observe.
    bool* loop_break_ = nullptr;     // Set when a break targets the current loop.
    Callers callers_;
    std::unordered_set<const Function*> writes_output_;
    std::unordered_set<const Function*> reads_input_; // Functions that call io::read_line directly.
    std::unordered_set<const Function*> task_effects_; // Observable operations on tasks, channels, atomics or the clock.
    struct RestrictedCall { Position pos; const Function* callee; const char* context; };
    std::vector<RestrictedCall> restricted_calls_;
    const Expr* immediate_ = nullptr; // Operand being consumed by `.await` or `.spawn(...)`.
    int scope_depth_ = 0;             // Enclosing task::scope bodies of the current function.
    Analysis& analysis_;
    bool in_cell_ = false;
    Unit mm_;
};

// ---------------------------------------------------------------------------
// Interpreter
// ---------------------------------------------------------------------------

struct Object;

struct Value {
    double number = 0.0;
    std::int32_t integer = 0; // i32 values; never routed through double.
    I32Range range{};
    bool boolean = false;
    std::string text; // Plain text, or the (never displayed) contents of protected data.
    std::array<double, 3> xyz{};
    // Elements of an array without owned elements, shared and immutable so
    // copies are shallow. A repeat `[v; N]` stores the single value v; its
    // logical length is in its type.
    std::shared_ptr<const std::vector<Value>> items;
    // A struct or an array of owned elements. Exactly the owned values carry an
    // object. Ownership is explicit (Object::owner); the shared pointer only
    // keeps storage alive for borrows and stale registrations and never drops.
    std::shared_ptr<Object> object;
    // Copyable task handles; shared so every holder keeps the target alive.
    std::shared_ptr<coop::Channel> channel;
    std::shared_ptr<coop::Group> group;
    std::shared_ptr<coop::AtomicI32> atomic; // Copies and clones share the cell.
};

struct Object {
    const StructInfo* structure = nullptr; // Null for an array of owned elements.
    std::vector<Value> slots;              // Fields in declaration order, or elements.
    std::uint64_t owner = 0;               // Token of the single current owner.
    std::uint64_t children = 0;            // Owner token of the objects held in slots.
    bool released = false;
};

// One ownership registration. It is stale once the object has a new owner.
struct Owned {
    std::shared_ptr<Object> object;
    std::uint64_t token = 0;
    bool live() const { return object && object->owner == token && !object->released; }
};

using coop::Halt;

// One audit event per line: backslashes and every control byte are escaped.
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
    case Kind::Range:
        return value.range.text();
    case Kind::Bool:
        return value.boolean ? "true" : "false";
    case Kind::Text:
        return value.text;
    case Kind::Point:
        return format_point(type_text(type), value.xyz);
    case Kind::Affine:
        return "Affine<" + frame_name(type.frame) + "," + frame_name(type.target) + ">::flip_xy";
    default:
        // Unreachable for checked programs; never reveal protected contents.
        return "<redacted>";
    }
}

std::string console_value(const Value& value, const Type& type) {
    switch (type.kind) {
    case Kind::Number: case Kind::Int32: case Kind::Range: case Kind::Bool: case Kind::Point: case Kind::Affine:
        return display(value, type);
    case Kind::Void: return {};
    case Kind::JobPriority: return "task::Priority::" + std::string(job_priority_names.at(value.integer));
    case Kind::Text: case Kind::Phi: case Kind::PatientId: return "<masked>";
    default: return "<" + type_text(type) + ">"; // Opaque composites and handles.
    }
}

// Each spawned task owns an interpreter. Only the scheduler, streams and
// console output policy are shared. Spawn checks that all arguments are Copy.
class Interpreter {
public:
    struct Local {
        Local(Value initial, std::size_t registration = 0)
            : value(std::move(initial)), owner_slot(registration) {}
        Value value;
        std::size_t owner_slot; // An owned var keeps its fixed registration in lexical drop order.
    };
    using Env = Bindings<Local, true>;
    Interpreter(const Analysis& analysis, std::istream& in, std::ostream& out, std::ostream& audit,
                coop::Scheduler& scheduler, bool mask_output = false)
        : analysis_(analysis), in_(in), out_(out), audit_(audit), scheduler_(scheduler), mask_output_(mask_output) {}

    static coop::Routine<int> task(const Analysis& analysis, std::istream& in, std::ostream& out, std::ostream& audit,
                                   coop::Scheduler& scheduler, const Function& fn,
                                   std::vector<Value> args, Position pos, bool mask_output = false) {
        Interpreter interpreter(analysis, in, out, audit, scheduler, mask_output);
        const Value result = co_await interpreter.call(fn, std::move(args), pos);
        interpreter.drain(0);
        // i32 results are returned as is; void (spawned children included) yields zero.
        co_return result.integer;
    }

    coop::Routine<int> run_cell(const Statement& st, Env& env, std::string& result) {
        try {
            const std::size_t mark = owned_.size();
            const Expr& e = st.values.front();
            if (st.kind == Statement::Kind::LetElse) {
                co_await pattern_let(st, env, mark);
            } else {
                Value v = co_await eval(e, env);
                if (st.kind == Statement::Kind::Let) bind(st, env, mark, std::move(v));
                else {
                    if (st.kind == Statement::Kind::Tail) result = console_value(v, info(e).type);
                    drain(mark);
                }
            }
        } catch (const Diagnostic& d) {
            unwind_scope(d, 0);
            throw;
        }
        co_return 0;
    }

    coop::Routine<int> close_cell_scope() { drain(0); co_return 0; }
    bool has_registrations() const { return !owned_.empty(); }
    void abandon_after_panic() { owned_.clear(); }

private:
    // The owned part of the value is held in returns_ while the exception travels.
    struct FunctionReturn { Value value; };
    enum class LoopJump { Break, Continue };

    const ExprInfo& info(const Expr& e) const { return analysis_.exprs.at(&e); }

    static double finite(double value, Position pos, const std::string& what) {
        if (!std::isfinite(value)) {
            fail(pos, "E_RUNTIME", "numeric overflow: " + what + " is not a finite f64");
        }
        return value;
    }

    // -- Ownership ------------------------------------------------------------
    //
    // owned_ is a stack of registrations, oldest first. Every lexical region
    // (function frame, block, statement) owns the registrations above the mark
    // taken when it started and drains them newest first when it ends. Owned
    // values produced by an expression are registered as temporaries; a
    // consumer (let, call, return, array, struct field) takes ownership by
    // giving the object a new owner token, which leaves the old registration
    // stale. Objects stored inside another object are owned by it.

    struct ScopedCount {
        int& count;
        explicit ScopedCount(int& c) : count(c) { ++count; }
        ~ScopedCount() { --count; }
        ScopedCount(const ScopedCount&) = delete;
        ScopedCount& operator=(const ScopedCount&) = delete;
    };

    static Halt double_panic(const Diagnostic& secondary) {
        return Halt{Diagnostic{secondary.pos, "E_RUNTIME",
                               "double panic while unwinding: " + secondary.message}};
    }

    std::uint64_t claim(Object& object) {
        object.owner = next_token_++;
        return object.owner;
    }

    // Registers an owned value as the newest temporary of the current region.
    void adopt(const Value& v) {
        if (v.object) owned_.push_back(Owned{v.object, claim(*v.object)});
    }

    // Registers an owned value at `mark`, below the registrations above it, so
    // it survives draining those. Only used when no inner region is active.
    void adopt_at(std::size_t mark, const Value& v) {
        if (v.object) {
            owned_.insert(owned_.begin() + static_cast<std::ptrdiff_t>(mark),
                          Owned{v.object, claim(*v.object)});
        }
    }

    // Creates a struct or owned array that takes ownership of its slots.
    Value own(const StructInfo* structure, std::vector<Value> slots) {
        auto object = std::make_shared<Object>();
        object->structure = structure;
        object->children = next_token_++;
        for (const Value& slot : slots) {
            if (slot.object) slot.object->owner = object->children;
        }
        object->slots = std::move(slots);
        Value v;
        v.object = std::move(object);
        adopt(v);
        return v;
    }

    // Runs each cleanup step once, in order. The first panic outside an
    // existing panic becomes primary: the remaining steps then unwind, and the
    // panic propagates. A panic during unwinding halts everything.
    template<class Step>
    void cleanup(std::size_t count, Step&& step) {
        std::optional<Diagnostic> primary;
        std::optional<ScopedCount> unwinding;
        for (std::size_t i = 0; i < count; ++i) {
            try {
                step(i);
            } catch (const Diagnostic& d) {
                if (unwinding_ > 0) throw double_panic(d);
                primary = d;
                unwinding.emplace(unwinding_);
            }
        }
        if (primary) {
            unwinding.reset();
            throw *primary;
        }
    }

    // A struct runs its destructor with a borrowed self, then releases its
    // owned fields in reverse declaration order; arrays release in reverse.
    void release(Owned entry) {
        if (!entry.live()) return;
        Object& object = *entry.object;
        object.released = true;
        object.owner = 0;
        const Function* destructor = nullptr;
        if (object.structure && object.structure->decl->destructor) {
            destructor = &*object.structure->decl->destructor;
        }
        const std::size_t n = object.slots.size();
        cleanup(n + 1, [&](std::size_t i) {
            if (i == 0) {
                if (destructor) destroy(*destructor, entry.object);
                return;
            }
            const std::shared_ptr<Object> child = object.slots[n - i].object;
            if (child) release(Owned{child, object.children});
        });
    }

    void release_all(std::vector<Owned> region) {
        cleanup(region.size(), [&](std::size_t i) { release(region[region.size() - 1 - i]); });
    }

    void unwind_all(std::vector<Owned> region) {
        ScopedCount unwinding(unwinding_);
        release_all(std::move(region));
    }

    std::vector<Owned> take_from(std::size_t mark) {
        if (mark >= owned_.size()) return {};
        std::vector<Owned> region(
            std::make_move_iterator(owned_.begin() + static_cast<std::ptrdiff_t>(mark)),
            std::make_move_iterator(owned_.end()));
        owned_.resize(mark);
        return region;
    }

    // Normal end of a region.
    void drain(std::size_t mark) { release_all(take_from(mark)); }

    // Called from a handler for a panic leaving the region that starts at `mark`.
    void unwind_scope(const Diagnostic& d, std::size_t mark) {
        if (unwinding_ > 0) throw double_panic(d);
        unwind_all(take_from(mark));
    }

    // -- Calls ----------------------------------------------------------------

    struct Depth {
        int& depth;
        Depth(int& d, const Function& fn, Position pos, int limit) : depth(d) {
            if (depth >= limit) {
                fail(pos, "E_RUNTIME",
                     "recursion limit of " + std::to_string(limit) +
                         " nested calls exceeded in `" + fn.name + "`");
            }
            ++depth;
        }
        ~Depth() { --depth; }
        Depth(const Depth&) = delete;
        Depth& operator=(const Depth&) = delete;
    };

    // The callee takes ownership of every owned argument.
    coop::Routine<Value> call(const Function& fn, std::vector<Value> args, Position pos) {
        const Depth depth(depth_, fn, pos, cleanup_calls_ ? call_limit + cleanup_call_reserve : call_limit);
        const std::size_t frame = owned_.size();
        Env env;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            adopt(args[i]);
            env.locals.emplace(fn.params[i].name, std::move(args[i]));
        }
        co_return co_await invoke(fn, env, frame);
    }

    // Runs a destructor on a borrowed self.
    void destroy(const Function& destructor, const std::shared_ptr<Object>& self) {
        const ScopedCount cleanup_call(cleanup_calls_);
        const Depth depth(depth_, destructor, destructor.pos, call_limit + cleanup_call_reserve);
        const std::size_t frame = owned_.size();
        Env env;
        Value borrowed;
        borrowed.object = self;
        env.locals.emplace("self", std::move(borrowed));
        // Destructors are statically synchronous: they never suspend.
        invoke(destructor, env, frame).sync();
    }

    // The result is protected below the parameters across body cleanup and
    // postconditions, and is handed to the caller as a temporary only on success.
    coop::Routine<Value> invoke(const Function& fn, Env& env, std::size_t frame) {
        returns_.emplace_back();
        struct Pop {
            std::vector<Owned>& returns;
            ~Pop() { returns.pop_back(); }
        } pop{returns_};
        try {
            for (const Contract& clause : fn.contracts) {
                if (clause.kind == Contract::Kind::Pre && !condition(clause.predicate, env)) {
                    fail(clause.pos, "E_RUNTIME", "precondition failed in `" + fn.name + "`");
                }
            }
            Value result;
            try {
                Env body{&env, {}};
                result = co_await eval_block(fn.body, body);
                adopt_at(frame, result);
            } catch (FunctionReturn& returned) {
                result = std::move(returned.value);
                const Owned pending = std::exchange(returns_.back(), Owned{});
                if (result.object) {
                    owned_.insert(owned_.begin() + static_cast<std::ptrdiff_t>(frame), pending);
                }
            }
            for (const Contract& clause : fn.contracts) {
                if (clause.kind != Contract::Kind::Post) continue;
                Env predicate_scope{&env, {}};
                // The binder borrows the protected result.
                if (!clause.binding.empty()) predicate_scope.locals.emplace(clause.binding, result);
                if (!condition(clause.predicate, predicate_scope)) {
                    fail(clause.pos, "E_RUNTIME", "postcondition failed in `" + fn.name + "`");
                }
            }
            drain(frame + (result.object ? 1 : 0));
            co_return result;
        } catch (const coop::Cancelled&) {
            drain(frame); // Cancellation drops parameters without starting a panic.
            throw;
        } catch (const Diagnostic& d) {
            const Owned pending = std::exchange(returns_.back(), Owned{});
            unwind_scope(d, frame);
            if (pending.object) unwind_all({pending});
            throw;
        }
    }

    // A contract predicate is evaluated like a statement of its own.
    // Contract predicates are statically synchronous: they never suspend.
    bool condition(const Expr& predicate, Env& env) {
        const std::size_t temps = owned_.size();
        const bool holds = eval(predicate, env).sync().boolean;
        drain(temps);
        return holds;
    }

    void bind(const Statement& st, Env& env, std::size_t mark, Value v) {
        adopt_at(mark, v);
        drain(mark + (v.object ? 1 : 0));
        env.locals.emplace(st.name, Local(std::move(v), mark));
    }

    // Statement temporaries drain at the end of each statement, tail
    // temporaries before the block's locals, and the locals newest first.
    coop::Routine<Value> eval_block(const std::vector<Statement>& statements, Env& env) {
        const std::size_t mark = owned_.size();
        try {
            Value result;
            for (const Statement& st : statements) {
                const std::size_t temps = owned_.size();
                switch (st.kind) {
                case Statement::Kind::Let: {
                    Value v = co_await eval(st.values.front(), env);
                    bind(st, env, temps, std::move(v));
                    break;
                }
                case Statement::Kind::LetElse:
                    co_await pattern_let(st, env, temps);
                    break;
                case Statement::Kind::Expression: {
                    co_await eval(st.values.front(), env);
                    drain(temps);
                    break;
                }
                case Statement::Kind::Return: {
                    Value v;
                    if (!st.values.empty()) v = co_await eval(st.values.front(), env);
                    if (v.object) returns_.back() = Owned{v.object, claim(*v.object)};
                    throw FunctionReturn{std::move(v)};
                }
                case Statement::Kind::Tail:
                    result = co_await eval(st.values.front(), env);
                    break;
                }
            }
            adopt_at(mark, result);
            drain(mark + (result.object ? 1 : 0));
            co_return result;
        } catch (FunctionReturn&) {
            drain(mark);
            throw;
        } catch (LoopJump) {
            drain(mark);
            throw;
        } catch (const coop::Cancelled&) {
            drain(mark);
            throw;
        } catch (const Diagnostic& d) {
            unwind_scope(d, mark);
            throw;
        }
    }

    // Evaluates a receiver without taking ownership: bindings, fields and
    // elements are borrowed in place; other expressions yield temporaries.
    coop::Routine<Value> borrow(const Expr& e, Env& env) {
        if (info(e).variant) co_return co_await eval(e, env);
        switch (e.kind) {
        case Expr::Kind::Name:
            if (const Local* local = env.find(e.text)) {
                Value copy = local->value;
                co_return copy;
            }
            fail(e.pos, "E_RUNTIME", "no value for checked binding `" + e.text + "`");
        case Expr::Kind::Field: {
            const Value receiver = co_await borrow(e.args[0], env);
            Value slot = receiver.object->slots.at(info(e).field_index);
            co_return slot;
        }
        case Expr::Kind::Index: {
            co_return co_await eval_index(e, env);
        }
        default: {
            co_return co_await eval(e, env);
        }
        }
        co_return Value{};
    }

    coop::Routine<Value> construct(const Expr& e, const ExprInfo& meta, Env& env) {
        std::vector<Value> values;
        for (const Expr& arg : e.args) {
            Value value = co_await eval(arg, env); // Partial construction retains source evaluation order.
            values.push_back(std::move(value));
        }
        const auto* structure = meta.type.structure;
        const std::size_t header = meta.variant ? 1 : 0;
        std::vector<Value> slots(header + values.size());
        if (meta.variant) slots.front().integer = meta.variant->tag;
        for (std::size_t i = 0; i < values.size(); ++i)
            slots.at(header + meta.field_indices.at(i)) = std::move(values[i]);
        co_return own(structure, std::move(slots));
    }

    const Pattern* selected(const std::vector<Pattern>& patterns, const Value& subject) const {
        for (const Pattern& p : patterns) {
            switch (p.kind) {
            case Pattern::Kind::Wildcard: case Pattern::Kind::Binding: return &p;
            case Pattern::Kind::String:
                if (subject.text == p.literal) return &p;
                break;
            case Pattern::Kind::Variant:
                if (subject.object->slots.front().integer == analysis_.patterns.at(&p).variant->tag) return &p;
                break;
            case Pattern::Kind::Boolean: case Pattern::Kind::Integer: case Pattern::Kind::JobPriority: {
                const auto tag = p.kind == Pattern::Kind::Boolean ? subject.boolean : subject.integer;
                if (p.lo <= tag && tag <= p.hi) return &p;
                break;
            }
            }
        }
        return nullptr;
    }

    // Keep projected owners below the initializer's temporaries. Guards only borrow.
    std::size_t project(const Pattern& pattern, Value& subject, Env& env, std::size_t keep, bool borrow) {
        const auto entry = analysis_.patterns.find(&pattern);
        if (entry == analysis_.patterns.end()) return keep;
        for (const auto& b : entry->second.bindings) {
            auto& field = entry->second.variant ? subject.object->slots.at(1 + b.index) : subject;
            env.locals.emplace(b.name, Local(field, keep));
            if (!borrow && field.object) {
                adopt_at(keep++, field);
                field = Value{};
            }
        }
        return keep;
    }

    coop::Routine<Value> pattern_let(const Statement& st, Env& env, std::size_t mark) {
        Value subject = co_await eval(st.values.front(), env);
        if (const Pattern* p = selected(st.patterns, subject)) {
            drain(project(*p, subject, env, mark, false));
        } else {
            drain(mark); // Release the unmatched value before entering the failure block.
            co_await eval(st.values.at(1), env);
            throw std::logic_error("checked let-else failure block returned");
        }
        co_return Value{};
    }

    coop::Routine<Value> eval_while(const Expr& e, Env& env) {
        const std::size_t mark = owned_.size();
        for (;;) {
            try {
                Value subject = co_await eval(e.args.front(), env);
                Env local{&env, {}};
                if (e.kind == Expr::Kind::WhileLet) {
                    const Pattern* p = selected(e.arms.front().patterns, subject);
                    if (!p) { drain(mark); break; }
                    drain(project(*p, subject, local, mark, false));
                } else {
                    drain(mark);
                    if (!subject.boolean) break;
                }
                co_await eval(e.args.back(), local);
            } catch (LoopJump jump) {
                drain(mark);
                if (jump == LoopJump::Break) break;
                continue;
            }
            drain(mark);
        }
        co_return Value{};
    }

    coop::Routine<Value> eval_for(const Expr& e, Env& env) {
        const std::size_t base = owned_.size();
        const Expr& iterable = e.args.front();
        Value sequence = co_await eval(iterable, env);
        adopt_at(base, sequence);
        const std::size_t iteration = base + (sequence.object ? 1 : 0);
        drain(iteration);
        const auto& patterns = e.arms.front().patterns;
        const Type& type = info(iterable).type;
        const bool range = type.kind == Kind::Range;
        const std::int64_t past = range ? sequence.range.past : type.length;
        for (std::int64_t i = range ? sequence.range.first : 0; i < past; ++i) {
            Value item;
            if (range) {
                item.integer = static_cast<std::int32_t>(i);
            } else if (sequence.object) {
                item = std::exchange(sequence.object->slots.at(i), Value{});
                adopt(item); // Also owns discarded fields until pattern projection completes.
            } else {
                item = sequence.items->at(sequence.items->size() == 1 ? 0 : i);
            }
            Env local{&env, {}};
            const Pattern* pattern = selected(patterns, item);
            if (!pattern) throw std::logic_error("checked for pattern did not match");
            drain(project(*pattern, item, local, iteration, false));
            try {
                co_await eval(e.args.back(), local);
            } catch (LoopJump jump) {
                drain(iteration);
                if (jump == LoopJump::Break) break;
                continue;
            }
            drain(iteration);
        }
        drain(base);
        co_return Value{};
    }

    coop::Routine<Value> eval_match(const Expr& e, Env& env) {
        const std::size_t head = owned_.size();
        Value subject = co_await eval(e.args.front(), env);
        const bool conditional = e.kind == Expr::Kind::IfLet;
        for (const MatchArm& arm : e.arms) {
            const Pattern* p = selected(arm.patterns, subject);
            if (!p) continue;
            if (conditional && &arm == &e.arms.back()) drain(head);
            Env local{&env, {}};
            if (arm.guard) {
                project(*p, subject, local, owned_.size(), true);
                const Value guard = co_await eval(e.args[*arm.guard], local);
                if (!guard.boolean) continue;
            }
            const std::size_t mark = conditional ? head : owned_.size();
            project(*p, subject, local, owned_.size(), false);
            Value result = co_await eval(e.args[arm.value], local);
            // Keep existing match-arm temporary lifetimes for arms without bindings.
            const auto info = analysis_.patterns.find(p);
            if (conditional || (info != analysis_.patterns.end() && !info->second.bindings.empty())) {
                adopt_at(mark, result);
                drain(mark + (result.object ? 1 : 0));
            }
            co_return result;
        }
        throw std::logic_error("checked exhaustive match has no matching arm");
    }

    coop::Routine<Value> eval(const Expr& e, Env& env) {
        const ExprInfo& meta = info(e);
        if (meta.variant) co_return co_await construct(e, meta, env);
        if (meta.i32_literal) {
            Value v;
            v.integer = *meta.i32_literal;
            co_return v;
        }
        switch (e.kind) {
        case Expr::Kind::Boolean: {
            Value v;
            v.boolean = e.text == "true";
            co_return v;
        }
        case Expr::Kind::If: {
            const Value test = co_await eval(e.args[0], env);
            if (test.boolean) {
                co_return co_await eval(e.args[1], env);
            }
            if (e.args.size() == 3) {
                co_return co_await eval(e.args[2], env);
            }
            co_return Value{};
        }
        case Expr::Kind::Match: case Expr::Kind::IfLet: co_return co_await eval_match(e, env);
        case Expr::Kind::While: case Expr::Kind::WhileLet: co_return co_await eval_while(e, env);
        case Expr::Kind::For: co_return co_await eval_for(e, env);
        case Expr::Kind::Range: {
            const Value first = co_await eval(e.args[0], env);
            const Value end = co_await eval(e.args[1], env);
            Value result;
            result.range = I32Range::bounded(first.integer, end.integer, is_inclusive_range(e.text));
            co_return result;
        }
        case Expr::Kind::Break: throw LoopJump::Break;
        case Expr::Kind::Continue: throw LoopJump::Continue;
        case Expr::Kind::Block: {
            Env local{&env, {}};
            co_return co_await eval_block(e.body, local);
        }
        case Expr::Kind::Number: {
            Value v;
            v.number = finite(meta.number, e.pos, "the numeric literal");
            co_return v;
        }
        case Expr::Kind::String: {
            Value v;
            v.text = e.text;
            co_return v;
        }
        case Expr::Kind::Name: {
            Value v = co_await borrow(e, env);
            adopt(v); // An owned value moves out of its binding.
            co_return v;
        }
        case Expr::Kind::Field: {
            const Value receiver = co_await borrow(e.args[0], env);
            Value& slot = receiver.object->slots.at(meta.field_index);
            if (!slot.object) {
                Value copy = slot;
                co_return copy;
            }
            // Moving an owned field out of a plain struct clears its slot.
            Value moved = std::exchange(slot, Value{});
            adopt(moved);
            co_return moved;
        }
        case Expr::Kind::Await: {
            // A checked async call or method runs on the ordinary evaluation
            // path; awaiting it just delegates and resumes with its result.
            co_return co_await eval(e.args.at(0), env);
        }
        case Expr::Kind::Scope:
        case Expr::Kind::Timeout: {
            co_return co_await eval_scope(e, env);
        }
        case Expr::Kind::Construct: co_return co_await construct(e, meta, env);
        case Expr::Kind::Format: {
            Value v;
            for (const Expr& part : e.args) {
                if (part.kind == Expr::Kind::String) {
                    v.text += part.text;
                } else {
                    const Value shown = co_await eval(part, env);
                    v.text += display(shown, info(part).type);
                }
            }
            co_return v;
        }
        case Expr::Kind::Call: {
            co_return co_await eval_call(e, meta, env);
        }
        case Expr::Kind::Method: {
            co_return co_await eval_method(e, meta, env);
        }
        case Expr::Kind::Unary: {
            Value v = co_await eval(e.args[0], env);
            if (e.text == "!") {
                v.boolean = !v.boolean;
            } else if (e.text == "-") {
                if (meta.type.kind == Kind::Int32) {
                    v.integer = eval_i32('-', 0, v.integer, e.pos);
                } else {
                    v.number = -v.number;
                }
            }
            co_return v;
        }
        case Expr::Kind::Binary:
            co_return co_await eval_binary(e, env, e.text, meta.type.kind);
        case Expr::Kind::Assign: {
            const Expr& target = e.args.front();
            Value next;
            if (e.text == "=") next = co_await eval(e.args[1], env);
            else next = co_await eval_binary(e, env, e.text.substr(0, 1), info(target).type.kind);
            Local& local = *env.find(target.text);
            if (next.object) {
                // Keep the RHS registered as a temporary until the old destructor succeeds.
                // A self-move has already invalidated the old registration.
                release(std::exchange(owned_.at(local.owner_slot), Owned{}));
                owned_.at(local.owner_slot) = Owned{next.object, claim(*next.object)};
            }
            local.value = std::move(next);
            co_return Value{};
        }
        case Expr::Kind::Cast: {
            Value v = co_await eval(e.args[0], env);
            if (info(e.args[0]).type.kind == Kind::Int32) {
                if (meta.type.kind == Kind::Number) {
                    v.number = static_cast<double>(v.integer); // Exact for every i32.
                }
                co_return v;
            }
            if (meta.type.kind == Kind::Number) {
                // Separately rounded multiply, then affine offset (never fused).
                v.number = finite(convert_unit_value(v.number, meta.number, meta.offset), e.pos,
                                  "the unit conversion result");
            }
            co_return v;
        }
        case Expr::Kind::Array:
        case Expr::Kind::Repeat: {
            // Repeat has one argument to evaluate, even when its length is zero.
            std::vector<Value> elements;
            elements.reserve(e.args.size());
            for (const Expr& element : e.args) {
                Value value = co_await eval(element, env); // Left to right, once each.
                elements.push_back(std::move(value));
            }
            if (is_owned(meta.type)) {
                // [r; 1] moves r in; [r; 0] leaves r a temporary of the statement.
                if (e.kind == Expr::Kind::Repeat && meta.type.length == 0) elements.clear();
                co_return own(nullptr, std::move(elements));
            }
            Value v;
            v.items = std::make_shared<const std::vector<Value>>(std::move(elements));
            co_return v;
        }
        case Expr::Kind::Index: {
            co_return co_await eval_index(e, env);
        }
        }
        co_return Value{};
    }

    // The deadline covers the inline body and its descendants, including time
    // spent joining. A timeout returns to its caller after their cleanup.
    coop::Routine<Value> eval_scope(const Expr& e, Env& env) {
        std::optional<std::int32_t> deadline;
        if (e.kind == Expr::Kind::Timeout) {
            const Value tick = co_await eval(e.args.front(), env);
            deadline = tick.integer;
        }
        Value binder;
        binder.group = scheduler_.open_scope(deadline, e.pos);
        try {
            if (!binder.group->expired) {
                Env local{&env, {{e.text, binder}}};
                co_await eval(e.args.back(), local);
                co_await scheduler_.join(binder.group, e.pos);
            }
        } catch (const coop::Cancelled& cancelled) {
            if (cancelled.group != binder.group) {
                scheduler_.leave_scope(binder.group);
                throw;
            }
        } catch (...) {
            scheduler_.leave_scope(binder.group);
            throw;
        }
        scheduler_.leave_scope(binder.group);
        if (binder.group->expired) co_await scheduler_.join(binder.group, e.pos);
        Value result;
        result.boolean = !binder.group->expired;
        co_return result;
    }

    // The parent evaluates the arguments once in source order. The child
    // starts the checked async function when the scheduler first polls it.
    coop::Routine<Value> eval_spawn(const Expr& e, Env& env) {
        const Value scope = co_await borrow(e.args[0], env);
        const Expr& call = e.args[1];
        std::vector<Value> args;
        args.reserve(call.args.size());
        for (const Expr& arg : call.args) {
            args.push_back(co_await eval(arg, env));
        }
        auto child = task(analysis_, in_, out_, audit_, scheduler_, *info(call).callee, std::move(args), call.pos,
                          mask_output_);
        if (info(e).method == Method::SpawnJob) {
            JobPriority priority = JobPriority::Normal;
            if (e.args.size() == 3) {
                const auto level = co_await eval(e.args[2], env);
                priority = static_cast<JobPriority>(level.integer);
            }
            co_await scheduler_.spawn_job(scope.group, std::move(child), e.pos, priority);
        } else
            co_await scheduler_.spawn(scope.group, std::move(child), e.pos);
        co_return Value{};
    }

    coop::Routine<Value> eval_index(const Expr& e, Env& env) {
        const Value receiver = co_await borrow(e.args[0], env);
        const Value index = co_await eval(e.args[1], env);
        const std::int32_t length = info(e.args[0]).type.length;
        if (index.integer < 0 || index.integer >= length) {
            fail(e.pos, "E_RUNTIME", "array index out of bounds");
        }
        if (receiver.object) {
            Value element = receiver.object->slots.at(static_cast<std::size_t>(index.integer));
            co_return element;
        }
        const std::vector<Value>& items = *receiver.items;
        const std::size_t slot = items.size() == 1 ? 0 : static_cast<std::size_t>(index.integer);
        Value element = items.at(slot);
        co_return element;
    }

    coop::Routine<Value> eval_call(const Expr& e, const ExprInfo& meta, Env& env) {
        switch (meta.builtin) {
        case Builtin::Assert: {
            const Value holds = co_await eval(e.args[0], env);
            if (!holds.boolean) fail(e.pos, "E_RUNTIME", "assertion failed");
            co_return Value{};
        }
        case Builtin::Println:
        case Builtin::LogInfo: {
            const Value v = co_await eval(e.args[0], env);
            const Type& type = info(e.args[0]).type;
            out_ << (mask_output_ ? console_value(v, type) : display(v, type)) << '\n';
            co_return Value{};
        }
        case Builtin::TraceAudit: {
            const Value label = co_await eval(e.args[0], env);
            out_.flush(); // Earlier output comes first.
            audit_ << audit_line(mask_output_ ? "<masked>" : label.text);
            audit_.flush();
            co_return Value{};
        }
        case Builtin::PhiNew: {
            co_return co_await eval(e.args[0], env);
        }
        case Builtin::PointNew: {
            Value p;
            for (std::size_t i = 0; i < 3; ++i) {
                const Value coordinate = co_await eval(e.args[i], env);
                p.xyz[i] = coordinate.number;
            }
            co_return p;
        }
        case Builtin::AffineFlip:
            co_return Value{};
        case Builtin::ChannelBounded: {
            const Value capacity = co_await eval(e.args.at(0), env);
            if (capacity.integer <= 0) fail(e.pos, "E_RUNTIME", "channel capacity must be positive");
            Value v;
            v.channel = std::make_shared<coop::Channel>(capacity.integer);
            co_return v;
        }
        case Builtin::SleepUntil: {
            const Value tick = co_await eval(e.args.front(), env);
            co_await scheduler_.sleep_until(tick.integer, e.pos);
            co_return Value{};
        }
        case Builtin::ClockNow: {
            Value tick;
            tick.integer = scheduler_.now();
            co_return tick;
        }
        case Builtin::AtomicNew: {
            const Value initial = co_await eval(e.args.front(), env);
            Value v;
            v.atomic = std::make_shared<coop::AtomicI32>(initial.integer);
            co_return v;
        }
        case Builtin::ReadLine: {
            out_.flush(); // Make prompts visible before blocking.
            Value v;
            if (!read_text_line(in_, v.text)) {
                fail(e.pos, "E_RUNTIME", "cannot read a UTF-8 input line");
            }
            co_return v;
        }
        case Builtin::TextField: {
            const Value value = co_await eval(e.args[0], env);
            const Value separator = co_await eval(e.args[1], env);
            const Value index = co_await eval(e.args[2], env);
            Value v;
            v.text = std::string(text_field(value.text, separator.text, index.integer));
            co_return v;
        }
        case Builtin::TextFieldCount: {
            const Value value = co_await eval(e.args[0], env);
            const Value separator = co_await eval(e.args[1], env);
            Value v;
            v.integer = text_field_count(value.text, separator.text);
            co_return v;
        }
        case Builtin::TextByteLen: {
            const Value value = co_await eval(e.args[0], env);
            Value v;
            v.integer = text_byte_len(value.text);
            co_return v;
        }
        case Builtin::TextContainsOnly: {
            const Value value = co_await eval(e.args[0], env);
            const Value alphabet = co_await eval(e.args[1], env);
            Value v;
            v.boolean = text_contains_only(value.text, alphabet.text);
            co_return v;
        }
        case Builtin::FromAbsolute: {
            Value v = co_await eval(e.args.front(), env); // Evaluated exactly once.
            v.number = finite(convert_unit_value(v.number, meta.number, meta.offset), e.pos,
                              "the unit conversion result");
            co_return v;
        }
        case Builtin::None:
            break;
        }
        if (meta.callee == nullptr) fail(e.pos, "E_RUNTIME", "missing checked callee");
        std::vector<Value> args;
        args.reserve(e.args.size());
        for (const Expr& arg : e.args) {
            Value value = co_await eval(arg, env);
            args.push_back(std::move(value));
        }
        co_return co_await call(*meta.callee, std::move(args), e.pos);
    }

    coop::Routine<Value> eval_method(const Expr& e, const ExprInfo& meta, Env& env) {
        if (meta.method == Method::Spawn || meta.method == Method::SpawnJob) {
            // Intercepted before the child call could be evaluated here.
            co_return co_await eval_spawn(e, env);
        }
        Value receiver = co_await borrow(e.args[0], env); // Receivers are borrowed, never moved.
        std::vector<Value> args;
        for (std::size_t i = 1; i < e.args.size(); ++i) {
            Value value = co_await eval(e.args[i], env);
            args.push_back(std::move(value));
        }
        switch (meta.method) {
        case Method::Distance: {
            const Value& other = args.at(0);
            Value d;
            d.number = finite(salus_hypot3(receiver.xyz[0] - other.xyz[0],
                                          receiver.xyz[1] - other.xyz[1],
                                          receiver.xyz[2] - other.xyz[2]),
                              e.pos, "the distance");
            co_return d;
        }
        case Method::Len: {
            Value n;
            n.integer = info(e.args[0]).type.length;
            co_return n;
        }
        case Method::ChannelSend: {
            const std::int32_t payload = args.at(0).integer;
            co_await scheduler_.send(receiver.channel, payload, e.pos);
            co_return Value{};
        }
        case Method::ChannelRecv: {
            Value v;
            v.integer = co_await scheduler_.receive(receiver.channel, e.pos);
            co_return v;
        }
        case Method::NextJob: {
            Value v;
            v.integer = co_await scheduler_.next_job(receiver.group, e.pos);
            co_return v;
        }
        case Method::AtomicLoad: {
            Value v;
            v.integer = co_await scheduler_.load(*receiver.atomic, e.pos);
            co_return v;
        }
        case Method::AtomicStore: {
            co_await scheduler_.store(*receiver.atomic, args.at(0).integer, e.pos);
            co_return Value{};
        }
        case Method::Clone:
        case Method::None:
            break;
        case Method::Spawn: case Method::SpawnJob: // Their arguments are captured for the child.
            break;
        }
        co_return receiver;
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

    coop::Routine<Value> eval_binary(const Expr& e, Env& env, std::string op, Kind result) {
        const Value left = co_await eval(e.args[0], env);
        if (is_short_circuit(op)) {
            if ((op == "&&" && !left.boolean) || (op == "||" && left.boolean)) co_return left;
            co_return co_await eval(e.args[1], env);
        }
        const Value right = co_await eval(e.args[1], env);

        const Kind operand = info(e.args[0]).type.kind;
        if (operand == Kind::Affine) {
            Value p;
            p.xyz = {-right.xyz[0], -right.xyz[1], right.xyz[2]};
            co_return p;
        }

        Value v;
        if (result == Kind::Bool) {
            if (operand == Kind::Int32 || operand == Kind::JobPriority)
                v.boolean = compare_numbers(op, left.integer, right.integer);
            else if (operand == Kind::Number) v.boolean = compare_numbers(op, left.number, right.number);
            else {
                const bool equal = operand == Kind::Bool ? left.boolean == right.boolean : left.text == right.text;
                v.boolean = op == "==" ? equal : !equal;
            }
            co_return v;
        }
        if (result == Kind::Int32) {
            v.integer = eval_i32(op.front(), left.integer, right.integer, e.pos);
            co_return v;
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
        co_return v;
    }

    const Analysis& analysis_;
    std::istream& in_;
    std::ostream& out_;
    std::ostream& audit_;
    coop::Scheduler& scheduler_;
    bool mask_output_;
    std::uint64_t next_token_ = 1;
    int depth_ = 0;
    std::vector<Owned> owned_;   // Ownership registrations of all active regions, oldest first.
    std::vector<Owned> returns_; // Per active call: an owned value being returned.
    int unwinding_ = 0;         // Nonzero while a panic unwinds.
    int cleanup_calls_ = 0;      // Destructors on the current call stack.
};

// Module expression metadata lives as long as the module. A console cell's
// tree lives only until submit returns, including after a partial type check.
struct CellMetadata {
    Analysis& analysis;
    const Statement& cell;

    void erase(const Expr& e) {
        analysis.exprs.erase(&e);
        for (const MatchArm& arm : e.arms)
            for (const Pattern& pattern : arm.patterns) analysis.patterns.erase(&pattern);
        for (const Expr& arg : e.args) erase(arg);
        for (const Statement& st : e.body) erase(st);
    }
    void erase(const Statement& st) {
        analysis.locals.erase(&st);
        for (const Pattern& pattern : st.patterns) analysis.patterns.erase(&pattern);
        for (const Expr& value : st.values) erase(value);
    }
    ~CellMetadata() { erase(cell); }
};

} // namespace

struct ReplSession::Impl {
    Program module;
    detail::Analysis analysis;
    Function console;
    Checker checker;
    coop::Scheduler scheduler;
    std::ostream& audit;
    Interpreter interpreter;
    detail::Bindings<BindingType> types;
    BindingMoves moves;
    Interpreter::Env values;

    Impl(Program program, std::istream& in, std::ostream& out, std::ostream& errors)
        : module(std::move(program)), checker(module, analysis), scheduler(RunOptions{}), audit(errors),
          interpreter(analysis, in, out, errors, scheduler, true) {
        checker.check_module(ModuleCheck::Library);
        console.name = "<repl>";
        console.is_async = true;
        analysis.signatures.emplace(&console, detail::Signature{{}, void_type()});
    }

    void clear_bindings() {
        values.locals.clear();
        types.locals.clear();
        moves.clear();
    }
};

ReplSession::ReplSession(Program module, std::istream& in, std::ostream& out, std::ostream& audit)
    : impl_(std::make_unique<Impl>(std::move(module), in, out, audit)) {}
ReplSession::~ReplSession() = default;

std::string ReplSession::submit(std::string_view source, bool type_only) {
    Impl& s = *impl_;
    const Statement cell = parse_repl_cell(source);
    if (type_only && cell.kind != Statement::Kind::Tail && cell.kind != Statement::Kind::Expression)
        fail(cell.pos, "E_TYPE", "expected an expression after :type");
    CellMetadata metadata{s.analysis, cell};
    auto types = s.types;
    const auto type = s.checker.check_cell(cell, types, s.console);
    auto moves = check_cell_moves(cell, s.moves, [&](const Expr& e) { return s.checker.move_facts(e); });
    if (type_only) return type_text(type);

    std::string result;
    try {
        s.scheduler.run(s.interpreter.run_cell(cell, s.values, result), cell.pos, s.scheduler.now());
    } catch (const Diagnostic&) {
        // A double panic can stop all tasks before the root resumes. Its
        // remaining registrations are abandoned under the language's halt rule.
        s.interpreter.abandon_after_panic();
        s.clear_bindings();
        throw;
    }
    s.types = std::move(types);
    s.moves = std::move(moves);
    if (cell.kind == Statement::Kind::Let) return cell.name + " : " + type_text(type);
    if (cell.kind == Statement::Kind::LetElse) {
        const auto entry = s.analysis.patterns.find(&cell.patterns.front());
        if (entry != s.analysis.patterns.end()) for (const auto& b : entry->second.bindings) {
            if (!result.empty()) result += ", ";
            result += b.name + " : " + type_text(b.type);
        }
    }
    return result;
}

std::string ReplSession::ownership(std::string_view name) const {
    const std::string key(name);
    const auto* type = impl_->types.find(key);
    if (!type) fail({}, "E_NAME", "unknown binding");
    const auto& paths = impl_->moves.at(key);
    const char* status = paths.contains(std::vector<std::string>{}) ? "moved" :
                         !paths.empty() ? "partially moved" : is_owned(*type) ? "owned" : "copy";
    return key + " : " + type_text(*type) + " (" + status + ")";
}

void ReplSession::set_trace(bool enabled) {
    impl_->scheduler.set_trace(enabled ? &impl_->audit : nullptr);
}

void ReplSession::close() {
    Impl& s = *impl_;
    s.clear_bindings(); // The registrations retain all live owned values until drained.
    if (s.interpreter.has_registrations())
        s.scheduler.run(s.interpreter.close_cell_scope(), {}, s.scheduler.now());
}

// The seed functions plus every function that can transitively call one.
detail::FunctionSet detail::reaching_callers(const Callers& callers, const FunctionSet& seeds) {
    FunctionSet result = seeds;
    std::vector<const Function*> pending(seeds.begin(), seeds.end());
    while (!pending.empty()) {
        const Function* callee = pending.back();
        pending.pop_back();
        const auto it = callers.find(callee);
        if (it == callers.end()) continue;
        for (const Function* caller : it->second) {
            if (result.insert(caller).second) pending.push_back(caller);
        }
    }
    return result;
}

detail::Analysis detail::analyze(const Program& program, bool require_main, Callers* callers) {
    Analysis analysis;
    Checker(program, analysis).check_module(require_main ? ModuleCheck::Program : ModuleCheck::Library, callers);
    return analysis;
}

void detail::collect_diagnostics(const Program& program, bool require_main, std::size_t limit,
                                 std::vector<Diagnostic>& diagnostics) {
    Analysis analysis;
    try {
        Checker(program, analysis).check_module(require_main ? ModuleCheck::Program : ModuleCheck::Library,
                                                nullptr, &diagnostics, limit);
    } catch (const Diagnostic& diagnostic) {
        // A declaration or a whole-module effect check cannot be recovered per body.
        diagnostics.push_back(diagnostic);
    }
}

void detail::analyze_document(const Program& program, Analysis& analysis) {
    try { Checker(program, analysis).check_module(ModuleCheck::Editor); }
    catch (const Diagnostic&) { /* Invalid declarations still have syntactic locations. */ }
}

std::string detail::type_spelling(const Type& type) {
    return type_text(type);
}

void check(const Program& program, bool require_main) {
    detail::analyze(program, require_main);
}

// Performs the complete static check itself, so callers must not call check()
// first; an invalid program is rejected before any output is produced.
void execute(const Program& checked_program, std::ostream& out, std::ostream& audit,
             RunOptions options) {
    detail::execute_checked(detail::analyze(checked_program), out, audit, options);
}

std::optional<int> detail::execute_checked(const Analysis& analysis, std::ostream& out, std::ostream& audit,
                                           const RunOptions& options) {
    coop::Scheduler scheduler(options);
    const Function& main = *analysis.main;
    auto& in = options.input ? *options.input : std::cin;
    const int result = scheduler.run(Interpreter::task(analysis, in, out, audit, scheduler, main, {}, main.pos), main.pos);
    const bool returns_i32 = analysis.signatures.at(&main).result.kind == Kind::Int32;
    if (options.result_trace != nullptr) {
        out.flush(); // Program output comes first.
        *options.result_trace << (returns_i32 ? "result i32:" + std::to_string(result) + "\n" : "result unit\n");
        options.result_trace->flush();
    }
    return returns_i32 ? std::optional{result} : std::nullopt;
}

void execute(const Program& checked_program, std::ostream& out, std::ostream& audit) {
    execute(checked_program, out, audit, RunOptions{});
}

void execute(const Program& checked_program, std::ostream& out) {
    execute(checked_program, out, std::cerr);
}

} // namespace salus
