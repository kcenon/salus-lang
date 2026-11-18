// units.cpp - scaling-unit algebra for the Salus experimental compiler.
//
// Supported atoms (closed set, case-sensitive):
//   dimensionless : 1, %                     (% = 1/100)
//   mass          : ug, mg, g, kg
//   time          : ms, s, min, h            (min = 60 s, h = 3600 s)
//   length/volume : mm, cm, m, mL, L         (mL = 1e-6 m^3, L = 1e-3 m^3)
//   temperature   : K, [degR]                ratio units ([degR] = 5/9 K)
//                   Cel, [degF]              point units on an offset scale
//
// Temperature follows UCUM exactly, on a Kelvin base:
//   T[K] = 1   * T[Cel]  + 27315/100
//   T[K] = 5/9 * T[degF] + 45967/180         (= (T[degF] + 459.67) * 5/9)
//   1 [degR] = 5/9 K, with zero offset.
// A point unit (Cel, [degF]) may only be used on its own: it can never be part
// of a compound, even one that would cancel (Cel/Cel), nor be written with a
// leading '/' or next to a factor '1'.  combine_units rejects point operands.
// Rates, products and differences of temperatures use K or [degR].
//
// Grammar of bracket contents (blanks around operators are ignored, but two
// symbols separated only by blanks are an error, never an implied product):
//   unit   := [ '/' ] symbol { ( '.' | '/' ) symbol }
//   symbol := atom | '[' name ']'            (UCUM bracketed atom, e.g. [degF];
//                                             no blanks allowed inside)
// Operators apply strictly left to right, so "mg/kg/h" == mg * kg^-1 * h^-1.
//
// Unit::symbols maps an atom's spelling (bracketed atoms keep their brackets)
// to a non-zero exponent. Only identical spellings cancel (mg/g stays mg/g);
// "1" contributes nothing. parse_unit and combine_units are the only producers,
// so every stored symbol is a known atom with an exponent within
// +/-kMaxExponent, and a point atom only ever appears alone with exponent 1.
//
// unit_text writes numerator atoms joined by '.' ("1" if none), then one "/sym"
// per negative power, ordered %, mass, length/volume, temperature, time:
// "mg/kg/h", "ug/mL", "mL/h", "1/h", "[degR]/h". The result round-trips
// through parse_unit.
//
// Every atom scale is 2^a 3^b 5^c relative to (g, s, m, K), so a conversion
// scale is an exact rational num/den. Offsets are exact rationals derived from
// the two UCUM origins above; they are kept as small integer residuals
// (coprime to 30) times powers of 2, 3 and 5, so dividing by a unit scale is
// pure exponent arithmetic and the reduced fraction is known exactly. Each of
// scale and offset is returned as one correctly rounded division when its
// reduced numerator and denominator both fit in 53 bits; otherwise E_UNIT is
// reported. No intermediate binary64 arithmetic is performed.

