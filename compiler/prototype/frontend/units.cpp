// 단위 기호를 차원과 환산 계수로 해석하고 단위 사이의 곱, 나눗셈, 변환을 검사한다.
//
// 지원하는 단위 기호는 아래와 같고 대소문자를 구분한다.
//   무차원        : 1, %                     (% = 1/100)
//   질량          : ug, mg, g, kg
//   시간          : ns, ms, s, min, h            (min = 60 s, h = 3600 s)
//   길이/부피     : mm, cm, m, mL, L         (mL = 1e-6 m^3, L = 1e-3 m^3)
//   압력          : mm[Hg]                   (UCUM 2.2: 133322 g/(m·s²))
//   온도          : K, [degR]                비율 단위 ([degR] = 5/9 K)
//                   Cel, [degF]              오프셋 눈금의 점 단위
//   별칭          : mcg는 ug로 정규화한다.
//
// 온도 환산은 켈빈을 기준으로 UCUM이 정한 배율과 오프셋을 적용한다.
//   T[K] = 1   * T[Cel]  + 27315/100
//   T[K] = 5/9 * T[degF] + 45967/180         (= (T[degF] + 459.67) * 5/9)
//   1 [degR] = 5/9 K이며 오프셋은 0이다.
// 점 단위(Cel, [degF])는 단독으로만 쓸 수 있다. 상쇄되는 경우(Cel/Cel)라도
// 복합 단위의 일부가 될 수 없고, 앞에 '/'를 붙이거나
// 인수 '1' 옆에 쓸 수도 없다. combine_units는 점 피연산자를 거부한다.
// 온도의 비율, 곱, 차이에는 K 또는 [degR]을 사용한다.
//
// 대괄호 안에서 연산자 주변의 공백을 허용한다. 두 기호를 곱할 때는
// 아래 문법처럼 점을 명시한다. 공백만 두면 구문 오류가 난다.
//   unit   := [ '/' ] factor { ( '.' | '/' ) factor }
//   factor := symbol [ [ '+' | '-' ] digit { digit } ]
//   symbol := atom | '[' name ']' | 'mm[Hg]' ([degF] 같은 UCUM 기호의
//                                             대괄호 안에는 공백을 쓸 수 없다)
// 연산자는 엄격히 왼쪽에서 오른쪽으로 적용되므로 "mg/kg/h" == mg * kg^-1 * h^-1이다.
//
// Unit::symbols는 원자의 정규 철자(대괄호 원자는 대괄호를 유지한다)를
// 0이 아닌 지수에 대응시킨다. 같은 철자만 상쇄되며(mg/g는 mg/g로 남는다),
// "1"은 아무것도 기여하지 않는다. parse_unit과 combine_units만 값을 생성하므로
// 저장된 모든 기호는 지수가 +/-kMaxExponent 범위 안에 있는 알려진 원자이고,
// 점 원자는 항상 지수 1로 단독으로만 나타난다.
//
// unit_text는 분자 원자를 '.'으로 이어 쓰고(없으면 "1"), 이어서 음의 거듭제곱마다
// "/sym"을 하나씩 쓴다. 반복 출력이 입력 한도를 넘으면 지수를 붙인다.
// 순서는 %, 질량, 길이/부피, 압력, 온도, 시간이며 결과는 parse_unit과 왕복한다.
//
// 모든 원자 스케일은 (g, s, m, K)에 대해 아래 소인수들의 거듭제곱 곱이다.
// 변환 스케일과 두 UCUM 온도 원점에서 유도한 오프셋은 정확한 유리수다.
// 오프셋 유리수의 공통 인자도 먼저 소거하므로 단위 스케일로 나누는 것은
// 순수한 지수 연산이고 기약 분수를 정확히 알 수 있다. scale과
// offset은 각각 기약 분자와 분모가 모두 53비트에 들어가면 올바르게 반올림된
// 한 번의 나눗셈으로 반환되고, 그렇지 않으면 E_UNIT을
// 보고한다. 중간 binary64 연산은 수행하지 않는다.

