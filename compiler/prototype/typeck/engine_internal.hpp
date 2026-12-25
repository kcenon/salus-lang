#pragma once

// Shared internal helpers split out of engine.cpp into engine_types.cpp and
// consumed by Checker (engine.cpp) and Interpreter (engine_interpreter.cpp).

#include "analysis.hpp"
#include "i32.hpp"
#include "syntax.hpp"
#include "units.hpp"

#include <cctype>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace salus::engine_detail {

using namespace salus::detail;

extern thread_local std::function<void()>* ast_panic_notifier;

bool is_dev_module_name(std::string_view mod);
[[noreturn]] void fail(Position pos, const char* code, std::string message);
bool ascii_digit(char ch);
void validate_loinc(std::string_view code, Position pos);
void validate_snomed(std::string_view code, Position pos);
std::optional<Kind> kcd_edition(std::string_view edition);
void validate_kcd(std::string_view code, Position pos);
bool is_space(char c);
bool is_word_char(char c);
bool is_blank(std::string_view text);
std::string compact(std::string_view text);
[[noreturn]] void fail_empty_unit(Position pos);
std::string position_text(Position pos);
std::string plural_arguments(std::size_t count);
bool split_generic(const std::string& spelling, std::string& base,
                   std::vector<std::string>& params, std::string& rest);

inline constexpr int max_array_rank = 256;
inline constexpr const char* atomic_name = "AtomicI32";

Type struct_type(const StructInfo& structure);
bool is_enum(const Type& type);
bool is_arc(const Type& type);
const Type& arc_receiver_type(const Type& receiver);
bool is_mutex(const Type& type);
bool is_rwlock(const Type& type);
bool is_sync_guard(const Type& type);
const Type& sync_payload(const Type& type);
Type channel_type(Type element);
Type channel_element(const Type& channel);
Type cell_type(Type element);
Type cell_ref_type(Type element);
Type cell_element(const Type& cell);
bool is_storable_element(const Type& type);
const Type& leaf_type(const Type& type);
bool is_live_handle(Kind kind);
std::optional<Kind> live_handle_type(std::string_view name);
bool is_owned(const Type& type);
Type raw_ptr_type(Type pointee, bool is_mut);
Type slice_type(Type element, bool is_mut);
Type phi_type(Type inner);
Type phi_inner(const Type& phi);
Type void_type();
Type number_type(Unit unit, bool quantity);
Type simple_type(Kind kind);
Type owned_string_type();
Type string_view_type();
void merge_text_loans(std::vector<TextLoan>& into, const std::vector<TextLoan>& from);
Type point_type(Frame frame);
Type affine_type(Frame from, Frame to);
Type array_type(Type element, std::int32_t length, Position pos);
bool is_unsigned_integer(Kind kind);
bool is_signed_integer(Kind kind);
bool ordered_scalar(Kind kind);
bool equatable(const Type& type);
bool widens_to_i64(Kind kind);
bool is_i32_quantity(const Type& type);
bool is_i64_quantity(const Type& type);
const Type& duration_type();
const Type* literal_context(const Type& t);
bool same_type(const Type& a, const Type& b);
Type join_types(Type a, const Type& b);
bool is_protected(const Type& t);
std::string frame_name(const Frame& frame);
std::string frame_change(const Frame& from, const Frame& to, std::string_view instruction,
                         std::string_view before_example);
std::string payload_spelling(const Type& type);
std::string type_text(const Type& t);

enum class TypeLookup { Ordinary, CoordinateFrame };
using NamedType = std::function<const StructInfo*(const std::string&, Position, TypeLookup)>;

Frame parse_frame(const std::string& name, Position pos, const NamedType& named);
void require_builtin_affine(const Frame& from, const Frame& to, Position pos);
std::string scoped_name(std::uint32_t file, std::string_view name);
Type parse_type(std::string_view raw, Position pos, const NamedType& named,
                const MethodTypeBinding* binding = nullptr, int rank = 0);

template<class Float>
inline Float parse_host_float(const char* spelling, char** end) {
    if constexpr (std::is_same_v<Float, float>) return std::strtof(spelling, end);
    return std::strtod(spelling, end);
}

template<class Float>
inline Float parse_radix_number(std::string_view digits, int base) {
    Float value = 0;
    const auto radix = static_cast<Float>(base);
    for (char ch : digits) {
        if (ch == '_') continue;
        int digit = 0;
        if (ch >= '0' && ch <= '9') digit = ch - '0';
        else if (ch >= 'a' && ch <= 'f') digit = 10 + (ch - 'a');
        else digit = 10 + (ch - 'A');
        value = value * radix + static_cast<Float>(digit);
    }
    return value;
}

template<class Float = double>
inline std::optional<Float> parse_number(std::string_view spelling) {
    const int base = integer_base(spelling);
    if (base != 10) {
        if (!is_integer_literal(spelling)) return std::nullopt;
        return parse_radix_number<Float>(spelling.substr(2), base);
    }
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
    const Float value = parse_host_float<Float>(digits.c_str(), &end);
    if (end != digits.c_str() + digits.size()) {
        return std::nullopt;
    }
    return value;
}

template<class T>
inline bool compare_numbers(std::string_view op, T left, T right) {
    if (op == "==") return left == right;
    if (op == "!=") return left != right;
    if (op == "<") return left < right;
    if (op == "<=") return left <= right;
    if (op == ">") return left > right;
    return left >= right;
}

template <typename Pred, typename DivPred>
bool loop_breaks_match(const Expr& loop_expr, Pred&& pred, DivPred&& div_pred) {
    bool saw_valued_break = false;
    bool all_ok = true;
    auto visit = [&](auto& self, const Expr& node) -> void {
        if (!all_ok) return;
        switch (node.kind) {
        case Expr::Kind::Loop:
        case Expr::Kind::While:
        case Expr::Kind::WhileLet:
        case Expr::Kind::Closure:
        case Expr::Kind::MoveClosure:
        case Expr::Kind::AsyncMove:
        case Expr::Kind::Scope:
            return;
        case Expr::Kind::For:
        case Expr::Kind::Timeout:
            if (!node.args.empty()) self(self, node.args.front());
            return;
        case Expr::Kind::Break:
            if (node.args.empty()) {
                all_ok = false;
                return;
            }
            if (pred(node.args.front())) {
                saw_valued_break = true;
            } else if (!div_pred(node.args.front())) {
                all_ok = false;
                return;
            }
            for (const Expr& arg : node.args) self(self, arg);
            return;
        default:
            break;
        }
        for (const Expr& arg : node.args) self(self, arg);
        for (const Statement& st : node.body) {
            if (st.kind == Statement::Kind::LocalFunction) continue;
            for (const Expr& v : st.values) self(self, v);
        }
    };
    if (loop_expr.args.empty()) return false;
    visit(visit, loop_expr.args.front());
    return all_ok && saw_valued_break;
}

bool is_bare_integer(const Expr& e);
bool is_diverging_expr(const Expr& e);
bool may_diverge_expr(const Expr& e);
bool is_integer_literal_tree(const Expr& e);
bool is_float_literal_tree(const Expr& e);
bool may_be_retypable_literal_tree(const Expr& e);
bool is_pure_integer_literal_tree(const Expr& e);
bool is_pure_float_literal_tree(const Expr& e);

} // namespace salus::engine_detail