#include "units.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace salus {
namespace {

constexpr const char* kCode = "E_UNIT";

// Guards against pathological compounds.
constexpr std::size_t kMaxUnitTextLength = 256;
constexpr std::size_t kMaxTerms = 64;
constexpr int kMaxExponent = 64;

constexpr std::uint64_t kExactLimit = std::uint64_t{1} << 53;

struct Dimension {
    int mass = 0;
    int time = 0;
    int length = 0;
    int temperature = 0;
    bool operator==(const Dimension&) const = default;
};

// Scale relative to (g, s, m, K) as 2^p2 * 3^p3 * 5^p5.
struct PrimeScale {
    long long p2 = 0;
    long long p3 = 0;
    long long p5 = 0;
};

PrimeScale operator-(const PrimeScale& a, const PrimeScale& b) {
    return {a.p2 - b.p2, a.p3 - b.p3, a.p5 - b.p5};
}

// Small exact rational used only for the compile-time offset constants.
struct Rational {
    long long num = 0;
    long long den = 1;
};

// Origins are small fixed UCUM constants in kelvin. Their difference fits
// in int64 even before reducing the fraction.
constexpr Rational operator-(Rational a, Rational b) {
    return {a.num * b.den - b.num * a.den, a.den * b.den};
}

// Return residual * 2^p2 * 3^p3 * 5^p5 with one binary64 rounding.
// Cancel all common factors before enforcing the existing 2^53 limit.
std::optional<double> exact_ratio(PrimeScale scale, Rational residual = {1, 1}) {
    if (residual.num == 0) return 0.0;
    const auto gcd = std::gcd(residual.num, residual.den);
    std::uint64_t num = static_cast<std::uint64_t>(std::abs(residual.num) / gcd);
    std::uint64_t den = static_cast<std::uint64_t>(residual.den / gcd);
    std::array<std::pair<std::uint64_t, long long>, 3> powers{{
        {2, scale.p2}, {3, scale.p3}, {5, scale.p5}
    }};
    for (auto& [base, exp] : powers) {
        while (num % base == 0) { num /= base; ++exp; }
        while (den % base == 0) { den /= base; --exp; }
    }
    for (const auto& [base, exp] : powers) {
        auto& value = exp >= 0 ? num : den;
        for (auto i = std::abs(exp); i > 0; --i) {
            if (value > kExactLimit / base) return std::nullopt;
            value *= base;
        }
    }
    const double magnitude = static_cast<double>(num) / static_cast<double>(den);
    return residual.num < 0 ? -magnitude : magnitude;
}

struct Atom {
    std::string_view symbol;
    Dimension dim; // {mass, time, length, temperature}
    PrimeScale scale;
    Rational origin{};               // In kelvin; zero for ratio units.
    std::string_view difference{};   // Nonempty only for points.
    std::string_view constructor{};
};

// Listed in unit_text output order: %, mass, length/volume, temperature, time.
// Dimension is {mass, time, length, temperature}.
// 100 = 2^2 5^2, 1000 = 2^3 5^3, 60 = 2^2 3 5, 3600 = 2^4 3^2 5^2, 5/9 = 3^-2 5.
constexpr std::array<Atom, 18> kAtoms{{
    {"%", {0, 0, 0, 0}, {-2, 0, -2}},
    {"ug", {1, 0, 0, 0}, {-6, 0, -6}},
    {"mg", {1, 0, 0, 0}, {-3, 0, -3}},
    {"g", {1, 0, 0, 0}, {0, 0, 0}},
    {"kg", {1, 0, 0, 0}, {3, 0, 3}},
    {"mm", {0, 0, 1, 0}, {-3, 0, -3}},
    {"cm", {0, 0, 1, 0}, {-2, 0, -2}},
    {"m", {0, 0, 1, 0}, {0, 0, 0}},
    {"mL", {0, 0, 3, 0}, {-6, 0, -6}},
    {"L", {0, 0, 3, 0}, {-3, 0, -3}},
    {"K", {0, 0, 0, 1}, {0, 0, 0}},
    {"[degR]", {0, 0, 0, 1}, {0, -2, 1}},
    {"Cel", {0, 0, 0, 1}, {0, 0, 0}, {27315, 100}, "K", "Cel::from_absolute"},
    {"[degF]", {0, 0, 0, 1}, {0, -2, 1}, {45967, 180}, "[degR]", "DegF::from_absolute"},
    {"ms", {0, 1, 0, 0}, {-3, 0, -3}},
    {"s", {0, 1, 0, 0}, {0, 0, 0}},
    {"min", {0, 1, 0, 0}, {2, 1, 1}},
    {"h", {0, 1, 0, 0}, {4, 2, 2}},
}};

constexpr const char* kSupportedList =
    "1, %, ug, mg, g, kg, ms, s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR]";

const Atom* find_atom(std::string_view symbol) {
    for (const Atom& atom : kAtoms) {
        if (atom.symbol == symbol) return &atom;
    }
    return nullptr;
}

// The point atom of `unit` if it is exactly a temperature point, else null.
const Atom* point_atom(const Unit& unit) {
    if (unit.symbols.size() != 1) return nullptr;
    const auto& [symbol, exponent] = *unit.symbols.begin();
    const Atom* atom = find_atom(symbol);
    return atom != nullptr && !atom->difference.empty() && exponent == 1 ? atom : nullptr;
}

// Printable, length-limited rendering of user-supplied text for messages.
std::string display(std::string_view text, std::size_t limit = 24) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == limit) return out + "...";
        const unsigned char u = static_cast<unsigned char>(text[i]);
        out += (u >= 0x20 && u < 0x7f) ? text[i] : '?';
    }
    return out;
}

[[noreturn]] void fail(Position pos, std::string message) {
    throw Diagnostic{pos, kCode, std::move(message)};
}