#include "units.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace salus {
namespace {

constexpr const char* kCode = "E_UNIT";

// 비정상적인 복합 단위를 막는다.
constexpr std::size_t kMaxUnitTextLength = 256;
constexpr std::size_t kMaxTerms = 64;
constexpr int kMaxExponent = 64;

constexpr std::uint64_t kExactLimit = std::uint64_t{1} << 53;

// 단위의 차원은 기본 차원별 정수 지수와 같은 차원 안의 의미 종류 꼬리표(이슈 #39, CL-14)로 비교한다.
struct Dimension {
    int mass = 0;
    int time = 0;
    int length = 0;
    int temperature = 0;
    int absorbed_dose = 0;   // Gy, mGy (J/kg = m^2/s^2)
    int equivalent_dose = 0; // Sv, mSv, uSv (J/kg = m^2/s^2)
    int activity = 0;        // Bq, kBq, MBq (1/s)
    int frequency = 0;       // Hz, kHz (1/s)
    int hounsfield = 0;      // HU (무차원 1과 구별되는 임상 감쇠 척도)
    int suv = 0;             // SUV (PET 표준화 섭취 계수, 무차원 1·HU와 구별, CL-14)
    int z_eff = 0;           // Z_EFF (이중에너지 CT 유효 원자번호, 무차원 1·HU·SUV와 구별, CL-14)
    bool operator==(const Dimension&) const = default;
};

// 각 소인수의 (g, s, m, K) 기준 단위 환산 척도에 대한 지수다.
constexpr std::array<std::uint64_t, 6> kScalePrimes{2, 3, 5, 7, 89, 107};
using PrimeScale = std::array<long long, kScalePrimes.size()>;

PrimeScale operator-(PrimeScale a, const PrimeScale& b) {
    for (std::size_t i = 0; i < a.size(); ++i) a[i] -= b[i];
    return a;
}

// 컴파일 시점 오프셋 상수에만 쓰는 작은 정확한 유리수다.
struct Rational {
    long long num = 0;
    long long den = 1;
};

// 원점은 kelvin 단위의 작은 고정 UCUM 상수다. 그 차이는 분수를
// 약분하기 전에도 int64에 들어간다.
constexpr Rational operator-(Rational a, Rational b) {
    return {a.num * b.den - b.num * a.den, a.den * b.den};
}

// residual에 소인수들의 거듭제곱을 곱한 비율을 binary64 반올림 한 번으로 반환한다.
// 기존 2^53 제한을 적용하기 전에 모든 공약수를 소거한다.
std::optional<double> exact_ratio(PrimeScale scale, Rational residual = {1, 1}) {
    if (residual.num == 0) return 0.0;
    const auto gcd = std::gcd(residual.num, residual.den);
    std::uint64_t num = static_cast<std::uint64_t>(std::abs(residual.num) / gcd);
    std::uint64_t den = static_cast<std::uint64_t>(residual.den / gcd);
    for (std::size_t i = 0; i < scale.size(); ++i) {
        const auto base = kScalePrimes[i];
        while (num % base == 0) { num /= base; ++scale[i]; }
        while (den % base == 0) { den /= base; --scale[i]; }
    }
    for (std::size_t i = 0; i < scale.size(); ++i) {
        const auto base = kScalePrimes[i];
        auto& value = scale[i] >= 0 ? num : den;
        for (auto remaining = std::abs(scale[i]); remaining > 0; --remaining) {
            if (value > kExactLimit / base) return std::nullopt;
            value *= base;
        }
    }
    const double magnitude = static_cast<double>(num) / static_cast<double>(den);
    return residual.num < 0 ? -magnitude : magnitude;
}

struct Atom {
    std::string_view symbol;
    Dimension dim; // {질량, 시간, 길이, 온도}
    PrimeScale scale;
    Rational origin{};               // kelvin 단위이며, 비율 단위는 0이다.
    std::string_view difference{};   // 점 단위일 때만 비어 있지 않다.
    std::string_view constructor{};
};

// unit_text 출력 순서대로 나열한다: %, 질량, 길이/부피, 압력, 온도, 시간, 방사선량·방사능·주파수·HU·SUV·Z_EFF.
// Dimension은 {mass, time, length, temperature, absorbed_dose, equivalent_dose, activity, frequency, hounsfield, suv, z_eff}이다.
// 100 = 2^2 5^2, 1000 = 2^3 5^3, 60 = 2^2 3 5, 3600 = 2^4 3^2 5^2, 5/9 = 3^-2 5.
constexpr std::array<Atom, 33> kAtoms{{
    {"%", {0, 0, 0, 0, 0, 0, 0, 0, 0}, {-2, 0, -2}},
    {"ug", {1, 0, 0, 0, 0, 0, 0, 0, 0}, {-6, 0, -6}},
    {"mg", {1, 0, 0, 0, 0, 0, 0, 0, 0}, {-3, 0, -3}},
    {"g", {1, 0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0}},
    {"kg", {1, 0, 0, 0, 0, 0, 0, 0, 0}, {3, 0, 3}},
    {"mm", {0, 0, 1, 0, 0, 0, 0, 0, 0}, {-3, 0, -3}},
    {"cm", {0, 0, 1, 0, 0, 0, 0, 0, 0}, {-2, 0, -2}},
    {"m", {0, 0, 1, 0, 0, 0, 0, 0, 0}, {0, 0, 0}},
    {"mL", {0, 0, 3, 0, 0, 0, 0, 0, 0}, {-6, 0, -6}},
    {"L", {0, 0, 3, 0, 0, 0, 0, 0, 0}, {-3, 0, -3}},
    // UCUM 2.2 §44: 1 m[Hg] = 133.3220 kPa. 1 mm[Hg]는 2·7·89·107 g/(m·s²).
    {"mm[Hg]", {1, -2, -1, 0, 0, 0, 0, 0, 0}, {1, 0, 0, 1, 1, 1}},
    {"K", {0, 0, 0, 1, 0, 0, 0, 0, 0}, {0, 0, 0}},
    {"[degR]", {0, 0, 0, 1, 0, 0, 0, 0, 0}, {0, -2, 1}},
    {"Cel", {0, 0, 0, 1, 0, 0, 0, 0, 0}, {0, 0, 0}, {27315, 100}, "K", "Cel::from_absolute"},
    {"[degF]", {0, 0, 0, 1, 0, 0, 0, 0, 0}, {0, -2, 1}, {45967, 180}, "[degR]", "DegF::from_absolute"},
    {"ns", {0, 1, 0, 0, 0, 0, 0, 0, 0}, {-9, 0, -9}},
    {"ms", {0, 1, 0, 0, 0, 0, 0, 0, 0}, {-3, 0, -3}},
    {"s", {0, 1, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0}},
    {"min", {0, 1, 0, 0, 0, 0, 0, 0, 0}, {2, 1, 1}},
    {"h", {0, 1, 0, 0, 0, 0, 0, 0, 0}, {4, 2, 2}},
    // 같은 물리 차원(J/kg = m^2/s^2)의 흡수선량(Gy)과 등가선량(Sv)을 종류 꼬리표로 구별한다.
    {"mGy", {0, -2, 2, 0, 1, 0, 0, 0, 0}, {-3, 0, -3}},
    {"Gy", {0, -2, 2, 0, 1, 0, 0, 0, 0}, {0, 0, 0}},
    {"uSv", {0, -2, 2, 0, 0, 1, 0, 0, 0}, {-6, 0, -6}},
    {"mSv", {0, -2, 2, 0, 0, 1, 0, 0, 0}, {-3, 0, -3}},
    {"Sv", {0, -2, 2, 0, 0, 1, 0, 0, 0}, {0, 0, 0}},
    // 같은 물리 차원(1/s)의 방사능(Bq)과 주파수(Hz)를 종류 꼬리표로 구별한다.
    {"Bq", {0, -1, 0, 0, 0, 0, 1, 0, 0}, {0, 0, 0}},
    {"kBq", {0, -1, 0, 0, 0, 0, 1, 0, 0}, {3, 0, 3}},
    {"MBq", {0, -1, 0, 0, 0, 0, 1, 0, 0}, {6, 0, 6}},
    {"Hz", {0, -1, 0, 0, 0, 0, 0, 1, 0}, {0, 0, 0}},
    {"kHz", {0, -1, 0, 0, 0, 0, 0, 1, 0}, {3, 0, 3}},
    // 무차원 임상 척도(HU, SUV, Z_EFF)를 일반 무차원(1, %) 및 상호 간에 구별한다 (CL-14).
    {"HU", {0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0}, {0, 0, 0}},
    {"SUV", {0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0}, {0, 0, 0}},
    {"Z_EFF", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}, {0, 0, 0}},
}};

