// units.cpp - scaling-unit algebra for the Salus experimental compiler.
//
// Supported atoms (closed set, case-sensitive):
//   dimensionless : 1, %                     (% = 1/100)
//   mass          : ug, mg, g, kg
//   time          : ms, s, min, h            (min = 60 s, h = 3600 s)
//   length/volume : mm, cm, m, mL, L         (mL = 1e-6 m^3, L = 1e-3 m^3)
//
// Grammar of bracket contents (blanks around operators are ignored, but two
// symbols separated only by blanks are an error, never an implied product):
//   unit := [ '/' ] atom { ( '.' | '/' ) atom }
// Operators apply strictly left to right, so "mg/kg/h" == mg * kg^-1 * h^-1.
//
// Unit::symbols maps an atom's spelling to a non-zero exponent. Only identical
// spellings cancel (mg/g stays mg/g); "1" contributes nothing. parse_unit and
// combine_units are the only producers, so every stored symbol is a known atom
// with an exponent within +/-kMaxExponent.
//
// unit_text writes numerator atoms joined by '.' ("1" if none), then one "/sym"
// per negative power, ordered %, mass, length/volume, time: "mg/kg/h", "ug/mL",
// "mL/h", "1/h". The result round-trips through parse_unit.
//
// Every atom scale is 2^a 3^b 5^c relative to (g, s, m), so a conversion ratio
// is an exact rational num/den. It is returned as one correctly rounded
// division when num and den both fit in 53 bits; otherwise E_UNIT is reported.

#include "units.hpp"

#include <array>
#include <cstdint>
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

struct Dimension {
    int mass = 0;
    int time = 0;
    int length = 0;
    bool operator==(const Dimension&) const = default;
};

// Scale relative to (g, s, m) as 2^p2 * 3^p3 * 5^p5.
struct PrimeScale {
    long long p2 = 0;
    long long p3 = 0;
    long long p5 = 0;
};

struct Atom {
    std::string_view symbol;
    Dimension dim; // {mass, time, length}
    PrimeScale scale;
};

// Listed in unit_text output order: %, mass, length/volume, time.
// 100 = 2^2 5^2, 1000 = 2^3 5^3, 60 = 2^2 3 5, 3600 = 2^4 3^2 5^2.
constexpr std::array<Atom, 14> kAtoms{{
    {"%", {0, 0, 0}, {-2, 0, -2}},
    {"ug", {1, 0, 0}, {-6, 0, -6}},
    {"mg", {1, 0, 0}, {-3, 0, -3}},
    {"g", {1, 0, 0}, {0, 0, 0}},
    {"kg", {1, 0, 0}, {3, 0, 3}},
    {"mm", {0, 0, 1}, {-3, 0, -3}},
    {"cm", {0, 0, 1}, {-2, 0, -2}},
    {"m", {0, 0, 1}, {0, 0, 0}},
    {"mL", {0, 0, 3}, {-6, 0, -6}},
    {"L", {0, 0, 3}, {-3, 0, -3}},
    {"ms", {0, 1, 0}, {-3, 0, -3}},
    {"s", {0, 1, 0}, {0, 0, 0}},
    {"min", {0, 1, 0}, {2, 1, 1}},
    {"h", {0, 1, 0}, {4, 2, 2}},
}};

constexpr const char* kSupportedList =
    "1, %, ug, mg, g, kg, ms, s, min, h, mm, cm, m, mL, L";

const Atom* find_atom(std::string_view symbol) {
    for (const Atom& atom : kAtoms) {
        if (atom.symbol == symbol) return &atom;
    }
    return nullptr;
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
    static constexpr std::array<Hint, 16> kHints{{
        {"ml", "mL"}, {"ML", "mL"}, {"l", "L"}, {"mcg", "ug"},
        {"µg", "ug"}, {"μg", "ug"}, {"G", "g"}, {"KG", "kg"},
        {"Kg", "kg"}, {"hr", "h"}, {"hrs", "h"}, {"sec", "s"},
        {"mins", "min"}, {"MG", "mg"}, {"Mg", "mg"}, {"H", "h"},
    }};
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
            apply_symbol(unit, symbol, divide, start);

            skip_blanks();
            if (at_end()) return unit;
            const char c = peek();
            if (c == '.' || c == '/') {
                divide = c == '/';
                ++index_;
                continue;
            }
            if (is_symbol_char(c)) {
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

    std::string_view read_symbol() {
        const std::size_t start = index_;
        while (!at_end() && is_symbol_char(peek())) ++index_;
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

    void apply_symbol(Unit& unit, std::string_view symbol, bool divide,
                      std::size_t offset) {
        if (symbol == "1") return; // explicit dimensionless factor
        if (find_atom(symbol) == nullptr) {
            if (symbol.find_first_not_of("0123456789") == std::string_view::npos) {
                fail(pos_, "numeric factor '" + display(symbol) + "' " +
                               location(offset) +
                               " is not allowed in a unit; only '1' may appear, "
                               "put scale factors in the value instead");
            }
            fail(pos_, "unknown unit symbol '" + display(symbol) + "' " +
                           location(offset) + suggestion_for(symbol));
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
        r.scale.p2 += atom.scale.p2 * exponent;
        r.scale.p3 += atom.scale.p3 * exponent;
        r.scale.p5 += atom.scale.p5 * exponent;
    }
    return r;
}

// Exact num/den with one rounding, or nullopt if num or den exceeds 2^53
// (then the operands themselves would already be rounded).
std::optional<double> exact_ratio(const PrimeScale& s) {
    constexpr std::uint64_t kExactLimit = std::uint64_t{1} << 53;
    std::uint64_t num = 1;
    std::uint64_t den = 1;
    const std::array<std::pair<std::uint64_t, long long>, 3> parts{
        {{2, s.p2}, {3, s.p3}, {5, s.p5}}};
    for (const auto& [base, exp] : parts) {
        std::uint64_t& target = exp >= 0 ? num : den;
        for (long long i = 0; i < (exp >= 0 ? exp : -exp); ++i) {
            if (target > kExactLimit / base) return std::nullopt;
            target *= base;
        }
    }
    return static_cast<double>(num) / static_cast<double>(den);
}

} // namespace

Unit parse_unit(std::string_view text, Position pos) {
    return UnitParser(text, pos).parse();
}

Unit combine_units(Unit left, const Unit& right, bool divide, Position pos) {
    for (const auto& [symbol, exponent] : right.symbols) {
        add_exponent(left.symbols, symbol, divide ? -exponent : exponent, pos);
    }
    return left;
}

double conversion_factor(const Unit& from, const Unit& to, Position pos) {
    const Analysis a = analyse(from);
    const Analysis b = analyse(to);
    if (!(a.dim == b.dim)) {
        fail(pos, "cannot convert f64[" + unit_text(from) + "] (" +
                      dimension_text(a.dim) + ") to f64[" + unit_text(to) + "] (" +
                      dimension_text(b.dim) +
                      "): the units measure different quantities; convert only "
                      "between compatible units (e.g. mg to g, mL/h to L/h) or "
                      "multiply/divide by a quantity carrying the missing units");
    }
    const std::optional<double> factor =
        exact_ratio({a.scale.p2 - b.scale.p2, a.scale.p3 - b.scale.p3,
                     a.scale.p5 - b.scale.p5});
    if (!factor) {
        fail(pos, "conversion from f64[" + unit_text(from) + "] to f64[" +
                      unit_text(to) +
                      "] has a scale factor too extreme to compute as a single "
                      "correctly rounded ratio; simplify the units (cancel "
                      "repeated factors or use closer prefixes)");
    }
    return *factor;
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