std::string suggestion_for(std::string_view symbol) {
    // Common case-confusions and spellings seen in clinical text.
    struct Hint {
        std::string_view wrong;
        std::string_view right;
    };
    static constexpr Hint kHints[] = {
        {"ml", "mL"},         {"ML", "mL"},         {"l", "L"},
        {"mcg", "ug"},        {"µg", "ug"},         {"μg", "ug"},
        {"G", "g"},           {"KG", "kg"},         {"Kg", "kg"},
        {"hr", "h"},          {"hrs", "h"},         {"sec", "s"},
        {"mins", "min"},      {"MG", "mg"},         {"Mg", "mg"},
        {"H", "h"},           {"degC", "Cel"},      {"[degC]", "Cel"},
        {"[Cel]", "Cel"},     {"cel", "Cel"},       {"CEL", "Cel"},
        {"°C", "Cel"},        {"degF", "[degF]"},   {"[degf]", "[degF]"},
        {"[DEGF]", "[degF]"}, {"°F", "[degF]"},     {"degR", "[degR]"},
        {"[degr]", "[degR]"}, {"[DEGR]", "[degR]"}, {"[K]", "K"},
        {"°K", "K"},
    };
    for (const Hint& hint : kHints) {
        if (hint.wrong == symbol) {
            return "; did you mean '" + std::string(hint.right) + "'?";
        }
    }
    return std::string("; supported symbols are ") + kSupportedList;
}

void add_exponent(std::map<std::string, int>& symbols, const std::string& symbol,
                  int delta, Position pos) {
    const auto it = symbols.find(symbol);
    const int next = (it == symbols.end() ? 0 : it->second) + delta;
    if (next > kMaxExponent || next < -kMaxExponent) {
        fail(pos, "unit exponent of '" + display(symbol) + "' would reach " +
                      std::to_string(next) + ", beyond the supported range of +/-" +
                      std::to_string(kMaxExponent) +
                      "; simplify the unit expression");
    }
    if (next == 0) {
        symbols.erase(symbol);
    } else {
        symbols[symbol] = next;
    }
}

class UnitParser {
public:
    UnitParser(std::string_view text, Position pos) : text_(text), pos_(pos) {}

    Unit parse() {
        if (text_.size() > kMaxUnitTextLength) {
            fail(pos_, "unit text is " + std::to_string(text_.size()) +
                           " characters long, exceeding the limit of " +
                           std::to_string(kMaxUnitTextLength) +
                           "; use a simpler unit");
        }
        skip_blanks();
        if (at_end()) return Unit{}; // bare scalar

        Unit unit;
        bool divide = false;
        if (peek() == '/') { // leading reciprocal: "/h" == 1/h
            ++index_;
            divide = true;
        }

        for (std::size_t terms = 1;; ++terms) {
            skip_blanks();
            const std::size_t start = index_;
            const std::string_view symbol = read_symbol();
            if (symbol.empty()) {
                if (at_end()) {
                    fail(pos_, "unit '" + display(text_) +
                                   "' ends with an operator; add a unit symbol after it "
                                   "or remove the trailing operator");
                }
                fail(pos_, describe_unexpected(start) +
                               "; expected a unit symbol (" + kSupportedList + ")");
            }
            if (terms > kMaxTerms) {
                fail(pos_, "unit '" + display(text_) + "' has more than " +
                               std::to_string(kMaxTerms) +
                               " factors; simplify the unit");
            }
            skip_blanks();
            apply_symbol(unit, symbol, divide, start, terms);
            if (at_end()) return unit;
            const char c = peek();
            if (c == '.' || c == '/') {
                divide = c == '/';
                ++index_;
                continue;
            }
            if (is_symbol_char(c) || c == '[') {
                fail(pos_, "missing operator " + location(index_) +
                               "; separate unit symbols with '.' to multiply or "
                               "'/' to divide, e.g. mg/kg/h");
            }
            fail(pos_, describe_unexpected(index_) +
                           "; expected '.' or '/' between unit symbols");
        }
    }

private:
    bool at_end() const { return index_ >= text_.size(); }
    char peek() const { return text_[index_]; }

    void skip_blanks() {
        while (!at_end() && (peek() == ' ' || peek() == '\t')) ++index_;
    }

    // Non-ASCII bytes are read into the symbol so that misspellings such as
    // "µg" reach the unknown-symbol hints.
    static bool is_symbol_char(char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
               (u >= '0' && u <= '9') || c == '_' || c == '%' || u >= 0x80;
    }

    // Characters allowed inside a bracketed UCUM name such as [degF].
    static bool is_bracket_name_char(char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
               (u >= '0' && u <= '9') || c == '_' || u >= 0x80;
    }

    std::string_view read_symbol() {
        const std::size_t start = index_;
        if (!at_end() && peek() == '[') return read_bracketed(start);
        while (!at_end() && is_symbol_char(peek())) ++index_;
        return text_.substr(start, index_ - start);
    }