constexpr const char* kSupportedList =
    "1, %, ug, mg, g, kg, ns, ms, s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], "
    "mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF";

const Atom* find_atom(std::string_view symbol) {
    for (const Atom& atom : kAtoms) {
        if (atom.symbol == symbol) return &atom;
    }
    return nullptr;
}

// `unit`이 정확히 온도 점 단위이면 그 점 원자이고, 아니면 null이다.
const Atom* point_atom(const Unit& unit) {
    if (unit.symbols.size() != 1) return nullptr;
    const auto& [symbol, exponent] = *unit.symbols.begin();
    const Atom* atom = find_atom(symbol);
    return atom != nullptr && !atom->difference.empty() && exponent == 1 ? atom : nullptr;
}

// 메시지용으로 사용자 제공 텍스트를 출력 가능하고 길이 제한된 형태로 표현한다.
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
    // 임상 텍스트에서 흔히 보이는 대소문자 혼동과 철자다.
    struct Hint {
        std::string_view wrong;
        std::string_view right;
    };
    static constexpr Hint kHints[] = {
        {"ml", "mL"},         {"ML", "mL"},         {"l", "L"},
        {"µg", "ug"},         {"μg", "ug"},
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
        if (at_end()) return Unit{}; // 단독 스칼라

        Unit unit;
        bool divide = false;
        if (peek() == '/') { // 앞의 역수: "/h" == 1/h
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
            apply_factor(unit, symbol, divide, start, terms);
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

    static bool is_digit(char c) { return c >= '0' && c <= '9'; }

    // "µg" 같은 철자 오류가 알 수 없는 기호 힌트에 도달하도록
    // 비ASCII 바이트도 기호로 읽는다.
    static bool is_symbol_char(char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
               (u >= '0' && u <= '9') || c == '_' || c == '%' || u >= 0x80;
    }

    // [degF], [hnsf'U] 같은 UCUM 대괄호 이름 안에 허용되는 문자다.
    static bool is_bracket_name_char(char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
               (u >= '0' && u <= '9') || c == '_' || c == '\'' || u >= 0x80;
    }

    std::string_view read_symbol() {
        const std::size_t start = index_;
        if (!at_end() && peek() == '[') return read_bracketed(start);
        while (!at_end() && is_symbol_char(peek())) ++index_;
        // mm[Hg]에서 안쪽 대괄호는 같은 원자의 일부다. 떨어진 '['는
        // 별도 기호이며 인접 단위를 자동으로 곱하지 않는다.
        if (!at_end() && peek() == '[' && text_.substr(start, index_ - start) == "mm") {
            read_bracketed(index_);
            return text_.substr(start, index_ - start);
        }
        // 접미사가 등록된 원자에만 붙도록 한다. 다른 철자와 숫자 인자는
        // 예전처럼 기호 전체를 진단한다. `cc` 등 금지 약어 진단에도 같은 규칙을 쓴다.
        std::size_t suffix = index_;
        while (suffix > start && is_digit(text_[suffix - 1])) --suffix;
        const auto prefix = text_.substr(start, suffix - start);
        if (suffix < index_ &&
            (find_atom(prefix) || prefix == "mcg" || prefix == "mmHg" ||
             prefix == "cc" || prefix == "CC" || prefix == "U" || prefix == "u" ||
             prefix == "IU" || prefix == "Iu" || prefix == "iu")) {
            index_ = suffix;
        }
        return text_.substr(start, index_ - start);
    }

    // "[name]"을 양쪽 대괄호까지 포함해 정확히 읽는다. 내부의 공백은 결코
    // 건너뛰지 않으므로 "[ degF]"나 "[deg F]"는 [degF]가 아니라 오류다.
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
            return "caret exponents are not supported " + location(offset) +
                   "; write a trailing exponent or repeated factors, e.g. m2 or m.m";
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

    // 온도 점 단위는 단위 전체여야 한다. 상쇄 전에 소스 텍스트에서 검사하므로
    // "Cel/Cel", "1.Cel", "Cel/1", "/Cel"은
    // 모두 거부된다.
    [[noreturn]] void fail_point_compound(std::string_view point) const {
        fail(pos_, "temperature point '" + display(point) +
                       "' cannot be part of the compound unit '" + display(text_) +
                       "' (not even with a leading '/', a factor '1' or factors that "
                       "would cancel); Cel and [degF] are positions on an offset scale, "
                       "so write f64[" + std::string(point) +
                       "] on its own, and use the ratio units K or [degR] for "
                       "differences, rates and products (e.g. [degR]/h)");
    }

    const Atom& require_atom(std::string_view symbol, std::size_t offset) const {
        if (symbol == "cc") {
            fail(pos_, "forbidden unit abbreviation 'cc' " + location(offset) + "; use 'mL' instead");
        }
        if (symbol == "CC") {
            fail(pos_, "forbidden unit abbreviation 'CC' " + location(offset) + "; use 'mL' instead");
        }
        if (symbol == "U" || symbol == "u") {
            fail(pos_, "forbidden ISMP unit abbreviation '" + std::string(symbol) + "' " + location(offset) +
                           "; write an explicit UCUM unit instead (UCUM 'U' is enzyme katal umol/min, not insulin units)");
        }
        if (symbol == "IU" || symbol == "Iu" || symbol == "iu") {
            fail(pos_, "forbidden ISMP unit abbreviation '" + std::string(symbol) + "' " + location(offset) +
                           "; write an explicit UCUM unit instead");
        }
        const std::string_view canonical =
            symbol == "mcg" ? std::string_view("ug") :
            symbol == "mmHg" ? std::string_view("mm[Hg]") :
            symbol == "[hnsf'U]" ? std::string_view("HU") :
            symbol;
        const Atom* atom = find_atom(canonical);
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
        return *atom;
    }

    int read_exponent() {
        if (at_end() || (!is_digit(peek()) && peek() != '+' && peek() != '-')) return 1;
        const auto start = index_;
        const bool negative = peek() == '-';
        if (peek() == '+' || peek() == '-') ++index_;
        if (at_end() || !is_digit(peek()))
            fail(pos_, "a unit exponent sign must be followed by decimal digits " + location(start));
        int power = 0;
        while (!at_end() && is_digit(peek())) {
            power = power * 10 + (peek() - '0'); // 이전 반복에서 이미 ±kMaxExponent 이하다.
            if (power > kMaxExponent)
                fail(pos_, "unit exponent exceeds the supported range of +/-" + std::to_string(kMaxExponent) +
                           " " + location(start));
            ++index_;
        }
        return negative ? -power : power;
    }

    void apply_factor(Unit& unit, std::string_view symbol, bool divide, std::size_t offset, std::size_t terms) {
        if (symbol == "1") {
            skip_blanks();
            return;
        }
        const auto& atom = require_atom(symbol, offset);
        skip_blanks();
        const auto power_start = index_;
        const int power = read_exponent();
        skip_blanks();
        if (!atom.difference.empty() && power != 1)
            fail(pos_, "temperature point '" + display(symbol) + "' requires exponent 1 " + location(power_start));
        if (!atom.difference.empty() && (terms != 1 || divide || !at_end())) {
            fail_point_compound(symbol);
        }
        add_exponent(unit.symbols, std::string(atom.symbol), divide ? -power : power, pos_);
    }

    std::string_view text_;
    Position pos_;
    std::size_t index_ = 0;
};

struct Analysis {
    Dimension dim;
    std::map<std::string, int> opaque{}; // Opaque Quantity probe dimensions (__salus_q_<k>)
    PrimeScale scale{};
};

bool same_dimension(const Analysis& a, const Analysis& b) {
    return a.dim == b.dim && a.opaque == b.opaque;
}

std::string dimension_text(const Analysis& a) {
    const Dimension& d = a.dim;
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
    part("absorbed_dose", d.absorbed_dose);
    part("equivalent_dose", d.equivalent_dose);
    part("activity", d.activity);
    part("frequency", d.frequency);
    part("hounsfield", d.hounsfield);
    part("suv", d.suv);
    part("z_eff", d.z_eff);
    for (const auto& [sym, exp] : a.opaque) part(sym.c_str(), exp);
    return out.empty() ? "dimensionless" : out;
}

Analysis analyse(const Unit& unit) {
    Analysis r;
    for (const auto& [symbol, exponent] : unit.symbols) {
        const Atom* atom_ptr = find_atom(symbol);
        if (!atom_ptr) {
            if (exponent != 0) r.opaque[symbol] += exponent;
            continue;
        }
        const Atom& atom = *atom_ptr;
        r.dim.mass += atom.dim.mass * exponent;
        r.dim.time += atom.dim.time * exponent;
        r.dim.length += atom.dim.length * exponent;
        r.dim.temperature += atom.dim.temperature * exponent;
        r.dim.absorbed_dose += atom.dim.absorbed_dose * exponent;
        r.dim.equivalent_dose += atom.dim.equivalent_dose * exponent;
        r.dim.activity += atom.dim.activity * exponent;
        r.dim.frequency += atom.dim.frequency * exponent;
        r.dim.hounsfield += atom.dim.hounsfield * exponent;
        r.dim.suv += atom.dim.suv * exponent;
        r.dim.z_eff += atom.dim.z_eff * exponent;
        for (std::size_t i = 0; i < r.scale.size(); ++i)
            r.scale[i] += atom.scale[i] * exponent;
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
    if (!same_dimension(a, b)) {
        fail(pos, "cannot convert " + typed(from) + " (" + dimension_text(a) +
                      ") to " + typed(to) + " (" + dimension_text(b) +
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

    // 원본 원점에서 대상 원점을 뺀 kelvin 단위 오프셋을
    // 대상 스케일로 나누어 대상 단위로 나타낸다.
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

static PrimeScale integer_unit_prime_scale(const Unit& from, const Unit& to, Position pos,
                                            std::string_view prefix) {
    const Analysis source = analyse(from), target = analyse(to);
    if (!same_dimension(source, target)) fail(pos, std::string(prefix) + "the units measure different quantities");
    const Atom* from_point = point_atom(from);
    const Atom* to_point = point_atom(to);
    const Rational from_origin = from_point ? from_point->origin : Rational{};
    const Rational to_origin = to_point ? to_point->origin : Rational{};
    if ((from_origin - to_origin).num != 0)
        fail(pos, std::string(prefix) + "integer unit conversion cannot change the origin");
    return source.scale - target.scale;
}

static bool accumulate_prime_power(std::uint64_t& value, std::uint64_t prime, int count, std::uint64_t limit) {
    for (int remaining = count; remaining > 0; --remaining) {
        if (value > limit / prime) return false;
        value *= prime;
    }
    return true;
}

static std::uint64_t integer_unit_scale(const Unit& from, const Unit& to, Position pos,
                                        std::uint64_t limit, std::string_view type, IntegerUnitContext context) {
    const auto typed = [&](const Unit& unit) { return std::string(type) + "[" + unit_text(unit) + "]"; };
    const auto prefix = "cannot convert " + typed(from) + " to " + typed(to) +
        (context == IntegerUnitContext::Cast ? " with `as`: " : " in a duration literal: ");
    const PrimeScale scale = integer_unit_prime_scale(from, to, pos, prefix);
    for (const auto exponent : scale)
        if (exponent < 0) fail(pos, prefix + "integer unit conversion would divide and could lose a remainder");
    std::uint64_t factor = 1;
    for (std::size_t i = 0; i < scale.size(); ++i) {
        if (!accumulate_prime_power(factor, static_cast<std::uint64_t>(kScalePrimes[i]), scale[i], limit))
            return limit;
    }
    return factor;
}

static IntegerUnitRatio integer_unit_ratio(const Unit& from, const Unit& to, Position pos, std::string_view type) {
    const auto typed = [&](const Unit& unit) { return std::string(type) + "[" + unit_text(unit) + "]"; };
    const auto prefix = "cannot convert " + typed(from) + " to " + typed(to) + ": ";
    const PrimeScale scale = integer_unit_prime_scale(from, to, pos, prefix);
    constexpr std::uint64_t max_u64 = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t num = 1;
    std::uint64_t den = 1;
    bool num_overflow = false;
    bool den_overflow = false;
    for (std::size_t i = 0; i < scale.size(); ++i) {
        const auto prime = static_cast<std::uint64_t>(kScalePrimes[i]);
        if (scale[i] > 0) {
            if (!accumulate_prime_power(num, prime, scale[i], max_u64)) num_overflow = true;
        } else if (scale[i] < 0) {
            if (!accumulate_prime_power(den, prime, -scale[i], max_u64)) den_overflow = true;
        }
    }
    if ((num_overflow && (den > 1 || den_overflow)) || (den_overflow && num > 1))
        fail(pos, prefix + "integer unit conversion scale exceeds 64-bit range");
    IntegerUnitRatio ratio;
    ratio.num = num_overflow ? max_u64 : num;
    ratio.den = den_overflow ? max_u64 : den;
    ratio.overflow = num_overflow ? 1 : (den_overflow ? 2 : 0);
    return ratio;
}

std::int64_t i32_unit_scale(const Unit& from, const Unit& to, Position pos) {
    return static_cast<std::int64_t>(integer_unit_scale(from, to, pos, i32_unit_scale_limit, "i32", IntegerUnitContext::Cast));
}

std::uint64_t i64_unit_scale(const Unit& from, const Unit& to, Position pos, IntegerUnitContext context) {
    return integer_unit_scale(from, to, pos, i64_unit_scale_limit, "i64", context);
}

IntegerUnitRatio i32_unit_ratio(const Unit& from, const Unit& to, Position pos) {
    return integer_unit_ratio(from, to, pos, "i32");
}

IntegerUnitRatio i64_unit_ratio(const Unit& from, const Unit& to, Position pos) {
    return integer_unit_ratio(from, to, pos, "i64");
}

double convert_unit_value(double value, double scale, double offset) {
    if (offset == 0.0) return value * scale;
    if (scale == 1.0) return value + offset;
    // 원점 이동을 더하기 전에 binary64 곱이 반올림되도록 강제한다.
    volatile double rounded = value * scale;
    return rounded + offset;
}

// 분자가 없으면 1로 쓰고, 음수 지수는 기호마다 /를 붙여 뒤에 잇는다.
static std::pair<std::string, std::size_t> render_unit(const Unit& unit, bool compact) {
    std::string numerator;
    std::string denominator;
    std::size_t factors = 0;
    for (const Atom& atom : kAtoms) { // kAtoms는 출력 순서대로 나열되어 있다
        const auto it = unit.symbols.find(std::string(atom.symbol));
        if (it == unit.symbols.end()) continue;
        const int power = std::abs(it->second);
        std::string& side = it->second > 0 ? numerator : denominator;
        for (int i = 0; i < (compact ? 1 : power); ++i) {
            if (it->second < 0) side += '/';
            else if (!side.empty()) side += '.';
            side += atom.symbol;
            ++factors;
        }
        if (compact && power > 1) side += std::to_string(power);
    }
    for (const auto& [symbol, exp_val] : unit.symbols) {
        if (find_atom(symbol) != nullptr) continue;
        const int power = std::abs(exp_val);
        std::string& side = exp_val > 0 ? numerator : denominator;
        for (int i = 0; i < (compact ? 1 : power); ++i) {
            if (exp_val < 0) side += '/';
            else if (!side.empty()) side += '.';
            side += symbol;
            ++factors;
        }
        if (compact && power > 1) side += std::to_string(power);
    }
    if (numerator.empty()) ++factors;
    return {(numerator.empty() ? "1" : numerator) + denominator, factors};
}

std::string unit_text(const Unit& unit) {
    auto [expanded, factors] = render_unit(unit, false);
    if (expanded.size() <= kMaxUnitTextLength && factors <= kMaxTerms) return expanded;
    return render_unit(unit, true).first;
}

} // namespace salus