    // Reads "[name]" exactly, including both brackets.  Blanks are never
    // skipped inside: "[ degF]" or "[deg F]" is an error, not [degF].
    std::string_view read_bracketed(std::size_t start) {
        ++index_; // '['
        while (!at_end() && peek() != ']') {
            const char c = peek();
            if (c == ' ' || c == '\t') {
                fail(pos_, "whitespace is not allowed inside the bracketed unit symbol " +
                               location(start) + "; write it exactly, e.g. [degF]");
            }
            if (!is_bracket_name_char(c)) {
                fail(pos_, "unexpected character '" + display(text_.substr(index_, 1)) +
                               "' inside the bracketed unit symbol " + location(start) +
                               "; bracketed symbols are single names such as [degF] "
                               "or [degR]");
            }
            ++index_;
        }
        if (at_end()) {
            fail(pos_, "unterminated bracketed unit symbol " + location(start) +
                           "; close it with ']', e.g. [degF]");
        }
        if (index_ == start + 1) {
            fail(pos_, "empty bracketed unit symbol '[]' " + location(start) +
                           "; write a symbol such as [degF] or [degR]");
        }
        ++index_; // ']'
        return text_.substr(start, index_ - start);
    }

    std::string location(std::size_t offset) const {
        return "at character " + std::to_string(offset + 1) + " of unit '" +
               display(text_) + "'";
    }

    std::string describe_unexpected(std::size_t offset) const {
        const char c = text_[offset];
        if (c == '^') {
            return "exponents are not supported " + location(offset) +
                   "; write repeated factors instead, e.g. m.m for m^2";
        }
        if (c == '(' || c == ')') {
            return "parentheses are not supported " + location(offset) +
                   "; units are read left to right, e.g. mg/kg/h";
        }
        const std::string what = (c == '/' || c == '.')
                                     ? std::string("operator")
                                     : "character '" + display(text_.substr(offset, 1)) + "'";
        return "unexpected " + what + " " + location(offset);
    }

    // A temperature point must be the whole unit.  Checked on the source text,
    // before any cancellation, so "Cel/Cel", "1.Cel", "Cel/1" and "/Cel" are
    // all rejected.
    [[noreturn]] void fail_point_compound(std::string_view point) const {
        fail(pos_, "temperature point '" + display(point) +
                       "' cannot be part of the compound unit '" + display(text_) +
                       "' (not even with a leading '/', a factor '1' or factors that "
                       "would cancel); Cel and [degF] are positions on an offset scale, "
                       "so write f64[" + std::string(point) +
                       "] on its own, and use the ratio units K or [degR] for "
                       "differences, rates and products (e.g. [degR]/h)");
    }

    void apply_symbol(Unit& unit, std::string_view symbol, bool divide,
                      std::size_t offset, std::size_t terms) {
        if (symbol == "1") return;
        const Atom* atom = find_atom(symbol);
        if (atom == nullptr) {
            if (symbol.find_first_not_of("0123456789") == std::string_view::npos) {
                fail(pos_, "numeric factor '" + display(symbol) + "' " +
                               location(offset) +
                               " is not allowed in a unit; only '1' may appear, "
                               "put scale factors in the value instead");
            }
            fail(pos_, "unknown unit symbol '" + display(symbol) + "' " +
                           location(offset) + suggestion_for(symbol));
        }
        if (!atom->difference.empty() && (terms != 1 || divide || !at_end())) {
            fail_point_compound(symbol);
        }
        add_exponent(unit.symbols, std::string(symbol), divide ? -1 : 1, pos_);
    }

    std::string_view text_;
    Position pos_;
    std::size_t index_ = 0;
};

struct Analysis {
    Dimension dim;
    PrimeScale scale;
};

std::string dimension_text(const Dimension& d) {
    std::string out;
    auto part = [&out](const char* name, int e) {
        if (e == 0) return;
        if (!out.empty()) out += '.';
        out += name;
        if (e != 1) out += "^" + std::to_string(e);
    };
    part("mass", d.mass);
    part("length", d.length);
    part("temperature", d.temperature);
    part("time", d.time);
    return out.empty() ? "dimensionless" : out;
}

Analysis analyse(const Unit& unit) {
    Analysis r;
    for (const auto& [symbol, exponent] : unit.symbols) {
        const Atom& atom = *find_atom(symbol);
        r.dim.mass += atom.dim.mass * exponent;
        r.dim.time += atom.dim.time * exponent;
        r.dim.length += atom.dim.length * exponent;
        r.dim.temperature += atom.dim.temperature * exponent;
        r.scale.p2 += atom.scale.p2 * exponent;
        r.scale.p3 += atom.scale.p3 * exponent;
        r.scale.p5 += atom.scale.p5 * exponent;
    }
    return r;
}

std::string typed(const Unit& unit) { return "f64[" + unit_text(unit) + "]"; }

} // namespace

Unit parse_unit(std::string_view text, Position pos) {
    return UnitParser(text, pos).parse();
}

Unit combine_units(Unit left, const Unit& right, bool divide, Position pos) {
    if (is_affine_unit(left) || is_affine_unit(right)) {
        fail(pos, "cannot multiply or divide a temperature point; use K or [degR] for differences and rates");
    }
    for (const auto& [symbol, exponent] : right.symbols) {
        add_exponent(left.symbols, symbol, divide ? -exponent : exponent, pos);
    }
    return left;
}

bool is_affine_unit(const Unit& unit) {
    return point_atom(unit) != nullptr;
}

Unit difference_unit(const Unit& unit) {
    const Atom* atom = point_atom(unit);
    if (atom == nullptr) return unit;
    Unit out;
    out.symbols.emplace(std::string(atom->difference), 1);
    return out;
}

UnitConversion unit_conversion(const Unit& from, const Unit& to, Position pos,
                               bool from_absolute) {
    const Atom* from_point = point_atom(from);
    const Atom* to_point = point_atom(to);

    if (from_absolute) {
        if (to_point == nullptr) {
            fail(pos, "from_absolute converts an absolute temperature to a temperature "
                      "point, but the target " + typed(to) +
                      " is not a point; the target must be f64[Cel] "
                      "(Cel::from_absolute) or f64[[degF]] (DegF::from_absolute)");
        }
        if (from_point != nullptr) {
            fail(pos, std::string(to_point->constructor) +
                          " expects an absolute (ratio) temperature such as f64[K] or "
                          "f64[[degR]], but " + typed(from) +
                          " is already a temperature point; convert between points "
                          "with 'as " + typed(to) + "'");
        }
    }

    const Analysis a = analyse(from);
    const Analysis b = analyse(to);
    if (!(a.dim == b.dim)) {
        fail(pos, "cannot convert " + typed(from) + " (" + dimension_text(a.dim) +
                      ") to " + typed(to) + " (" + dimension_text(b.dim) +
                      "): the units measure different quantities; convert only "
                      "between compatible units (e.g. mg to g, mL/h to L/h) or "
                      "multiply/divide by a quantity carrying the missing units");
    }

    if (to_point != nullptr && from_point == nullptr && !from_absolute) {
        fail(pos, "cannot convert the ratio quantity " + typed(from) +
                      " to the temperature point " + typed(to) +
                      " with 'as': a ratio temperature is not a position on an offset "
                      "scale; to read it as an absolute temperature use the explicit "
                      "constructor " + std::string(to_point->constructor) + "(value)");
    }

    const std::optional<double> scale = exact_ratio(a.scale - b.scale);
    if (!scale) {
        fail(pos, "conversion from " + typed(from) + " to " + typed(to) +
                      " has a scale factor too extreme to compute as a single "
                      "correctly rounded ratio; simplify the units (cancel "
                      "repeated factors or use closer prefixes)");
    }

    // Offset in kelvin of the source origin minus the target origin, then
    // expressed in target units by dividing by the target scale.
    const Rational from_origin = from_point ? from_point->origin : Rational{};
    const Rational to_origin = to_point ? to_point->origin : Rational{};
    const auto shift = exact_ratio(PrimeScale{} - b.scale, from_origin - to_origin);
    if (!shift) {
        fail(pos, "conversion from " + typed(from) + " to " + typed(to) +
                      " has an offset too extreme to compute as a single correctly "
                      "rounded ratio; simplify the units (cancel repeated factors or "
                      "use closer prefixes)");
    }
    return UnitConversion{*scale, *shift};
}

double convert_unit_value(double value, double scale, double offset) {
    if (offset == 0.0) return value * scale;
    if (scale == 1.0) return value + offset;
    // Force the binary64 product to round before adding the origin shift.
    volatile double rounded = value * scale;
    return rounded + offset;
}

std::string unit_text(const Unit& unit) {
    std::string numerator;
    std::string denominator;
    for (const Atom& atom : kAtoms) { // kAtoms is listed in output order
        const auto it = unit.symbols.find(std::string(atom.symbol));
        if (it == unit.symbols.end()) continue;
        for (int i = 0; i < it->second; ++i) {
            if (!numerator.empty()) numerator += '.';
            numerator += atom.symbol;
        }
        for (int i = 0; i < -it->second; ++i) {
            denominator += '/';
            denominator += atom.symbol;
        }
    }
    return (numerator.empty() ? "1" : numerator) + denominator;
}

} // namespace salus
