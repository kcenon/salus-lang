// 프런트엔드와 MIR 내부 함수의 단위 시험이다. compiler/prototype/build의 목적 파일(main.o와 런타임 rt-*·san-rt-* 제외)과
// 링크해 헤더에 공개된 함수를 직접 부른다. 빌드와 실행은 tests/unit/test_frontend.py가 맡는다.
//
// 표의 행 하나가 사례 하나다: { id, 입력, 기대값, pins(무엇을 고정하는가), basis(근거) }.
// 기대값은 손으로 적은 리터럴이다. 불일치하면 "FAIL id: expected …, got …"과 고정 내용을 출력하고,
// 끝에 표마다 "이름: N passed"(실패가 있으면 ", M failed") 요약 줄을 쓴 뒤 실패가 있으면 1로 끝난다.
// 하네스는 요약 줄까지 정확히 대조하므로 표에서 사례가 빠지면 통과 건수가 달라져 실패한다.
//
// 문자열 기대값에서 진단은 CLI의 "행:열: [코드] 설명" 형식(경로 없음)으로 쓴다.

#include "analysis.hpp"
#include "cli_file.hpp"
#include "editor_text.hpp"
#include "format.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "modules.hpp"
#include "navigation.hpp"
#include "native_cell.hpp"
#include "native_object.hpp"
#include "pattern_coverage.hpp"
#include "project.hpp"
#include "reload_interface.hpp"
#include "replay_fingerprint.hpp"
#include "scalar_io.hpp"
#include "schedule_path.hpp"
#include "spatial.hpp"
#include "syntax.hpp"
#include "trace_hit.hpp"
#include "trace_links.hpp"
#include "units.hpp"
// reload_interface.hpp의 Function 선언은 AST 형식을 가리킨다.
#include "mir.hpp"
#include "mir_breakpoints.hpp"
#include "mir_verify.hpp"
#include "cpu_job_pool.hpp"
#include "../../runtime/abi/salus_rt_pool.h"
#include "../fuzz/valid_programs.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfenv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

using namespace std::string_view_literals;

namespace {

using salus::Diagnostic;
using salus::Position;

// ── 출력 도우미 ───────────────────────────────────────────────────────────────

// 실패 메시지를 한 줄로 읽히게 한다. 유효한 UTF-8의 비ASCII는 그대로 두고, 그 밖의 바이트는 \xHH로 쓴다.
std::string show(std::string_view text) {
    const bool utf8 = salus::valid_utf8(text);
    std::string out = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (byte < 0x20 || byte == 0x7f || (byte >= 0x80 && !utf8)) {
            char escape[8];
            std::snprintf(escape, sizeof escape, "\\x%02x", static_cast<unsigned>(byte));
            out += escape;
        } else {
            out += c;
        }
    }
    return out + '"';
}

std::string diagnostic(const Diagnostic& d) {
    return std::to_string(d.pos.line) + ':' + std::to_string(d.pos.column) + ": [" + d.code + "] " + d.message;
}

// 시험 대상이 던진 예외도 비교할 수 있는 문자열로 바꾼다. 예상하지 못한 예외도 그 사례의 실패로만 남긴다.
template <typename F>
std::string attempt(F&& body) {
    try {
        return body();
    } catch (const Diagnostic& d) {
        return diagnostic(d);
    } catch (const salus::coop::ScheduleMismatch& e) {
        return std::string("ScheduleMismatch: ") + e.what();
    } catch (const std::invalid_argument& e) {
        return std::string("invalid_argument: ") + e.what();
    } catch (const std::exception& e) {
        return std::string("exception: ") + e.what();
    }
}

std::string yes(bool value) { return value ? "true" : "false"; }

std::string describe_return(salus::EntryOutcome outcome) {
    switch (outcome.kind) {
        case salus::EntryKind::Unit: return "return unit";
        case salus::EntryKind::I32: return "return " + std::to_string(outcome.value);
        case salus::EntryKind::Checked:
            return "return Result<void>:" + std::string(outcome.value == 0 ? "ok" : "err") +
                   " status=" + std::to_string(outcome.status());
    }
    return "unknown return kind";
}

int g_failures = 0;

class Table {
public:
    Table(const char* name, const char* basis) : name_(name), basis_(basis) {}
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;
    ~Table() {
        std::cout << name_ << ": " << passed_ << " passed";
        if (failed_) std::cout << ", " << failed_ << " failed";
        std::cout << '\n';
    }

    // basis를 주지 않으면 표의 근거를 쓴다.
    void check(std::string_view id, std::string_view pins, std::string_view expected, std::string_view actual,
               const char* basis = nullptr) {
        if (expected == actual) {
            ++passed_;
            return;
        }
        ++failed_;
        ++g_failures;
        std::cout << "FAIL " << id << ": expected " << show(expected) << ", got " << show(actual) << '\n'
                  << "  pins: " << pins << '\n' << "  basis: " << (basis ? basis : basis_) << '\n';
    }

private:
    const char* name_;
    const char* basis_;
    int passed_ = 0, failed_ = 0;
};

// 입력이 람다 안에 있는 행이다. 작은 함수 여럿을 한 표에서 다룰 때 쓴다.
struct Probe {
    const char* id;
    std::string (*actual)();
    std::string_view expected;
    const char* pins;
    const char* basis;
};

template <std::size_t N>
void run_probes(const char* name, const Probe (&rows)[N]) {
    Table table(name, "행마다 basis");
    for (const Probe& row : rows) table.check(row.id, row.pins, row.expected, attempt(row.actual), row.basis);
}

// ── 근거 ─────────────────────────────────────────────────────────────────────

constexpr const char* kNumberBasis =
    "compiler/prototype/scalar_io.cpp:13-19 (format_number: |v| < 1e15인 정확한 정수는 소수부 없이, 그 밖은 왕복이 보장되는 "
    "최단 %g 일반형, 로캘 무관)";
constexpr const char* kI32Basis = "docs/usage.md#부호-있는-32비트-정수로-계산하기, compiler/prototype/i32.hpp";
constexpr const char* kAuditBasis = "compiler/prototype/scalar_io.cpp:49 (audit_line), compiler/prototype/trace_hit.hpp:14";
constexpr const char* kReadLineBasis = "docs/usage.md#실행-중-표준-입력에서-읽기 (475행: LF와 그 앞 CR 보존, EOF는 \"\")";
constexpr const char* kUtf8Basis = "RFC 3629 4절 (docs/usage.md:475가 인용), compiler/prototype/scalar_io.cpp:102";
constexpr const char* kTextBasis = "docs/usage.md:492 (text::field·field_count·byte_len·contains_only 표)";
constexpr const char* kUnitBasis = "compiler/prototype/units.cpp:1 (지원 기호·단위 문법·unit_text 순서), spec/grammar.ebnf:116";
constexpr const char* kConversionBasis =
    "docs/02-syntax.md:102 (배율은 x×c, 원점이 다르면 x×c+d, [degF]→Cel은 c=5/9·d=−160/9), docs/03-safety.md 3.5";
constexpr const char* kScheduleBasis =
    "compiler/prototype/schedule_path.hpp:21 (정규형 v1.TASK/WIDTH), docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기";
constexpr const char* kExploreBasis = "compiler/prototype/schedule_path.hpp:31 (prefix 재생 뒤 가장 작은 ready id, 사전순 깊이 우선)";
constexpr const char* kFingerprintBasis =
    "compiler/prototype/replay_fingerprint.hpp, docs/usage.md:1237 (소비한 입력의 길이와 해시, CRLF 반영)";
constexpr const char* kProjectBasis = "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기, spec/diagnostics.md:38";
constexpr const char* kRecoveryBasis = "docs/usage.md#여러-진단을-한-번에-확인하기, compiler/prototype/syntax.hpp:277";
constexpr const char* kExprBasis = "spec/grammar.ebnf (식 우선순위), compiler/prototype/syntax.hpp:92 (Expr 종류)";
constexpr const char* kEditorBasis = "compiler/prototype/editor_text.hpp:11 (스칼라 열 → UTF-16 열), spec/diagnostics.md:22";
constexpr const char* kHitBasis = "compiler/prototype/trace_hit.hpp:3 (적중 줄 형식), spec/diagnostics.md:57";
constexpr const char* kSyntaxBasis = "compiler/prototype/syntax.hpp (인라인 판별 함수)";
constexpr const char* kReloadBasis = "docs/usage.md#디버깅-중-함수-본문-바꾸기, compiler/prototype/reload_interface.hpp:11";
constexpr const char* kFormatBasis = "compiler/prototype/format.hpp:10 (원문 바이트 구간과 배치 역할)";

// ── format_number ───────────────────────────────────────────────────────────

constexpr double kInf = std::numeric_limits<double>::infinity();

struct NumberRow {
    const char* id;
    double input;
    const char* expected;
    const char* pins;
};

constexpr NumberRow kNumbers[] = {
    {"num-zero", 0.0, "0", "0은 소수부 없이 쓴다"},
    {"num-negative-zero", -0.0, "0", "음의 0도 \"0\"으로 정규화한다(flip_xy 등에서 생김)"},
    {"num-integer", 100.0, "100", "정확한 정수는 소수점 없이 쓴다"},
    {"num-negative-integer", -7.0, "-7", "음의 정수도 소수점 없이 쓴다"},
    {"num-integer-below-1e15", 999999999999999.0, "999999999999999", "|v| < 1e15인 정수는 고정 소수점 정수로 쓴다"},
    {"num-integer-at-1e15", 1e15, "1e+15",
     "|v| >= 1e15이면 정수도 고정 소수점 정수 규칙을 벗어나 최단 왕복 %g 표기를 쓴다. 1e15는 한 자리로 왕복해 지수 표기다"},
    {"num-negative-at-1e15", -1e15, "-1e+15", "음수도 같은 경계(|v| >= 1e15)에서 최단 왕복 %g 표기로 바뀐다"},
    {"num-integer-2pow53", 9007199254740992.0, "9007199254740992",
     "1e15 이상 정수라도 왕복에 필요한 유효 숫자(16자리)가 지수(15)보다 많으면 %g가 지수 없이 쓴다"},
    {"num-large-17-digits", 123456789012345678.0, "1.2345678901234568e+17", "왕복에 17자리가 필요한 큰 수"},
    {"num-tenth", 0.1, "0.1", "0.1은 최단 왕복 표기 한 자리다"},
    {"num-third", 1.0 / 3.0, "0.3333333333333333", "1/3은 16자리로 왕복한다"},
    {"num-sum-rounding", 0.1 + 0.2, "0.30000000000000004", "0.1+0.2는 17자리가 있어야 왕복한다"},
    {"num-half-negative", -2.5, "-2.5", "음의 소수"},
    {"num-mixed", 12345.678, "12345.678", "정수부와 소수부가 함께 있는 수"},
    {"num-small-fixed", 1e-4, "0.0001", "1e-4까지는 고정 소수점이다"},
    {"num-small-exponent", 1e-5, "1e-05", "1e-5부터 지수 표기이며 지수는 두 자리 이상이다"},
    {"num-min-normal", 2.2250738585072014e-308, "2.2250738585072014e-308", "최소 정규 수"},
    {"num-min-subnormal", 5e-324, "5e-324", "최소 비정규 수(libc++ 언더플로 failbit에도 왕복으로 인정)"},
    {"num-subnormal-shortest", 4.9406564584124654e-320, "4.9407e-320", "비정규 수는 정밀도가 낮아 더 짧은 표기로 왕복한다"},
    {"num-max-finite", 1.7976931348623157e308, "1.7976931348623157e+308", "최대 유한값"},
    {"num-positive-infinity", kInf, "inf", "양의 무한대"},
    {"num-negative-infinity", -kInf, "-inf", "음의 무한대"},
    {"num-nan", std::numeric_limits<double>::quiet_NaN(), "nan", "NaN"},
    {"num-neg-nan", -std::numeric_limits<double>::quiet_NaN(), "nan", "음수 부호 NaN도 nan으로 정규화한다 [CL-69]"},
    {"num-payload-nan", std::bit_cast<double>(0xfff8'0000'0000'0042ull), "nan", "비정규 페이로드 NaN도 nan으로 정규화한다 [CL-69]"},
};

void test_format_number() {
    Table table("format_number", kNumberBasis);
    for (const NumberRow& row : kNumbers) table.check(row.id, row.pins, row.expected, salus::format_number(row.input));
    table.check("num-point", "좌표 셋을 각각 format_number로 쓰고 mm를 붙인다(음의 0 포함)",
                "Point3<Ras>(1.5 mm, 0 mm, 1e+20 mm)",
                salus::format_point("Point3<Ras>", {1.5, -0.0, 1e20}));
}

struct FloatBoundRow {
    const char* id;
    double left, right;
    bool minimum;
    std::uint64_t expected;
    const char* pins;
};

constexpr auto positive_zero_bits = std::uint64_t{0};
constexpr auto negative_zero_bits = std::uint64_t{1} << 63;
constexpr auto quiet_nan_bits = std::uint64_t{0x7ff8000000000000};
constexpr FloatBoundRow kFloatBounds[] = {
    {"min-positive-zero", 0.0, 0.0, true, positive_zero_bits, "두 양의 0은 양의 0이다"},
    {"min-left-negative-zero", -0.0, 0.0, true, negative_zero_bits, "왼쪽 음의 0을 선택한다"},
    {"min-right-negative-zero", 0.0, -0.0, true, negative_zero_bits, "오른쪽 음의 0을 선택한다"},
    {"min-negative-zero", -0.0, -0.0, true, negative_zero_bits, "두 음의 0은 음의 0이다"},
    {"max-positive-zero", 0.0, 0.0, false, positive_zero_bits, "두 양의 0은 양의 0이다"},
    {"max-left-negative-zero", -0.0, 0.0, false, positive_zero_bits, "오른쪽 양의 0을 선택한다"},
    {"max-right-negative-zero", 0.0, -0.0, false, positive_zero_bits, "왼쪽 양의 0을 선택한다"},
    {"max-negative-zero", -0.0, -0.0, false, negative_zero_bits, "두 음의 0은 음의 0이다"},
    {"min-left-nan", -salus::quiet_nan, 4.0, true, quiet_nan_bits, "왼쪽 NaN을 정규화한다"},
    {"min-right-nan", 4.0, salus::quiet_nan, true, quiet_nan_bits, "오른쪽 NaN을 정규화한다"},
    {"max-left-nan", salus::quiet_nan, 4.0, false, quiet_nan_bits, "왼쪽 NaN을 정규화한다"},
    {"max-right-nan", 4.0, -salus::quiet_nan, false, quiet_nan_bits, "오른쪽 NaN을 정규화한다"},
};

void test_float_bounds() {
    Table table("float_bounds", "docs/03-safety.md §3.3, compiler/prototype/float_bounds.hpp");
    for (const FloatBoundRow& row : kFloatBounds) {
        const double actual = salus::float_bound(row.left, row.right, row.minimum);
        table.check(row.id, row.pins, std::to_string(row.expected), std::to_string(std::bit_cast<std::uint64_t>(actual)));
    }
}

// ── i32 ─────────────────────────────────────────────────────────────────────

struct DecimalRow {
    const char* id;
    std::string_view input;
    bool expected;
    const char* pins;
};

constexpr DecimalRow kDecimals[] = {
    {"dec-zero", "0", true, "숫자 하나"},
    {"dec-leading-zeros", "007", true, "앞의 0을 허용한다(값 판정은 parse_i32_literal이 한다)"},
    {"dec-beyond-i32", "2147483648", true, "범위는 보지 않는다"},
    {"dec-empty", "", false, "빈 문자열은 정수가 아니다"},
    {"dec-minus", "-1", false, "부호는 별도 토큰이다"},
    {"dec-plus", "+1", false, "더하기 부호도 받지 않는다"},
    {"dec-separator", "1_000", false, "자릿수 구분자를 받지 않는다"},
    {"dec-space", " 1", false, "공백을 받지 않는다"},
    {"dec-exponent", "1e3", false, "지수 표기는 정수가 아니다"},
    {"dec-arabic-indic", "\xd9\xa1", false, "ASCII 밖의 숫자(U+0661)는 받지 않는다"},
};

struct LiteralRow {
    const char* id;
    std::string_view digits;
    bool negative;
    const char* expected;
    const char* pins;
};

constexpr LiteralRow kLiterals[] = {
    {"lit-max", "2147483647", false, "2147483647", "양수 최댓값"},
    {"lit-min", "2147483648", true, "-2147483648", "부호를 따로 받아 INT32_MIN을 정확히 읽는다"},
    {"lit-over-max", "2147483648", false, "4:9: [E_TYPE] i32 literal is out of range [-2147483648, 2147483647]",
     "양수 최댓값 + 1은 E_TYPE이고 위치는 호출자가 준 리터럴 위치다"},
    {"lit-under-min", "2147483649", true, "4:9: [E_TYPE] i32 literal is out of range [-2147483648, 2147483647]",
     "음수 최솟값 - 1도 범위 밖이다"},
    {"lit-huge", "99999999999999999999", false, "4:9: [E_TYPE] i32 literal is out of range [-2147483648, 2147483647]",
     "64비트도 넘는 자릿수에서 호스트 넘침 없이 범위 오류다"},
    {"lit-leading-zeros", "00012", false, "12", "앞의 0은 값에 영향이 없다"},
    {"lit-decimal-separators", "21__47_483_647_", false, "2147483647", "십진 리터럴의 구분자를 건너뛴다"},
    {"lit-hex-min", "0x8000_0000_", true, "-2147483648", "같은 부호 있는 범위를 16진수에 적용한다"},
    {"lit-bin-digits", "0b10__0101_", false, "37", "2진수의 연속·말미 구분자를 건너뛴다"},
    {"lit-hex-over-max", "0xffff_ffff", false, "4:9: [E_TYPE] i32 literal is out of range [-2147483648, 2147483647]",
     "부호 있는 타입에서도 16진 철자를 비트 패턴으로 재해석하지 않는다"},
    {"lit-empty", "", false, "4:9: [E_TYPE] i32 literal must be an integer written in decimal, hexadecimal or binary", "빈 자릿수는 E_TYPE이다"},
};

struct ArithmeticRow {
    const char* id;
    char op;
    std::int32_t left, right;
    const char* expected;
    const char* pins;
};

constexpr std::int32_t kMin = std::numeric_limits<std::int32_t>::min();
constexpr std::int32_t kMax = std::numeric_limits<std::int32_t>::max();

constexpr ArithmeticRow kArithmetic[] = {
    {"i32-add", '+', 2, 3, "5", "범위 안의 덧셈"},
    {"i32-add-overflow", '+', kMax, 1, "5:6: [E_RUNTIME] i32 overflow in `+`", "최댓값 + 1은 감싸지 않고 E_RUNTIME이다"},
    {"i32-sub-overflow", '-', kMin, 1, "5:6: [E_RUNTIME] i32 overflow in `-`", "최솟값 - 1도 넘침이다"},
    {"i32-mul-overflow", '*', 65536, 32768, "5:6: [E_RUNTIME] i32 overflow in `*`", "2^16 × 2^15 = 2^31은 넘친다"},
    {"i32-mul-min", '*', -65536, 32768, "-2147483648", "-2^31은 표현할 수 있다"},
    {"i32-div-truncates", '/', 7, -2, "-3", "나눗셈은 0 쪽으로 버린다"},
    {"i32-div-zero", '/', 1, 0, "5:6: [E_RUNTIME] i32 division by zero", "0으로 나누면 E_RUNTIME이다"},
    {"i32-div-min-by-minus-one", '/', kMin, -1, "5:6: [E_RUNTIME] i32 overflow in `/`", "최솟값 / -1은 `/` 넘침이다"},
    {"i32-rem-sign", '%', -7, 3, "-1", "나머지는 버림 나눗셈의 나머지라 왼쪽 부호를 따른다"},
    {"i32-rem-zero", '%', 7, 0, "5:6: [E_RUNTIME] i32 division by zero", "0으로 나머지를 구하면 `/`와 같은 E_RUNTIME이다"},
    {"i32-rem-min-by-minus-one", '%', kMin, -1, "5:6: [E_RUNTIME] i32 overflow in `%`", "최솟값 % -1은 `/`와 같이 넘침이다"},
    {"i32-rem-min-by-two", '%', kMin, 2, "0", "최솟값의 다른 나머지는 넘치지 않는다"},
    {"i32-unsupported-op", '^', 7, 2, "exception: eval_i32: unsupported operator '^'",
     "지원하지 않는 연산자는 진단이 아니라 내부 오류(logic_error)다"},
};

void test_i32() {
    Table table("i32", kI32Basis);
    for (const DecimalRow& row : kDecimals)
        table.check(row.id, row.pins, yes(row.expected), yes(salus::is_decimal_integer(row.input)));
    for (const LiteralRow& row : kLiterals)
        table.check(row.id, row.pins, row.expected, attempt([&] {
                        return std::to_string(salus::parse_i32_literal(row.digits, row.negative, {4, 9, 0}));
                    }));
    for (const ArithmeticRow& row : kArithmetic)
        table.check(row.id, row.pins, row.expected, attempt([&] {
                        return std::to_string(salus::eval_i32(row.op, row.left, row.right, {5, 6, 0}));
                    }));
    const auto range = [](const salus::I32Range& r) { return r.text() + " count " + std::to_string(r.count()); };
    table.check("range-exclusive", "a..b는 b를 빼고 센다", "1..5 count 4", range(salus::I32Range::bounded(1, 5, false)));
    table.check("range-inclusive", "a..=b는 b를 포함한다", "1..=5 count 5", range(salus::I32Range::bounded(1, 5, true)));
    table.check("range-empty", "역순 범위의 개수는 0이다", "5..1 count 0", range(salus::I32Range::bounded(5, 1, false)));
    table.check("range-inclusive-max", "끝이 INT32_MAX인 포함 범위도 배타적 끝 2^31을 넓은 정수로 보관한다",
                "2147483646..=2147483647 count 2 past 2147483648", [] {
                    const auto r = salus::I32Range::bounded(kMax - 1, kMax, true);
                    return r.text() + " count " + std::to_string(r.count()) + " past " + std::to_string(r.past);
                }());
}

// ── 감사 줄·줄 읽기·UTF-8·text:: ───────────────────────────────────────────

struct EscapeRow {
    const char* id;
    std::string_view input;
    std::string_view expected;
    const char* pins;
};

constexpr EscapeRow kAudit[] = {
    {"audit-plain", "dose", "audit:dose\n", "평범한 라벨은 그대로 쓰고 LF로 끝낸다"},
    {"audit-backslash", "a\\b", "audit:a\\\\b\n", "역슬래시는 두 번 쓴다"},
    {"audit-controls", "a\nb\tc\x7f", "audit:a\\u000ab\\u0009c\\u007f\n", "제어 문자와 DEL은 \\u00XX로 쓴다(한 줄 유지)"},
    {"audit-nul", "a\0b"sv, "audit:a\\u0000b\n", "NUL도 이스케이프한다"},
    {"audit-unicode-breaks", "x\xc2\x85y\xe2\x80\xa8z\xe2\x80\xa9", "audit:x\\u0085y\\u2028z\\u2029\n",
     "U+0085·U+2028·U+2029는 줄 끝으로 읽히지 않게 \\u로 쓴다"},
    {"audit-korean-quote", "투여 \"완료\"", "audit:투여 \"완료\"\n", "한글과 큰따옴표는 그대로 둔다"},
    {"audit-invalid-utf8", "\xff", "audit:\xff\n", "잘못된 UTF-8 바이트는 손대지 않는다"},
};

struct LinesRow {
    const char* id;
    std::string_view input;
    const char* expected;  // 줄마다 ok|bad:"내용", 마지막은 EOF에서의 결과
    const char* pins;
};

constexpr LinesRow kLines[] = {
    {"line-crlf", "ACK\r\nB", "ok:\"ACK\\r\\n\" ok:\"B\" ok:\"\"",
     "CRLF의 CR을 보존하고, 마지막 줄은 LF 없이, 그 뒤 EOF는 빈 문자열(성공)이다"},
    {"line-blank", "\n\n", "ok:\"\\n\" ok:\"\\n\" ok:\"\"", "빈 줄은 \"\\n\"이다"},
    {"line-lone-cr", "a\rb\n", "ok:\"a\\rb\\n\" ok:\"\"", "CR 단독은 줄 끝이 아니다"},
    {"line-invalid-utf8", "\xff\nok\n", "bad:\"\\xff\\n\" ok:\"ok\\n\" ok:\"\"",
     "잘못된 UTF-8 줄은 실패로 알리되 다음 줄은 계속 읽을 수 있다"},
    {"line-empty-input", "", "ok:\"\"", "빈 입력의 첫 읽기는 EOF의 빈 문자열이다"},
};

std::string read_lines(std::string_view input) {
    std::istringstream stream{std::string(input)};
    std::string out, line;
    for (int i = 0; i < 8; ++i) {
        const bool ok = salus::read_text_line(stream, line);
        if (!out.empty()) out += ' ';
        out += (ok ? "ok:" : "bad:") + show(line);
        if (line.empty()) break;
    }
    return out;
}

struct Utf8Row {
    const char* id;
    std::string_view input;
    bool expected;
    const char* pins;
};

constexpr Utf8Row kUtf8[] = {
    {"utf8-empty", "", true, "빈 문자열은 유효하다"},
    {"utf8-korean-emoji", "한😀", true, "3바이트·4바이트 스칼라"},
    {"utf8-nul", "\0"sv, true, "NUL은 유효한 스칼라다"},
    {"utf8-min-3byte", "\xe0\xa0\x80", true, "U+0800은 3바이트 최소값이다"},
    {"utf8-max-scalar", "\xf4\x8f\xbf\xbf", true, "U+10FFFF는 유효하다"},
    {"utf8-overlong-2byte", "\xc0\x80", false, "과대 길이 2바이트(C0)를 거부한다"},
    {"utf8-overlong-3byte", "\xe0\x9f\xbf", false, "과대 길이 3바이트를 거부한다"},
    {"utf8-surrogate", "\xed\xa0\x80", false, "서로게이트 U+D800을 거부한다"},
    {"utf8-beyond-max", "\xf4\x90\x80\x80", false, "U+10FFFF를 넘는 값을 거부한다"},
    {"utf8-truncated", "a\xe2\x82", false, "잘린 시퀀스를 거부한다"},
    {"utf8-lone-continuation", "\x80", false, "후속 바이트 단독을 거부한다"},
    {"utf8-ff", "\xff", false, "0xFF는 어떤 시퀀스도 시작하지 않는다"},
};

void test_scalar_text() {
    Table table("scalar_text", kAuditBasis);
    for (const EscapeRow& row : kAudit) table.check(row.id, row.pins, row.expected, salus::audit_line(row.input));
    for (const LinesRow& row : kLines)
        table.check(row.id, row.pins, row.expected, read_lines(row.input), kReadLineBasis);
    for (const Utf8Row& row : kUtf8)
        table.check(row.id, row.pins, yes(row.expected), yes(salus::valid_utf8(row.input)), kUtf8Basis);
}

constexpr Probe kTextFunctions[] = {
    {"field-first", [] { return std::string(salus::text_field("a,b,,c", ",", 0)); }, "a", "0번 필드", kTextBasis},
    {"field-empty-middle", [] { return std::string(salus::text_field("a,b,,c", ",", 2)); }, "", "빈 필드를 보존한다", kTextBasis},
    {"field-last", [] { return std::string(salus::text_field("a,b,,c", ",", 3)); }, "c", "마지막 필드", kTextBasis},
    {"field-trailing-empty", [] { return std::string(salus::text_field("a,", ",", 1)) + "|"; }, "|",
     "구분자로 끝나면 마지막 빈 필드가 있다", kTextBasis},
    {"field-out-of-range", [] { return std::string(salus::text_field("a,b", ",", 2)) + "|"; }, "|",
     "범위 밖 첨자는 빈 문자열이다", kTextBasis},
    {"field-negative", [] { return std::string(salus::text_field("a,b", ",", -1)) + "|"; }, "|",
     "음수 첨자는 빈 문자열이다", kTextBasis},
    {"field-multibyte-separator", [] { return std::string(salus::text_field("k::v::w", "::", 1)); }, "v",
     "구분자는 여러 바이트 리터럴이다", kTextBasis},
    {"field-empty-separator", [] {
         return std::string(salus::text_field("a,b", "", 0)) + "|" + std::string(salus::text_field("a,b", "", 1));
     }, "a,b|", "빈 구분자에서는 원문 전체가 0번 필드 하나다", kTextBasis},
    {"count-fields", [] { return std::to_string(salus::text_field_count("a,b,,c", ",")); }, "4", "빈 필드도 센다", kTextBasis},
    {"count-empty-text", [] { return std::to_string(salus::text_field_count("", ",")); }, "1", "빈 원문도 필드 하나다", kTextBasis},
    {"count-empty-separator", [] { return std::to_string(salus::text_field_count("a,b", "")); }, "1",
     "빈 구분자는 원문 전체가 필드 하나다", kTextBasis},
    {"count-non-overlapping", [] { return std::to_string(salus::text_field_count("aaa", "aa")); }, "2",
     "구분자는 겹치지 않게 앞에서부터 찾는다", kTextBasis},
    {"byte-len-korean", [] { return std::to_string(salus::text_byte_len("한a")); }, "4", "UTF-8 바이트 수다", kTextBasis},
    {"contains-only-yes", [] { return yes(salus::text_contains_only("GATTACA", "ACGT")); }, "true",
     "모든 스칼라가 집합에 있으면 참", kTextBasis},
    {"contains-only-no", [] { return yes(salus::text_contains_only("GATTAXA", "ACGT")); }, "false",
     "집합 밖 문자가 하나라도 있으면 거짓", kTextBasis},
    {"contains-only-empty", [] { return yes(salus::text_contains_only("", "ACGT")); }, "true",
     "허용 집합이 올바른 UTF-8이면 빈 원문은 참이다(잘못된 집합이면 빈 원문도 거짓, contains-only-empty-invalid-alphabet)", kTextBasis},
    {"contains-only-scalars", [] { return yes(salus::text_contains_only("한한글", "글한")); }, "true",
     "비교 단위는 바이트가 아니라 유니코드 스칼라다", kTextBasis},
    {"contains-only-partial-bytes", [] { return yes(salus::text_contains_only("\xed\x95", "한")); }, "false",
     "스칼라의 일부 바이트는 집합에 든 것으로 보지 않는다", kTextBasis},
    {"contains-only-invalid-alphabet", [] { return yes(salus::text_contains_only("a", "a\xff")); }, "false",
     "허용 집합이 잘못된 UTF-8이면 항상 거짓이다", kTextBasis},
    {"contains-only-empty-invalid-alphabet", [] { return yes(salus::text_contains_only("", "\xff")); }, "false",
     "집합 검사가 원문보다 먼저라 빈 원문도 잘못된 UTF-8 집합에서는 거짓이다", kTextBasis},
};

// ── 단위 ────────────────────────────────────────────────────────────────────

constexpr Position kUnitPos{3, 7, 0};

struct UnitRow {
    const char* id;
    std::string_view input;
    const char* expected;  // 성공이면 unit_text, 실패면 진단
    const char* pins;
};

constexpr UnitRow kUnits[] = {
    {"unit-empty", "", "1", "빈 단위는 무차원 1이다"},
    {"unit-mass", "mg", "mg", "단일 기호"},
    {"unit-mcg", "mcg", "ug", "단위 표지에 정규 기호만 보관한다"},
    {"unit-mcg-compound", "mcg/mL", "ug/mL", "복합 단위에서도 원자 하나를 정규화한다"},
    {"unit-mcg-cancel", "mcg/ug", "1", "별칭과 정규 표기는 정확히 상쇄된다"},
    {"unit-cc-compound", "ug/cc",
     "3:7: [E_UNIT] forbidden unit abbreviation 'cc' at character 4 of unit 'ug/cc'; use 'mL' instead",
     "복합 단위 안의 원래 위치를 유지하면서 금지 약어의 대체 기호를 알린다"},
    {"unit-left-to-right", "mg/kg/h", "mg/kg/h", "연산은 왼쪽에서 오른쪽이며 mg/kg/h = mg·kg⁻¹·h⁻¹이다"},
    {"unit-leading-slash", "/h", "1/h", "앞의 '/'는 역수이고 분자가 없으면 1로 쓴다"},
    {"unit-canonical-order", "s.ms/h", "ms.s/h", "unit_text는 %, 질량, 길이·부피, 온도, 시간 순서이며 같은 차원은 표 순서다"},
    {"unit-mass-order", "kg.g.mg", "mg.g.kg", "질량은 ug, mg, g, kg 순서로 다시 쓴다"},
    {"unit-repeated-denominator", "kg.m/s/s", "kg.m/s/s", "음의 거듭제곱은 기호마다 /를 붙인다"},
    {"unit-cancel-same-spelling", "g/g", "1", "같은 철자만 상쇄하고 모두 상쇄되면 1이다"},
    {"unit-no-cross-cancel", "mg/g", "mg/g", "철자가 다르면(mg와 g) 상쇄하지 않는다"},
    {"unit-factor-one", "1/s", "1/s", "인수 1은 아무것도 더하지 않는다"},
    {"unit-blanks", "  mg  ", "mg", "앞뒤 공백·탭을 건너뛴다"},
    {"unit-percent", "%", "%", "%는 무차원 기호다"},
    // tools/mutate.py의 units.cpp 생존 변이(기호 글자 범위의 경계 비교)에서 골랐다.
    {"unit-symbol-letter-edges", "za9AZ0_",
     "3:7: [E_UNIT] unknown unit symbol 'za9AZ0_' at character 1 of unit 'za9AZ0_'; supported symbols are 1, %, ug, mg, g, "
     "kg, ns, ms, s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF",
     "기호 글자 범위의 양 끝(a, z, A, Z, 0, 9)과 _도 한 기호로 읽는다. 경계를 빼면 알 수 없는 기호 대신 다른 위치의 문법 오류가 난다"},
    {"unit-bracket-letter-edges", "[za9AZ0_]",
     "3:7: [E_UNIT] unknown unit symbol '[za9AZ0_]' at character 1 of unit '[za9AZ0_]'; supported symbols are 1, %, ug, mg, "
     "g, kg, ns, ms, s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF",
     "대괄호 이름도 같은 글자 범위를 끝까지 받는다(대괄호 이름의 글자 판정은 기호와 따로 구현되어 있다)"},
    {"unit-bracket-other-character", "[x-y]",
     "3:7: [E_UNIT] unexpected character '-' inside the bracketed unit symbol at character 1 of unit '[x-y]'; bracketed "
     "symbols are single names such as [degF] or [degR]",
     "대괄호 이름에 글자·숫자·_ 밖의 문자가 오면 거부한다. 소스에서는 어휘 분석이 먼저 막으므로 이 행은 parse_unit을 직접 불러 그 검사 자체를 본다"},
    {"unit-bracketed", "[degR]/h", "[degR]/h", "대괄호 기호는 대괄호를 유지한다"},
    {"unit-mercury-column", "mm[Hg]", "mm[Hg]", "수은주 압력의 접두어·대괄호 전체가 원자 하나다"},
    {"unit-mercury-column-cancel", "mm[Hg]/mm[Hg]", "1", "같은 압력 원자는 정확히 상쇄된다"},
    {"unit-mercury-column-split", "mm [Hg]",
     "3:7: [E_UNIT] missing operator at character 4 of unit 'mm [Hg]'; separate unit symbols with '.' to multiply or "
     "'/' to divide, e.g. mg/kg/h", "공백으로 분리된 표기는 단일 압력 원자가 아니다"},
    {"unit-celsius-point", "Cel", "Cel", "온도 점 Cel은 단독으로 쓸 수 있다"},
    {"unit-point-compound", "Cel/h",
     "3:7: [E_UNIT] temperature point 'Cel' cannot be part of the compound unit 'Cel/h' (not even with a leading '/', "
     "a factor '1' or factors that would cancel); Cel and [degF] are positions on an offset scale, so write f64[Cel] "
     "on its own, and use the ratio units K or [degR] for differences, rates and products (e.g. [degR]/h)",
     "온도 점은 복합 단위에 들어갈 수 없다"},
    {"unit-point-cancelling", "Cel/Cel",
     "3:7: [E_UNIT] temperature point 'Cel' cannot be part of the compound unit 'Cel/Cel' (not even with a leading '/', "
     "a factor '1' or factors that would cancel); Cel and [degF] are positions on an offset scale, so write f64[Cel] "
     "on its own, and use the ratio units K or [degR] for differences, rates and products (e.g. [degR]/h)",
     "상쇄되는 Cel/Cel도 상쇄 전에 거부한다"},
    {"unit-exponent", "mg^2",
     "3:7: [E_UNIT] caret exponents are not supported at character 3 of unit 'mg^2'; write a trailing exponent or "
     "repeated factors, e.g. m2 or m.m; expected '.' or '/' between unit symbols",
     "캐럿을 거부하고 단위 안 위치를 1부터 센 문자 번호로 알린다"},
    {"unit-power-denominator", "kg/m2", "kg/m/m", "분모의 지수는 뺀다"},
    {"unit-power-double-negative", "/s-2", "s.s", "선행 나눗셈과 음수 지수의 부호를 각각 적용한다"},
    {"unit-power-space-plus", "m +2", "m.m", "원자 뒤 공백과 지수의 양수 부호를 받는다"},
    {"unit-power-space", "m 2", "m.m", "원자와 부호 없는 지수를 공백으로 구분할 수 있다"},
    {"unit-power-zero", "s-0", "1", "0의 부호와 무관하게 비율 원자가 상쇄된다"},
    {"unit-power-alias", "mcg2", "ug.ug", "정규 별칭의 지수로 저장한다"},
    {"unit-power-bracket", "[degR]2", "[degR].[degR]", "대괄호 원자도 전체에 지수를 붙인다"},
    {"unit-power-pressure", "mm[Hg]-2", "1/mm[Hg]/mm[Hg]", "압력은 접두어와 대괄호를 합친 원자다"},
    {"unit-power-compact-denominator", "1/m64", "1/m64", "분자의 1을 포함해 반복 인자 65개를 넘기지 않는다"},
    {"unit-power-compact-text", "mm[Hg]64", "mm[Hg]64", "반복으로 표기 한도를 넘는 압력 단위의 왕복을 보존한다"},
    {"unit-power-compact-factors", "m64.s64", "m64.s64", "반복으로 인자 한도를 넘으면 지수를 유지한다"},
    {"unit-power-point-identity", "Cel+1", "Cel", "단독 1제곱은 같은 온도점이다"},
    {"unit-power-point-zero", "[degF]0",
     "3:7: [E_UNIT] temperature point '[degF]' requires exponent 1 at character 7 of unit '[degF]0'",
     "온도점은 0제곱으로 없애지 못한다"},
    {"unit-power-split-sign", "m+ 2",
     "3:7: [E_UNIT] a unit exponent sign must be followed by decimal digits at character 2 of unit 'm+ 2'",
     "부호와 자릿수 안에 공백을 둘 수 없다"},
    {"unit-power-limit", "m65/m65",
     "3:7: [E_UNIT] unit exponent exceeds the supported range of +/-64 at character 2 of unit 'm65/m65'",
     "나중에 상쇄되더라도 각 지수 토큰에 한도를 적용한다"},
    {"unit-power-cumulative-limit", "m64.m",
     "3:7: [E_UNIT] unit exponent of 'm' would reach 65, beyond the supported range of +/-64; simplify the unit expression",
     "누적 지수에도 한도를 적용한다"},
    {"unit-power-forbidden", "cc2",
     "3:7: [E_UNIT] forbidden unit abbreviation 'cc' at character 1 of unit 'cc2'; use 'mL' instead",
     "지수 접미사는 금지 약어 확인을 건너뛰지 않는다"},
    {"unit-parentheses", "mg/(kg.h)",
     "3:7: [E_UNIT] parentheses are not supported at character 4 of unit 'mg/(kg.h)'; units are read left to right, "
     "e.g. mg/kg/h; expected a unit symbol (1, %, ug, mg, g, kg, ns, ms, s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF)",
     "괄호는 받지 않는다(기호 자리에서 만난 경우)"},
    {"unit-hint-ml", "ml", "3:7: [E_UNIT] unknown unit symbol 'ml' at character 1 of unit 'ml'; did you mean 'mL'?",
     "흔한 대소문자 혼동은 바른 기호를 제안한다"},
    {"unit-hint-micro", "\xc2\xb5g", "3:7: [E_UNIT] unknown unit symbol '??g' at character 1 of unit '??g'; did you mean 'ug'?",
     "비ASCII 철자도 제안을 받고, 메시지 안의 비ASCII 바이트는 '?'로 바꾼다"},
    {"unit-unknown", "x",
     "3:7: [E_UNIT] unknown unit symbol 'x' at character 1 of unit 'x'; supported symbols are 1, %, ug, mg, g, kg, ns, ms, "
     "s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF",
     "제안이 없으면 지원 기호 목록을 보인다"},
    {"unit-numeric-factor", "12",
     "3:7: [E_UNIT] numeric factor '12' at character 1 of unit '12' is not allowed in a unit; only '1' may appear, "
     "put scale factors in the value instead",
     "1이 아닌 숫자 인수는 값에 넣어야 한다"},
    {"unit-missing-operator", "mg kg",
     "3:7: [E_UNIT] missing operator at character 4 of unit 'mg kg'; separate unit symbols with '.' to multiply or "
     "'/' to divide, e.g. mg/kg/h",
     "공백만으로는 곱하지 않는다"},
    {"unit-trailing-operator", "mg/",
     "3:7: [E_UNIT] unit 'mg/' ends with an operator; add a unit symbol after it or remove the trailing operator",
     "끝의 연산자"},
    {"unit-bracket-space", "[deg F]",
     "3:7: [E_UNIT] whitespace is not allowed inside the bracketed unit symbol at character 1 of unit '[deg F]'; "
     "write it exactly, e.g. [degF]",
     "대괄호 기호 안에는 공백을 쓸 수 없다"},
    {"unit-bracket-unterminated", "[degF",
     "3:7: [E_UNIT] unterminated bracketed unit symbol at character 1 of unit '[degF'; close it with ']', e.g. [degF]",
     "닫히지 않은 대괄호"},
    {"unit-bracket-empty", "[]",
     "3:7: [E_UNIT] empty bracketed unit symbol '[]' at character 1 of unit '[]'; write a symbol such as [degF] or [degR]",
     "빈 대괄호"},
    // 아래 행은 측정 1에서 미처리로 남은 units.cpp 생존 변이를 2026-11-28에 다시 보며 골랐다.
    {"unit-blank-after-operator", "mg/ kg", "mg/kg",
     "연산자 뒤의 공백도 건너뛴다(units.cpp 머리 주석의 문법). 소스의 단위 대괄호는 연산자 주변 공백을 지우고 넘기므로 "
     "parse_unit을 직접 부른다"},
    {"unit-blank-after-one", "1 2",
     "3:7: [E_UNIT] missing operator at character 3 of unit '1 2'; separate unit symbols with '.' to multiply or "
     "'/' to divide, e.g. mg/kg/h",
     "인수 1 뒤의 공백도 건너뛰어 다음 기호 앞에서 연산자 누락을 알린다(소스 `f64[1 2]`가 이 표기로 온다). 공백을 "
     "건너뛰지 않으면 공백 문자를 예상 밖 문자로 보고한다"},
    {"unit-display-delete", "m\x7f",
     "3:7: [E_UNIT] unexpected character '?' at character 2 of unit 'm?'; expected '.' or '/' between unit symbols",
     "메시지의 단위 표기는 출력 가능한 ASCII(0x20~0x7e)만 남기고 DEL(0x7f)도 '?'로 바꾼다. 연산자가 아닌 문자는 "
     "괄호나 연산자가 아니라 문자로 알린다. 소스에서는 어휘 분석이 제어 문자를 먼저 막는다"},
    {"unit-symbol-continuation-byte", "g\xc3\x80",
     "3:7: [E_UNIT] unknown unit symbol 'g??' at character 1 of unit 'g??'; supported symbols are 1, %, ug, mg, g, kg, ns, "
     "ms, s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF",
     "0x80부터의 바이트는 모두 기호 글자다(UTF-8 연속 바이트 0x80 포함). 경계가 0x81로 밀리면 기호를 문자 중간에서 자른다"},
    {"unit-bracket-continuation-byte", "[deg\xc3\x80]",
     "3:7: [E_UNIT] unknown unit symbol '[deg??]' at character 1 of unit '[deg??]'; supported symbols are 1, %, ug, mg, "
     "g, kg, ns, ms, s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF",
     "대괄호 이름도 0x80부터의 바이트를 받는다. 경계가 밀리면 알 수 없는 기호 대신 대괄호 안의 잘못된 문자로 거부한다"},
    {"unit-unexpected-character", "mg*kg",
     "3:7: [E_UNIT] unexpected character '*' at character 3 of unit 'mg*kg'; expected '.' or '/' between unit symbols",
     "기호 뒤의 다른 문자는 그 문자를 이름으로 알린다. 괄호나 연산자로 잘못 부르지 않는다"},
    {"unit-unexpected-operator", ".mg",
     "3:7: [E_UNIT] unexpected operator at character 1 of unit '.mg'; expected a unit symbol (1, %, ug, mg, g, kg, ns, ms, "
     "s, min, h, mm, cm, m, mL, L, K, Cel, [degF], [degR], mm[Hg], mGy, Gy, uSv, mSv, Sv, Bq, kBq, MBq, Hz, kHz, HU, SUV, Z_EFF)",
     "기호 자리의 '.'은 문자가 아니라 연산자로 알린다"},
    {"unit-power-compact-single", "m64.g", "g.m64",
     "인자 한도를 넘어 지수로 줄여 쓸 때 1제곱 기호에는 지수를 붙이지 않는다"},
    {"unit-mmhg", "mmHg", "mm[Hg]", "임상 약칭 mmHg는 정규 UCUM mm[Hg]로 정규화한다"},
    {"unit-mmhg-power", "mmHg2", "mm[Hg].mm[Hg]", "임상 약칭 mmHg 뒤의 지수 접미를 분리한다"},
    {"unit-mmhg-cancel", "mmHg/mm[Hg]", "1", "mmHg와 mm[Hg]는 같은 단위로 상쇄된다"},
    {"unit-hnsfu", "[hnsf'U]", "HU", "UCUM CT 감쇠 계수 [hnsf'U]를 HU로 정규화한다"},
    {"unit-hnsfu-cancel", "[hnsf'U]/HU", "1", "[hnsf'U]와 HU는 같은 단위로 상쇄된다"},
    {"unit-forbidden-CC", "CC",
     "3:7: [E_UNIT] forbidden unit abbreviation 'CC' at character 1 of unit 'CC'; use 'mL' instead",
     "대문자 약칭 CC도 거부하고 mL를 안내한다"},
    {"unit-forbidden-U", "U",
     "3:7: [E_UNIT] forbidden ISMP unit abbreviation 'U' at character 1 of unit 'U'; write an explicit UCUM unit instead (UCUM 'U' is enzyme katal umol/min, not insulin units)",
     "ISMP 금지 약칭 U를 거부한다"},
    {"unit-forbidden-u", "u",
     "3:7: [E_UNIT] forbidden ISMP unit abbreviation 'u' at character 1 of unit 'u'; write an explicit UCUM unit instead (UCUM 'U' is enzyme katal umol/min, not insulin units)",
     "ISMP 금지 약칭 u를 거부한다"},
    {"unit-forbidden-IU", "IU",
     "3:7: [E_UNIT] forbidden ISMP unit abbreviation 'IU' at character 1 of unit 'IU'; write an explicit UCUM unit instead",
     "ISMP 금지 약칭 IU를 거부한다"},
    {"unit-forbidden-Iu", "Iu",
     "3:7: [E_UNIT] forbidden ISMP unit abbreviation 'Iu' at character 1 of unit 'Iu'; write an explicit UCUM unit instead",
     "ISMP 금지 약칭 Iu를 거부한다"},
};

std::string unit_or_error(std::string_view text) {
    return attempt([&] {
        const salus::Unit unit = salus::parse_unit(text, kUnitPos);
        const std::string spelled = salus::unit_text(unit);
        // unit_text는 parse_unit으로 원래 단위로 돌아와야 한다(units.cpp:36).
        return salus::parse_unit(spelled, kUnitPos) == unit ? spelled : spelled + " (unit_text 왕복 불일치)";
    });
}

struct ConversionRow {
    const char* id;
    const char* from;
    const char* to;
    bool from_absolute;
    double value;
    const char* expected;  // scale·offset·변환값은 format_number(최단 왕복)로 쓴다
    const char* pins;
};

constexpr ConversionRow kConversions[] = {
    {"conv-mg-g", "mg", "g", false, 250, "scale 0.001 offset 0 value 0.25", "배율 단위는 x×c 한 번이다"},
    {"conv-g-mg", "g", "mg", false, 0.25, "scale 1000 offset 0 value 250", "역방향 배율"},
    {"conv-h-s", "h", "s", false, 1.5, "scale 3600 offset 0 value 5400", "시간 배율(3600 = 2^4·3^2·5^2)"},
    {"conv-rate", "mL/h", "L/h", false, 500, "scale 0.001 offset 0 value 0.5", "복합 단위도 차원이 같으면 환산한다"},
    {"conv-same-scale", "ug/mL", "mg/L", false, 3, "scale 1 offset 0 value 3", "배율이 정확히 1인 환산"},
    {"conv-percent", "%", "1", false, 50, "scale 0.01 offset 0 value 0.5", "%는 1/100이다"},
    {"conv-pressure-to-base", "mm[Hg]", "g/m/s/s", false, 1,
     "scale 133322 offset 0 value 133322", "UCUM 수은주 압력은 g/(m·s²) 척도에서 정확히 133322다"},
    {"conv-pressure-square", "mm[Hg].mm[Hg]", "g.g/m/m/s/s/s/s", false, 1,
     "scale 17774755684 offset 0 value 17774755684", "배율의 새 소수 인자도 복합 단위에서 지수를 합산한다"},
    {"conv-pressure-limit", "mm[Hg].mm[Hg].mm[Hg].mm[Hg]", "g.g.g.g/m/m/m/m/s/s/s/s/s/s/s/s", false, 1,
     "9:4: [E_UNIT] conversion from f64[mm[Hg].mm[Hg].mm[Hg].mm[Hg]] to f64[g.g.g.g/m/m/m/m/s/s/s/s/s/s/s/s] "
     "has a scale factor too extreme to compute as a single correctly rounded ratio; simplify the units (cancel "
     "repeated factors or use closer prefixes)",
     "압력 배율의 네제곱은 기존 53비트 정밀도 한계에서 거부한다"},
    {"conv-cel-k", "Cel", "K", false, 37, "scale 1 offset 273.15 value 310.15", "Cel→K는 c=1이라 덧셈만 한다"},
    {"conv-degf-cel", "[degF]", "Cel", false, 100,
     "scale 0.5555555555555556 offset -17.77777777777778 value 37.77777777777778",
     "[degF]→Cel은 c=5/9, d=−160/9를 각각 반올림하고 곱한 뒤 더한다(FMA 없음)"},
    {"conv-cel-degf", "Cel", "[degF]", false, 37, "scale 1.8 offset 32 value 98.60000000000001",
     "Cel→[degF]의 곱 반올림이 결과에 드러난다"},
    {"conv-k-cel-as", "K", "Cel", false, 310,
     "9:4: [E_UNIT] cannot convert the ratio quantity f64[K] to the temperature point f64[Cel] with 'as': a ratio "
     "temperature is not a position on an offset scale; to read it as an absolute temperature use the explicit "
     "constructor Cel::from_absolute(value)",
     "비율 온도 → 점 온도는 as로 하지 않는다"},
    {"conv-k-cel-absolute", "K", "Cel", true, 310.15, "scale 1 offset -273.15 value 37",
     "Cel::from_absolute는 절대 온도를 점으로 읽는다"},
    {"conv-degr-degf-absolute", "[degR]", "[degF]", true, 0, "scale 1 offset -459.67 value -459.67",
     "DegF::from_absolute의 원점 이동"},
    {"conv-absolute-from-point", "Cel", "[degF]", true, 1,
     "9:4: [E_UNIT] DegF::from_absolute expects an absolute (ratio) temperature such as f64[K] or f64[[degR]], but "
     "f64[Cel] is already a temperature point; convert between points with 'as f64[[degF]]'",
     "from_absolute의 원본이 이미 점이면 거부한다"},
    {"conv-absolute-to-ratio", "K", "mg", true, 1,
     "9:4: [E_UNIT] from_absolute converts an absolute temperature to a temperature point, but the target f64[mg] is "
     "not a point; the target must be f64[Cel] (Cel::from_absolute) or f64[[degF]] (DegF::from_absolute)",
     "from_absolute의 대상은 점이어야 한다"},
    {"conv-dimension-mismatch", "mg", "s", false, 1,
     "9:4: [E_UNIT] cannot convert f64[mg] (mass) to f64[s] (time): the units measure different quantities; convert "
     "only between compatible units (e.g. mg to g, mL/h to L/h) or multiply/divide by a quantity carrying the missing units",
     "차원이 다르면 거부하고 두 차원을 이름으로 알린다"},
    {"conv-extreme-scale",
     "m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m",
     "mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm", false, 1,
     "9:4: [E_UNIT] conversion from f64[m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m.m] to "
     "f64[mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm.mm] has a scale "
     "factor too extreme to compute as a single correctly rounded ratio; simplify the units (cancel repeated factors or "
     "use closer prefixes)",
     "배율 10^96은 53비트 분자로 정확히 반올림할 수 없어 거부한다"},
    // 아래 두 행은 측정 1에서 미처리로 남은 units.cpp 생존 변이를 2026-11-28에 다시 보며 골랐다.
    {"conv-scale-at-exact-limit", "h53.[degR]53.g53", "s53.K53.kg53", false, 1,
     "scale 9007199254740992 offset 0 value 9007199254740992",
     "배율 (3600·5/9/1000)^53 = 2^53은 분자가 53비트 한도와 같아 받는다(한도를 넘을 때만 거부한다). 마지막 곱 앞의 "
     "2^52를 한도와 같다고 거부하면 이 경계를 잃는다"},
    {"conv-dimension-names-compound", "mg.K/mL", "s", false, 1,
     "9:4: [E_UNIT] cannot convert f64[mg.K/mL] (mass.length^-3.temperature) to f64[s] (time): the units measure "
     "different quantities; convert only between compatible units (e.g. mg to g, mL/h to L/h) or multiply/divide by a "
     "quantity carrying the missing units",
     "복합 차원은 질량·길이·온도·시간 순서로 '.'을 넣어 잇고 1이 아닌 지수를 붙여 알린다"},
};

void test_units() {
    Table table("units", kUnitBasis);
    for (const UnitRow& row : kUnits) table.check(row.id, row.pins, row.expected, unit_or_error(row.input));
    for (const ConversionRow& row : kConversions)
        table.check(row.id, row.pins, row.expected, attempt([&] {
                        const auto c = salus::unit_conversion(salus::parse_unit(row.from, {}), salus::parse_unit(row.to, {}),
                                                              {9, 4, 0}, row.from_absolute);
                        return "scale " + salus::format_number(c.scale) + " offset " + salus::format_number(c.offset) +
                               " value " + salus::format_number(salus::convert_unit_value(row.value, c.scale, c.offset));
                    }), kConversionBasis);
    const salus::Unit from{{{"h", 31}, {"mm", 31}, {"[degR]", 31}}};
    const salus::Unit to{{{"s", 31}, {"m", 31}, {"K", 31}}};
    const auto power = salus::i32_unit_scale(from, to, {});
    table.check("integer-scale-min", "정확한 2^31은 -1에서 i32 최솟값을 만든다",
                "2147483648 -2147483648", std::to_string(power) + " " +
                    std::to_string(salus::eval_i32_scale(-1, power, {})));
    table.check("integer-scale-overflow", "같은 배율의 양수 결과는 넘친다",
                "9:4: [E_RUNTIME] i32 unit conversion overflow", attempt([&] {
                    return std::to_string(salus::eval_i32_scale(1, power, {9, 4, 0}));
                }));
    const auto large = salus::i32_unit_scale(salus::parse_unit("kg.kg", {}), salus::parse_unit("ug.ug", {}), {});
    table.check("integer-scale-zero", "상한을 넘는 정수 배율에서도 0은 표현된다", "2147483649 0",
                std::to_string(large) + " " + std::to_string(salus::eval_i32_scale(0, large, {})));
    table.check("integer-cast-dimension", "정수 단위의 `as` 환산은 차원이 다르면 `as` 문맥으로 알린다(기간 리터럴 문맥과 구별한다)",
                "9:4: [E_UNIT] cannot convert i32[mg] to i32[s] with `as`: the units measure different quantities",
                attempt([] {
                    return std::to_string(
                        salus::i32_unit_scale(salus::parse_unit("mg", {}), salus::parse_unit("s", {}), {9, 4, 0}));
                }));
    const auto combine = [](const char* left, const char* right, bool divide) {
        return attempt([&] {
            return salus::unit_text(salus::combine_units(salus::parse_unit(left, {}), salus::parse_unit(right, {}), divide,
                                                         {8, 2, 0}));
        });
    };
    table.check("combine-divide", "mg ÷ (kg/h) = mg·h/kg", "mg.h/kg", combine("mg", "kg/h", true));
    table.check("combine-cancel", "(mg/h) × h는 h를 상쇄한다", "mg", combine("mg/h", "h", false));
    // 한도 사례는 같은 기호를 n번 이은 표기로 만든다: repeat("s", 3) == "s.s.s".
    const auto repeat = [](std::string_view symbol, int count) {
        std::string out(symbol);
        for (int i = 1; i < count; ++i) out += "." + std::string(symbol);
        return out;
    };
    table.check("unit-64-factors", "인수는 64개까지 받는다", "1", unit_or_error(repeat("1", 64)));
    table.check("unit-65-factors", "65번째 인수에서 거부하고 메시지의 단위 표기는 24바이트 뒤를 ...로 줄인다",
                "3:7: [E_UNIT] unit '1.1.1.1.1.1.1.1.1.1.1.1....' has more than 64 factors; simplify the unit",
                unit_or_error(repeat("1", 65)));
    table.check("unit-text-length", "단위 표기는 256바이트까지다",
                "3:7: [E_UNIT] unit text is 257 characters long, exceeding the limit of 256; use a simpler unit",
                unit_or_error(std::string(257, ' ')));
    table.check("unit-text-length-limit", "한도와 같은 256바이트 표기는 받는다(한도 비교가 >=로 바뀌면 거부한다)", "1",
                unit_or_error(std::string(256, ' ')));
    table.check("unit-text-expanded-at-limit", "펼친 표기가 한도와 같은 256바이트이면 지수로 줄이지 않는다",
                "mg.g." + repeat("mm[Hg]", 36), unit_or_error("mg.g.mm[Hg]36"));
    table.check("combine-exponent-limit", "지수는 ±64까지이며 곱으로 65가 되면 연산 위치에서 거부한다",
                "8:2: [E_UNIT] unit exponent of 's' would reach 65, beyond the supported range of +/-64; simplify the unit "
                "expression",
                combine(repeat("s", 64).c_str(), "s", false));
    table.check("combine-point", "온도 점은 곱하거나 나눌 수 없고 위치는 연산 위치다",
                "8:2: [E_UNIT] cannot multiply or divide a temperature point; use K or [degR] for differences and rates",
                combine("Cel", "s", false));
    table.check("conv-pressure-from-si", "압력의 역방향 기약 분수와 한 번 곱한 결과", "true true",
                attempt([] {
                    const auto c = salus::unit_conversion(salus::parse_unit("kg/m/s/s", {}), salus::parse_unit("mm[Hg]", {}), {});
                    return yes(c.scale == 500.0 / 66661.0 && c.offset == 0.0) + " " +
                           yes(salus::convert_unit_value(66661.0, c.scale, c.offset) == 500.0);
                }), kConversionBasis);
    const auto kind = [](const char* text) {
        const salus::Unit unit = salus::parse_unit(text, {});
        return yes(salus::is_affine_unit(unit)) + " " + salus::unit_text(salus::difference_unit(unit));
    };
    table.check("affine-cel", "Cel은 점이고 차이 단위는 K다", "true K", kind("Cel"));
    table.check("affine-degf", "[degF]는 점이고 차이 단위는 [degR]다", "true [degR]", kind("[degF]"));
    table.check("affine-k", "K는 비율 단위이고 차이 단위는 그대로다", "false K", kind("K"));
}

// ── 스케줄 경로 ─────────────────────────────────────────────────────────────

struct PathRow {
    const char* id;
    std::string_view input;
    const char* expected;  // 받으면 format_schedule_path로 다시 쓴 토큰, 거부하면 "rejected"
    const char* pins;
};

constexpr PathRow kPaths[] = {
    {"path-empty", "v1", "v1", "결정이 없는 경로"},
    {"path-one", "v1.0/2", "v1.0/2", "결정 하나"},
    {"path-doc-example", "v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2", "v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2",
     "docs/usage.md:1115의 경로가 그대로 왕복한다"},
    {"path-task-beyond-width", "v1.5/2", "v1.5/2", "TASK는 순번이 아니라 태스크 id라 WIDTH보다 클 수 있다"},
    {"path-max-u64", "v1.18446744073709551615/18446744073709551615", "v1.18446744073709551615/18446744073709551615",
     "uint64 최댓값까지 받는다"},
    {"path-overflow", "v1.18446744073709551616/2", "rejected", "uint64를 넘으면 거부한다"},
    {"path-empty-text", "", "rejected", "빈 토큰"},
    {"path-version", "v2.0/2", "rejected", "판은 v1만 받는다"},
    {"path-uppercase", "V1.0/2", "rejected", "판 표지는 소문자다"},
    {"path-dangling-dot", "v1.", "rejected", "점 뒤에 결정이 없다"},
    {"path-missing-width", "v1.0", "rejected", "WIDTH가 없다"},
    {"path-empty-width", "v1.0/", "rejected", "빈 WIDTH"},
    {"path-width-one", "v1.0/1", "rejected", "경합 결정은 WIDTH 2 이상이다"},
    {"path-leading-zero-task", "v1.01/2", "rejected", "선행 0은 정규형이 아니다"},
    {"path-leading-zero-width", "v1.0/02", "rejected", "WIDTH의 선행 0도 거부한다"},
    {"path-sign", "v1.+1/2", "rejected", "부호를 받지 않는다"},
    {"path-trailing-dot", "v1.0/2.", "rejected", "끝의 점"},
    {"path-double-dot", "v1..0/2", "rejected", "연속한 점"},
    {"path-space", "v1.0/2 ", "rejected", "공백을 받지 않는다"},
};

struct ExploreRow {
    const char* id;
    const char* prefix;
    std::size_t depth;
    const char* ready;     // 결정마다 ready 집합을 ';'로, 집합 안의 id를 ','로 나눈다
    const char* expected;  // 고른 id들, 다음 경로, depth 초과 여부, finish 결과
    const char* pins;
};

constexpr ExploreRow kExplore[] = {
    {"explore-first", "v1", 2, "0,1;0,1,2", "chose 0,0 next v1.0/2.1/3 limited false finish ok",
     "prefix가 없으면 가장 작은 id를 고르고, 다음 경로는 가장 깊은 결정의 다음 형제다"},
    {"explore-backtrack", "v1.0/2.2/3", 2, "0,1;0,1,2", "chose 0,2 next v1.1/2 limited false finish ok",
     "가장 깊은 결정에 형제가 없으면 한 단계 위의 다음 형제로 간다"},
    {"explore-done", "v1.1/2.2/3", 2, "0,1;0,1,2", "chose 1,2 next none limited false finish ok",
     "모든 결정이 마지막 대안이면 탐색이 끝난다"},
    {"explore-depth-limit", "v1", 1, "0,1;0,1", "chose 0,0 next v1.1/2 limited true finish ok",
     "depth를 넘은 결정은 추적하지 않고 depth_limited를 세운다"},
    {"explore-width-mismatch", "v1.0/3", 2, "0,1", "chose ScheduleMismatch: schedule prefix width does not match the number "
     "of ready tasks", "prefix의 WIDTH와 실제 ready 수가 다르면 재생을 거부한다"},
    {"explore-task-not-ready", "v1.5/2", 2, "0,1", "chose ScheduleMismatch: schedule prefix task is not among the ready tasks",
     "prefix의 태스크가 ready에 없으면 거부한다"},
    {"explore-unfinished", "v1.0/2.0/2", 2, "0,1", "chose 0 next v1.1/2 limited false finish ScheduleMismatch: schedule run "
     "finished before consuming the whole prefix", "prefix를 다 쓰기 전에 끝나면 finish가 거부한다"},
    {"explore-unsorted", "v1", 2, "1,0", "chose invalid_argument: ready tasks must be at least two unique ids in ascending order",
     "ready는 오름차순·중복 없음·2개 이상이어야 한다"},
};

std::string explore(const ExploreRow& row) {
    const auto prefix = salus::coop::parse_schedule_path(row.prefix);
    if (!prefix) return "표의 prefix가 정규형이 아니다";
    salus::coop::ScheduleRun run(*prefix, row.depth);
    std::string chose;
    std::string_view rest = row.ready;
    while (!rest.empty()) {
        const auto end = rest.find(';');
        std::string_view set = rest.substr(0, end);
        rest = end == rest.npos ? std::string_view{} : rest.substr(end + 1);
        std::vector<std::uint64_t> ready;
        while (!set.empty()) {
            const auto comma = set.find(',');
            ready.push_back(std::stoull(std::string(set.substr(0, comma))));
            set = comma == set.npos ? std::string_view{} : set.substr(comma + 1);
        }
        const std::string pick = attempt([&] { return std::to_string(run.choose(ready)); });
        if (!chose.empty()) chose += ',';
        chose += pick;
        if (pick.find(':') != std::string::npos) return "chose " + chose;
    }
    const auto next = run.next_path();
    const std::string finish = attempt([&] {
        run.finish();
        return std::string("ok");
    });
    return "chose " + chose + " next " + (next ? salus::coop::format_schedule_path(*next) : "none") + " limited " +
           yes(run.depth_limited()) + " finish " + finish;
}

void test_schedule_path() {
    Table table("schedule_path", kScheduleBasis);
    for (const PathRow& row : kPaths) {
        const auto path = salus::coop::parse_schedule_path(row.input);
        table.check(row.id, row.pins, row.expected, path ? salus::coop::format_schedule_path(*path) : "rejected");
    }
    for (const ExploreRow& row : kExplore) table.check(row.id, row.pins, row.expected, explore(row), kExploreBasis);
}

// ── 실행 지문 ───────────────────────────────────────────────────────────────

// 기대값은 컴파일러가 아니라 Python hashlib.sha256으로 따로 구한 값이다.
constexpr const char* kEmptyDigest = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
constexpr const char* kModuleDigest = "53ad168cc4273845b0f291bcf75f8df12117ff3c063a99ae3aa4e6c797937c8e";  // "module m;\n"

std::string module_digest(std::vector<std::string> texts, std::vector<std::string> modules) {
    std::vector<salus::modules::File> files;
    for (std::size_t i = 0; i < texts.size(); ++i) files.push_back({"p" + std::to_string(i), texts[i], modules[i]});
    return salus::modules::digest(files);
}

constexpr Probe kFingerprints[] = {
    {"fp-source-empty", [] { return salus::replay::source_digest(""); }, kEmptyDigest,
     "소스 지문은 원래 바이트의 SHA-256 소문자 16진 64자리다", kFingerprintBasis},
    {"fp-source-module", [] { return salus::replay::source_digest("module m;\n"); }, kModuleDigest,
     "같은 바이트는 언제나 같은 지문이다", kFingerprintBasis},
    {"fp-source-repeat", [] {
         return yes(salus::replay::source_digest("module m;\n") == salus::replay::source_digest("module m;\n"));
     }, "true", "같은 입력으로 두 번 불러도 같다(결정성)", kFingerprintBasis},
    {"fp-input-empty", [] { return salus::replay::input_digest(kEmptyDigest, ""); },
     "cbfefeba78de4fbebedff04b75607d6ea31b4feb1bec3f0a550e524b172382a8",
     "입력 지문은 SHA-256(\"salus-replay-input-v1\\n\" + 소스 지문 + 입력)이다", kFingerprintBasis},
    {"fp-input-crlf", [] { return salus::replay::input_digest(kModuleDigest, "ACK\r\n"); },
     "17b3482810af03e21bcecb1015b2f05ade13d392111d359c9f300d87775eb4a5", "CRLF 입력의 지문", kFingerprintBasis},
    {"fp-input-lf", [] { return salus::replay::input_digest(kModuleDigest, "ACK\n"); },
     "6c8c03fa56c4a252fbb641e6241a512e1cfe7df97441eb472afd0956861b0608",
     "CR 하나만 달라도 입력 지문이 다르다(CRLF를 해시에 반영)", kFingerprintBasis},
    {"fp-encode", [] { return salus::replay::Fingerprint{kEmptyDigest, kModuleDigest}.encode(); },
     "v1.e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855."
     "53ad168cc4273845b0f291bcf75f8df12117ff3c063a99ae3aa4e6c797937c8e",
     "식별값 토큰은 v1.소스.입력이다", kFingerprintBasis},
    {"fp-parse-roundtrip", [] {
         const auto text = salus::replay::Fingerprint{kModuleDigest, kEmptyDigest}.encode();
         const auto back = salus::replay::Fingerprint::parse(text);
         return back ? back->source + "|" + back->input : std::string("rejected");
     }, "53ad168cc4273845b0f291bcf75f8df12117ff3c063a99ae3aa4e6c797937c8e|"
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
     "encode한 토큰은 parse로 같은 두 다이제스트가 된다", kFingerprintBasis},
    {"fp-parse-rejects", [] {
         const std::string good = salus::replay::Fingerprint{kModuleDigest, kEmptyDigest}.encode();
         std::string upper = good, version = good, separator = good;
         upper[3] = 'E';
         version[1] = '2';
         separator[67] = '-';
         std::string out;
         for (const std::string& text : {upper, version, separator, good.substr(0, 131), good + "0"})
             out += salus::replay::Fingerprint::parse(text) ? 'a' : 'r';
         return out;
     }, "rrrrr", "대문자 16진, 다른 판, 다른 구분자, 짧거나 긴 토큰은 모두 거부한다", kFingerprintBasis},
    {"fp-is-digest", [] {
         std::string out;
         for (std::string_view text : {std::string_view(kEmptyDigest), std::string_view(kEmptyDigest).substr(1),
                                       "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855"sv,
                                       "g3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"sv})
             out += salus::replay::is_digest(text) ? 'y' : 'n';
         return out;
     }, "ynnn", "다이제스트는 소문자 16진 정확히 64자리다", kFingerprintBasis},
    {"fp-modules-single", [] { return module_digest({"module m;\n"}, {""}); }, kModuleDigest,
     "파일이 하나면 연결 지문은 source_digest와 같다(modules.hpp:49)", kFingerprintBasis},
    {"fp-modules-framed", [] { return module_digest({"abc", "d"}, {"", "lib.a"}); },
     "e3fefddc18d154687c8d5d0e0fc0e455edca15364ad1be13278d812af1a59269",
     "여러 파일은 SHA-256(\"salus-linked-sources-v1\\n\" + 길이:내용…)이고 경로·모듈 이름은 넣지 않는다",
     kFingerprintBasis},
    {"fp-modules-boundary", [] { return module_digest({"ab", "cd"}, {"", "lib.a"}); },
     "45011b27cb97b06a460bcc167368e396794c57c53a9af8b473a8fa589314f91b",
     "이어 붙인 바이트가 같아도 파일 경계가 다르면 다른 지문이다", kFingerprintBasis},
};

// ── 프로젝트 매니페스트 ───────────────────────────────────────────────────

struct ManifestRow {
    const char* id;
    std::string_view source;
    const char* expected;
    const char* pins;
};

constexpr ManifestRow kManifests[] = {
    {"proj-entry-only", "entry \"src/app.sal\";\n", "entry=src/app.sal checks=src/app.sal requirements=-",
     "checks를 생략하면 entry를 쓰고 경로는 해석하지 않는다"},
    {"proj-all-keys-any-order", "\xef\xbb\xbf// 설명\nrequirements \"req.txt\"; /* 블록 */ checks \"tests\"; entry \"a.sal\";\n",
     "entry=a.sal checks=tests requirements=req.txt", "BOM·주석을 소스 렉서와 같이 건너뛰고 지시어 순서는 자유다"},
    {"proj-unicode-escape", "entry \"한 글.sal\"; checks \"t\\u{1F600}\";\n", "entry=한 글.sal checks=t😀 requirements=-",
     "공백·한글 경로와 문자열 이스케이프를 소스와 같이 디코딩한다"},
    {"proj-missing-entry", "checks \"t\";\n",
     "2:1: [E_PROJECT] missing required manifest key 'entry'; add entry \"main.sal\";", "entry는 필수이고 위치는 입력 끝이다"},
    {"proj-empty", "", "1:1: [E_PROJECT] missing required manifest key 'entry'; add entry \"main.sal\";",
     "빈 매니페스트"},
    {"proj-duplicate", "entry \"a.sal\"; entry \"b.sal\";\n",
     "1:16: [E_PROJECT] duplicate manifest key 'entry'; each key may appear only once", "같은 지시어를 두 번 쓰면 두 번째 위치에서 거부한다"},
    {"proj-entry-extension", "entry \"a.txt\";\n", "1:7: [E_PROJECT] the 'entry' path must name a '.sal' source file",
     "entry는 .sal 파일이다"},
    {"proj-entry-uppercase-extension", "entry \"a.SAL\";\n",
     "1:7: [E_PROJECT] the 'entry' path must name a '.sal' source file", "확장자는 대소문자를 구분한다"},
    {"proj-entry-dotfile", "entry \".sal\";\n", "1:7: [E_PROJECT] the 'entry' path must name a '.sal' source file",
     "\".sal\"은 확장자가 아니라 숨김 파일 이름이다"},
    {"proj-empty-path", "entry \"\";\n", "1:7: [E_PROJECT] the 'entry' path is empty", "빈 경로"},
    {"proj-nul-path", "entry \"a\\0.sal\";\n", "1:7: [E_PROJECT] the 'entry' path contains a NUL character",
     "이스케이프로 만든 NUL을 거부한다"},
    {"proj-unquoted", "entry a.sal;\n",
     "1:7: [E_PROJECT] expected a double-quoted path after 'entry', found identifier 'a'", "경로는 큰따옴표 문자열이다"},
    {"proj-missing-semicolon", "entry \"a.sal\"\n",
     "2:1: [E_PROJECT] expected ';' after the 'entry' path, found end of input", "세미콜론이 없다"},
    {"proj-unknown-key", "target \"a.sal\";\n",
     "1:1: [E_PROJECT] unknown manifest key 'target'; expected 'entry', 'checks', 'requirements', 'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'",
     "모르는 지시어"},
    {"proj-not-a-key", "\"a.sal\";\n",
     "1:1: [E_PROJECT] expected a manifest key ('entry', 'checks', 'requirements', 'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'), found a string literal",
     "지시어 없이 경로부터 쓴 경우"},
    {"proj-lexer-error", "entry \"a.sal\";\nchecks \"x;\n", "2:8: [E_SYNTAX] unterminated string literal; add a closing '\"'",
     "문자열 자체를 읽을 수 없으면 렉서의 E_SYNTAX다"},
};

std::string manifest(std::string_view source) {
    return attempt([&] {
        const auto m = salus::project::parse(source);
        return "entry=" + m.entry + " checks=" + m.checks + " requirements=" + m.requirements.value_or("-");
    });
}

constexpr ManifestRow kManifestReport[] = {
    {"proj-report-both",
     "entry \"app.sal\";\nreport \"dist/report\";\nreport_format \"both\";\n",
     "entry=app.sal report=dist/report format=both",
     "report와 report_format(\"both\")을 읽는다"},
    {"proj-report-json",
     "entry \"app.sal\";\nreport \"out\";\nreport_format \"json\";\n",
     "entry=app.sal report=out format=json",
     "report_format(\"json\")을 허용한다"},
    {"proj-report-markdown",
     "entry \"app.sal\";\nreport \"out\";\nreport_format \"markdown\";\n",
     "entry=app.sal report=out format=markdown",
     "report_format(\"markdown\")을 허용한다"},
    {"proj-report-html",
     "entry \"app.sal\";\nreport \"out\";\nreport_format \"html\";\n",
     "entry=app.sal report=out format=html",
     "report_format(\"html\")을 허용한다"},
    {"proj-report-all",
     "entry \"app.sal\";\nreport \"out\";\nreport_format \"all\";\n",
     "entry=app.sal report=out format=all",
     "report_format(\"all\")을 허용한다"},
    {"proj-report-invalid-format",
     "entry \"app.sal\";\nreport_format \"xml\";\n",
     "2:15: [E_PROJECT] unknown report_format 'xml'; expected 'json', 'markdown', 'html', 'both' or 'all'",
     "알 수 없는 report_format을 거부한다"},
    {"proj-report-empty-dir",
     "entry \"app.sal\";\nreport \"\";\n",
     "2:8: [E_PROJECT] the 'report' path is empty",
     "빈 report 경로를 거부한다"},
    {"proj-report-duplicate",
     "entry \"app.sal\";\nreport \"a\";\nreport \"b\";\n",
     "3:1: [E_PROJECT] duplicate manifest key 'report'; each key may appear only once",
     "중복 report 키를 거부한다"},
    {"proj-report-format-duplicate",
     "entry \"app.sal\";\nreport_format \"json\";\nreport_format \"both\";\n",
     "3:1: [E_PROJECT] duplicate manifest key 'report_format'; each key may appear only once",
     "중복 report_format 키를 거부한다"},
};

std::string manifest_report(std::string_view source) {
    return attempt([&] {
        const auto m = salus::project::parse(source);
        return "entry=" + m.entry + " report=" + m.report.value_or("-") + " format=" + m.report_format.value_or("-");
    });
}

// ── parse_for_check 복구 ──────────────────────────────────────────────────

struct RecoveryRow {
    const char* id;
    std::string_view source;
    std::size_t limit;
    const char* expected;  // 진단을 소스 순서대로 " | "로 잇는다. 없으면 "none"
    const char* pins;
};

constexpr RecoveryRow kRecovery[] = {
    {"recover-valid", "module m;\nfn helper() -> i32 { 1 }\nfn main() { io::println(helper()); }\n", 10, "none",
     "정상 소스는 진단이 없다"},
    {"recover-next-declaration", "module m;\nfn a() { let x = ; }\nfn b() { let y = ; }\nfn main() { let z = ; }\n", 10,
     "2:18: [E_SYNTAX] expected an expression, found ';' | 3:18: [E_SYNTAX] expected an expression, found ';' | "
     "4:21: [E_SYNTAX] expected an expression, found ';'",
     "선언마다 다시 시작해 세 진단을 소스 순서대로 모은다"},
    {"recover-limit", "module m;\nfn a() { let x = ; }\nfn b() { let y = ; }\nfn main() { let z = ; }\n", 2,
     "2:18: [E_SYNTAX] expected an expression, found ';' | 3:18: [E_SYNTAX] expected an expression, found ';'",
     "한도에 닿으면 멈춘다"},
    {"recover-next-statement", "module m;\nfn main() { let a = ; let b = ; io::println(1); }\n", 10,
     "2:21: [E_SYNTAX] expected an expression, found ';' | 2:31: [E_SYNTAX] expected an expression, found ';'",
     "한 함수 안에서도 다음 문장에서 다시 시작한다"},
    {"recover-lexical-faults", "module m;\nimport ;\nfn main() { let a = 12abc; let b = \xc3\xa9; let c = 1.2.3; }\n", 10,
     "2:8: [E_SYNTAX] expected import name, found ';' | 3:23: [E_SYNTAX] malformed numeric literal: unexpected character "
     "after the number (numeric suffixes and exponent separators are not supported; attach units as 5.0[mg]) | "
     "3:36: [E_SYNTAX] non-ASCII character outside a string literal or comment; only ASCII identifiers and operators "
     "are allowed | 3:50: [E_SYNTAX] malformed numeric literal: a number may contain only one decimal point",
     "import, 숫자 나머지, UTF-8 시퀀스 전체를 건너뛰고 이어 간다(é는 한 열)"},
    {"recover-missing-module", "fn main() { let a = ; }\n", 10,
     "1:1: [E_SYNTAX] a Salus source file must begin with 'module <name>;', e.g. module clinic.dosing; | "
     "1:21: [E_SYNTAX] expected an expression, found ';'",
     "module 선언이 없어도 선언 검사를 이어 간다"},
    {"recover-unterminated-string", "module m;\nfn main() { let s = \"abc; }\nfn b() { let x = ; }\n", 10,
     "2:21: [E_SYNTAX] unterminated string literal; add a closing '\"'",
     "닫히지 않은 문자열 뒤로는 토큰 경계를 정할 수 없어 멈춘다"},
    {"recover-unterminated-comment", "module m;\nfn main() { /* open\nfn b() { let x = ; }\n", 10,
     "2:13: [E_SYNTAX] unterminated block comment; close it with '*/'", "닫히지 않은 블록 주석 뒤에서도 멈춘다"},
    {"recover-no-function", "module m;\n", 10,
     "2:1: [E_SYNTAX] expected at least one function declaration ('fn name() { ... }')", "함수가 하나도 없는 모듈"},
};

std::string recover(std::string_view source, std::size_t limit) {
    std::vector<Diagnostic> found;
    (void)salus::parse_for_check(source, found, limit);
    std::string out;
    for (const Diagnostic& d : found) out += (out.empty() ? "" : " | ") + diagnostic(d);
    return out.empty() ? "none" : out;
}

constexpr Probe kRecoveryProbes[] = {
    {"recover-first-equals-parse", [] {
         const std::string_view source = "module m;\nfn a() { let x = ; }\nfn main() { let y = ; }\n";
         std::vector<Diagnostic> found;
         (void)salus::parse_for_check(source, found, 5);
         const std::string strict = attempt([&] {
             (void)salus::parse(source);
             return std::string("accepted");
         });
         return yes(!found.empty() && diagnostic(found.front()) == strict) + " " + strict;
     }, "true 2:18: [E_SYNTAX] expected an expression, found ';'", "첫 진단은 parse()가 던지는 진단과 같다", kRecoveryBasis},
    {"recover-valid-same-program", [] {
         const std::string_view source = "module m;\nfn helper() -> i32 { 1 }\nfn main() { io::println(helper()); }\n";
         std::vector<Diagnostic> found;
         const salus::Program checked = salus::parse_for_check(source, found, 10);
         const salus::Program strict = salus::parse(source);
         if (checked.functions.empty() || strict.functions.empty()) return std::string("함수 없음");
         return std::to_string(checked.functions.size()) + " " + std::to_string(strict.functions.size()) + " " +
                checked.module_name + " " + yes(salus::mir::same_function_definition(checked.functions[0], strict.functions[0]));
     }, "2 2 m true", "유효한 소스에서는 parse()와 같은 Program을 돌려준다", kRecoveryBasis},
};

// ── 식 파서 ────────────────────────────────────────────────────────────────

std::string sexpr(const salus::Expr& e) {
    using K = salus::Expr::Kind;
    const auto list = [&](std::string head, std::size_t from = 0) {
        for (std::size_t i = from; i < e.args.size(); ++i) head += ' ' + sexpr(e.args[i]);
        return '(' + head + ')';
    };
    switch (e.kind) {
        case K::Number: return e.text + (e.unit.empty() ? "" : '[' + e.unit + ']');
        case K::Name:
        case K::Boolean: return e.text;
        case K::String: return show(e.text);
        case K::Unary:
        case K::Binary:
        case K::Range: return list(e.text);
        case K::Cast: return '(' + std::string("as ") + sexpr(e.args[0]) + ' ' + e.text + ')';
        case K::Call: return list("call " + e.text);
        case K::Method: return '(' + ("." + e.text) + ' ' + sexpr(e.args[0]) + list("", 1).substr(1);
        case K::Field: return "(. " + sexpr(e.args[0]) + ' ' + e.text + ')';
        case K::Index: return list("index");
        default: return "<kind " + std::to_string(static_cast<int>(e.kind)) + '>';
    }
}

struct ExprRow {
    const char* id;
    std::string_view source;
    const char* expected;
    const char* pins;
};

constexpr ExprRow kExpressions[] = {
    {"expr-mul-before-add", "1 + 2 * 3", "(+ 1 (* 2 3))", "곱셈이 덧셈보다 먼저 묶인다"},
    {"expr-left-assoc", "8 - 2 - 1", "(- (- 8 2) 1)",
     "같은 우선순위의 산술 연산은 왼쪽부터 묶는다(비교·범위 연산자는 비결합이라 연쇄를 거부한다)"},
    {"expr-and-before-or", "a || b && c", "(|| a (&& b c))", "&&가 ||보다 먼저 묶인다"},
    {"expr-unary", "-x * !y", "(* (- x) (! y))", "단항 연산자가 이항보다 먼저 묶인다"},
    {"expr-deref-guard", "*m > *l * 1.5", "(> (* m) (* (* l) 1.5))",
     "02-syntax 185행의 가드 모양이다. 피연산자 자리의 `*`는 역참조이고 곱셈보다 먼저 묶인다"},
    {"expr-mul-deref", "x * *y", "(* x (* y))", "곱셈 연산자 바로 뒤의 `*`는 오른쪽 피연산자의 역참조다"},
    {"expr-neg-deref", "-*x", "(- (* x))", "단항 연산자는 겹쳐 쓸 수 있고 안쪽부터 묶인다"},
    {"expr-compare-arith", "a < b + 1", "(< a (+ b 1))", "산술이 비교보다 먼저 묶인다"},
    {"expr-range-lowest", "0..n + 1 == m", "(.. 0 (== (+ n 1) m))", "범위는 비교보다도 낮다"},
    {"expr-cast", "x as f64 * 2.0", "(* (as x f64) 2.0)", "as가 곱셈보다 먼저 묶인다"},
    {"expr-units", "2.5[mg] / 1[h]", "(/ 2.5[mg] 1[h])", "숫자 바로 뒤 대괄호는 단위다"},
    {"expr-postfix-chain", "a.b.len(1)[0]", "(index (.len (. a b) 1) 0)", "필드·메서드·첨자는 왼쪽부터 이어 붙는다"},
    {"expr-string", "f(\"a\\tb\")", "(call f \"a\\tb\")", "문자열 리터럴은 이스케이프를 디코딩한다"},
    {"expr-trailing-operator", "1 +", "1:4: [E_SYNTAX] expected an expression, found end of input", "피연산자가 빠진 식"},
};

// ── 편집기 경계·적중 줄·작은 판별 함수 ───────────────────────────────────

constexpr Probe kEditorFunctions[] = {
    {"columns-supplementary", [] {
         const salus::editor::EditorColumns columns("a😀b😀c\n😀");
         return std::to_string(columns.get({1, 2, 0})) + " " + std::to_string(columns.get({1, 3, 0})) + " " +
                std::to_string(columns.get({1, 5, 0})) + " " + std::to_string(columns.get({2, 2, 0}));
     }, "2 4 7 3", "보조 평면 문자 뒤의 열마다 UTF-16 단위 하나를 더한다(스칼라 열 3 → 4)", kEditorBasis},
    {"columns-bmp-unchanged", [] {
         const salus::editor::EditorColumns columns("한글 x");
         return std::to_string(columns.get({1, 4, 0}));
     }, "4", "BMP 문자(한글)는 UTF-16 한 단위라 열이 그대로다", kEditorBasis},
    {"columns-bom-skipped", [] {
         const salus::editor::EditorColumns columns("\xef\xbb\xbf😀x");
         return std::to_string(columns.get({1, 2, 0}));
     }, "3", "BOM은 열 계산에서 건너뛴다(inspect가 1행에 따로 1을 더한다)", kEditorBasis},
    {"json-escapes", [] { return salus::editor::json_quoted("a\"b\\c\n\x01\x7f한"); }, "\"a\\\"b\\\\c\\u000a\\u0001\\u007f한\"",
     "따옴표·역슬래시·제어 문자·DEL만 이스케이프하고 비ASCII는 그대로 쓴다", kEditorBasis},
    {"json-ids-sorted", [] { return salus::editor::json_ids({"REQ-2", "REQ-10", "A"}); }, "[\"A\",\"REQ-10\",\"REQ-2\"]",
     "ID 목록은 바이트 사전순이다", kEditorBasis},
    {"diagnostic-line", [] {
         return salus::cli::diagnostic_line("dir/a b.sal", {{2, 5, 1}, "E_X", "one\ntwo\rthree"});
     }, "dir/a b.sal:2:5: [E_X] one two three\n", "진단 한 줄 형식이며 메시지 안의 LF·CR은 공백이 된다",
     "docs/usage.md#진단의-위치를-읽고-예제-고치기, compiler/prototype/cli_file.hpp:39"},
    {"hex-bytes", [] { return salus::hex_bytes("\x00\x0f\xff"sv); }, "000fff", "소문자 16진 두 자리씩", kHitBasis},
    {"json-file-utf8", [] { return salus::json_file_field("lib/검사.sal"); }, "\"file\":\"lib/검사.sal\"",
     "유효한 UTF-8 경로는 문자열 그대로다", kHitBasis},
    {"json-file-hex", [] { return salus::json_file_field("bad\xff.sal"); }, "\"file\":\"626164ff2e73616c\",\"fileEncoding\":\"hex\"",
     "UTF-8이 아닌 경로는 16진 표기와 fileEncoding 표시다", kHitBasis},
    {"legacy-hit", [] { return salus::legacy_hit_line("mir.call", 3, 4); }, "hit mir.call 3:4\n", "단일 파일 적중 줄", kHitBasis},
    {"linked-hit", [] { return salus::linked_hit_line("mir.call", 1, "lib/\xe2\x80\xa8x.sal", 13, 9); },
     "hit {\"point\":\"mir.call\",\"file\":1,\"path\":\"lib/\\u2028x.sal\",\"line\":13,\"column\":9}\n",
     "연결 적중은 hit 뒤 한 줄 JSON이고 U+2028은 \\u로 쓴다", kHitBasis},
    {"linked-hit-hex", [] { return salus::linked_hit_line("mir.return", 2, "b\xfe", 5, 6); },
     "hit {\"point\":\"mir.return\",\"file\":2,\"path\":\"62fe\",\"pathEncoding\":\"hex\",\"line\":5,\"column\":6}\n",
     "UTF-8이 아닌 경로는 pathEncoding:hex다", kHitBasis},
    {"linked-report", [] { return salus::linked_report({"app.sal", "x\xff", "lib/a.sal", "\xfe"}); },
     "{\"debugger\":false,\"sources\":[\"app.sal\",\"78ff\",\"lib/a.sal\",\"fe\"],\"hexSources\":[1,3]}",
     "16진으로 쓴 소스 번호만 hexSources에 모은다", kHitBasis},
    {"linked-report-debugger", [] { return salus::linked_report({"app.sal"}, true); },
     "{\"debugger\":true,\"sources\":[\"app.sal\"]}", "협상한 보고서만 debugger:true이고 hexSources는 필요할 때만 쓴다", kHitBasis},
    {"hypot3", [] { return salus::format_number(salus_hypot3(3.0, 4.0, 12.0)); }, "13", "세 축 거리(3-4-12 → 13)",
     "compiler/prototype/spatial.hpp:4"},
};

constexpr Probe kSyntaxFunctions[] = {
    {"trace-id", [] {
         std::string out;
         for (std::string_view id : {"SRS-PUMP-010"sv, "a.b_c-1"sv, ""sv, "-x"sv, "a b"sv, "요구-1"sv, "_a"sv})
             out += salus::valid_trace_id(id) ? 'y' : 'n';
         return out;
     }, "yynnnnn", "추적 ID는 영숫자로 시작하고 영숫자·-·_·.만 쓴다", "compiler/prototype/trace_links.hpp:11"},
    {"job-priority", [] {
         std::string out;
         for (std::string_view name : {"Low"sv, "Normal"sv, "High"sv, "high"sv})
             out += salus::job_priority_named(name) ? std::to_string(static_cast<int>(*salus::job_priority_named(name)))
                                                    : std::string("-");
         return out;
     }, "012-", "잡 등급 이름은 대소문자를 구분해 Low=0, Normal=1, High=2다", kSyntaxBasis},
    {"library-import", [] {
         std::string out;
         for (std::string_view name : {"std.io"sv, "med"sv, "med.hl7"sv, "stdx.io"sv, "dose.std"sv})
             out += salus::is_library_import(name) ? 'y' : 'n';
         return out;
     }, "yyynn", "첫 성분이 정확히 std 또는 med인 import만 내장 라이브러리다", kSyntaxBasis},
    {"builtin-namespace", [] {
         std::string out;
         for (std::string_view name : {"io"sv, "task"sv, "Point3"sv, "IO"sv, "dose"sv})
             out += salus::is_builtin_namespace(name) ? 'y' : 'n';
         return out;
     }, "yyynn", "내장 이름 공간은 대소문자를 구분한다", kSyntaxBasis},
    {"import-qualifier", [] {
         const salus::Import dotted{"a.b.c", {}}, single{"single", {}}, renamed{"d.e.c", "dose"};
         return std::string(dotted.qualifier()) + " " + std::string(single.qualifier()) + " " +
                std::string(renamed.qualifier());
     }, "c single dose", "import 한정자는 별칭 또는 경로의 마지막 성분이다", kSyntaxBasis},
    {"select-schedule", [] {
         std::string out;
         for (std::string_view order : {"receiver-first"sv, "sender-first"sv, "deadline-first"sv, "store-first"sv,
                                        "load-first"sv, "unknown"sv}) {
             salus::RunOptions options;
             options.child_first = options.newest_first = true;
             out += salus::select_schedule(order, options)
                        ? std::to_string(options.child_first) + std::to_string(options.newest_first) + " "
                        : std::string("rejected");
         }
         return out;
     }, "00 10 00 00 01 rejected", "이름 있는 스케줄 다섯 개와 각각의 child_first·newest_first, 모르는 이름은 거부",
     "docs/usage.md#채널의-수신-순서-확인하기, compiler/prototype/syntax.hpp:266"},
    {"first-local-import", [] {
         const auto program = salus::parse("module m;\nimport std.io;\nimport dose.rate;\nfn main() {}\n");
         const auto pos = salus::modules::first_local_import(program);
         return pos ? std::to_string(pos->line) + ":" + std::to_string(pos->column) : std::string("none");
     }, "3:8", "내장이 아닌 첫 import 이름의 첫 성분 위치", "compiler/prototype/modules.hpp:46"},
    {"coverage-gap", [] {
         salus::PatternCoverage c;
         c.add(0, 5);
         c.add(7, 9);
         const auto gap = c.first_missing(0, 9);
         c.add(6, 6);
         const auto none = c.first_missing(0, 9);
         return (gap ? std::to_string(*gap) : "none") + " " + (none ? std::to_string(*none) : "none");
     }, "6 none", "인접 구간을 합쳐 첫 누락값을 찾고, 다 덮이면 없음이다",
     "spec/diagnostics.md:9 (E_MATCH 첫 누락값), compiler/prototype/pattern_coverage.hpp"},
    {"coverage-i32-edges", [] {
         salus::PatternCoverage c;
         c.add(kMin, -1);
         const auto first = c.first_missing(kMin, kMax);
         c.add(0, kMax);
         const auto none = c.first_missing(kMin, kMax);
         return (first ? std::to_string(*first) : "none") + " " + (none ? std::to_string(*none) : "none");
     }, "0 none", "i32 정의역의 양 끝에서도 넘침 없이 동작한다", "compiler/prototype/pattern_coverage.hpp:11"},
};

// ── 핫 리로드 호환성 ───────────────────────────────────────────────────────

struct ReloadRow {
    const char* id;
    std::string_view running;
    std::string_view fresh;
    const char* expected;
    const char* pins;
};

constexpr ReloadRow kReloads[] = {
    {"reload-layout-only", "module m;\nasync fn work() -> i32 { 1 }\nfn main() {}\n",
     "module m;   fn main() {}\n\n\nasync fn work()->i32{1}\n", "compatible {}",
     "선언 순서·위치·공백만 바뀌면 바뀐 함수가 없다"},
    {"reload-async-body", "module m;\nasync fn work() -> i32 { 1 }\nfn main() {}\n",
     "module m;\nasync fn work() -> i32 { 2 }\nfn main() {}\n", "compatible {work}", "async 함수의 본문 변경을 이름으로 알린다"},
    {"reload-async-param-name", "module m;\nasync fn work(a: i32) -> i32 { a }\nfn main() {}\n",
     "module m;\nasync fn work(b: i32) -> i32 { b }\nfn main() {}\n", "compatible {work}", "매개변수 이름 변경은 본문 변경이다"},
    {"reload-sync-body", "module m;\nfn helper() -> i32 { 1 }\nfn main() {}\n",
     "module m;\nfn helper() -> i32 { 2 }\nfn main() {}\n", "compatible {}", "동기 함수 본문 변경은 목록에 넣지 않는다"},
    {"reload-closure-parameters", "module m;\nasync fn work() { let call = move |x: i32| { true }; }\nfn main() {}\n",
     "module m;\nasync fn work() { let call = move |x: bool| { true }; }\nfn main() {}\n",
     "compatible {work}", "지역 클로저의 매개변수 변경은 활성 async 함수의 본문 변경으로 센다"},
    {"reload-signature", "module m;\nfn helper() -> i32 { 1 }\nfn main() {}\n",
     "module m;\nfn helper() -> f64 { 1.0 }\nfn main() {}\n", "incompatible", "결과 타입이 바뀌면 호환되지 않는다"},
    {"reload-struct-layout", "module m;\nstruct S { a: i32; }\nfn main() {}\n",
     "module m;\nstruct S { a: i32; b: i32; }\nfn main() {}\n", "incompatible", "구조체 배치가 바뀌면 호환되지 않는다"},
    {"reload-added-function", "module m;\nfn main() {}\n", "module m;\nfn extra() {}\nfn main() {}\n", "incompatible",
     "함수 추가도 호환되지 않는다"},
    {"reload-selected-import-alias", "module m; import lib.source.{one as first}; fn main() {}",
     "module m; import lib.source.{one as next}; fn main() {}", "incompatible",
     "가져온 이름을 바꾸면 코드 해석이 달라진다"},
    {"reload-selected-import-form", "module m; import lib.source.{one}; fn main() {}",
     "module m; export import lib.source.{one}; fn main() {}", "incompatible",
     "비공개 가져오기를 공개 재수출로 바꾸면 인터페이스가 다르다"},
    {"reload-wildcard-import-order", "module m; import lib.source.*; import lib.extra.{a,b}; fn main() {}",
     "module m; import lib.source.*; import lib.extra.{b,a}; fn main() {}", "compatible {}",
     "그래프가 같은 이름 목록의 순서만 바뀌면 호환된다"},
    {"reload-contract", "module m;\nfn f(x: i32) -> i32 pre(x > 0) { x }\nfn main() {}\n",
     "module m;\nfn f(x: i32) -> i32 pre(x > 1) { x }\nfn main() {}\n", "incompatible", "계약 술어는 외부 계약이다"},
};

std::string reload(std::string_view running, std::string_view fresh) {
    return attempt([&] {
        const auto changes = salus::mir::compare_reload(salus::parse(running), salus::parse(fresh));
        if (!changes.compatible) return std::string("incompatible");
        std::string names;
        for (const auto& name : changes.changed_async) names += (names.empty() ? "" : ",") + name;
        return "compatible {" + names + "}";
    });
}

// ── 서식 지정기의 조각 역할 ────────────────────────────────────────────────

const char* role_name(salus::formatting::Role role) {
    using R = salus::formatting::Role;
    switch (role) {
        case R::Ordinary: return "";
        case R::String: return "String";
        case R::Unit: return "Unit";
        case R::LineComment: return "LineComment";
        case R::BlockComment: return "BlockComment";
        case R::BlockOpen: return "BlockOpen";
        case R::BlockClose: return "BlockClose";
        case R::GenericOpen: return "GenericOpen";
        case R::GenericClose: return "GenericClose";
        case R::Prefix: return "Prefix";
        case R::GroupOpen: return "GroupOpen";
        case R::IndexOpen: return "IndexOpen";
        case R::BinderClose: return "BinderClose";
        case R::PatternOr: return "PatternOr";
        case R::Range: return "Range";
        case R::Whitespace: return "Whitespace";
        case R::ByteOrderMark: return "ByteOrderMark";
    }
    return "?";
}

// 철자만으로 모호해 역할이 붙은 조각만 "철자=역할"로 쓴다. 줄·구획 시작 조각에는 ^ 또는 ^^를 붙인다.
std::string roles(std::string_view source) {
    return attempt([&] {
        std::string out;
        for (const auto& piece : salus::formatting::parse_pieces(source)) {
            const std::string_view role = role_name(piece.role);
            const char* mark = piece.before == salus::formatting::Before::Section ? "^^"
                               : piece.before == salus::formatting::Before::Line ? "^" : "";
            if (role.empty() && !*mark) continue;
            if (!out.empty()) out += ' ';
            out += mark + std::string(source.substr(piece.begin, piece.end - piece.begin));
            if (!role.empty()) out += '=' + std::string(role);
        }
        return out;
    });
}

struct PiecesRow {
    const char* id;
    std::string_view source;
    const char* expected;
    const char* pins;
};

constexpr PiecesRow kPieces[] = {
    {"pieces-generic-vs-compare", "module m;fn f(p:Channel<i32>)->bool{1<2}",
     "^^fn <=GenericOpen >=GenericClose {=BlockOpen ^1 }=BlockClose",
     "타입의 꺾쇠는 제네릭, 식의 <는 일반 연산자다. 선언은 구획, 문장은 줄 시작이다"},
    {"pieces-unary-index-range", "module m;fn f(a:[i32;2]){let x=-a[0]*(1+2);for i in 0..=1{}}",
     "^^fn {=BlockOpen ^let -=Prefix [=IndexOpen (=GroupOpen ^for ..==Range {=BlockOpen }=BlockClose }=BlockClose",
     "단항 -는 접두, 첨자 [는 IndexOpen, 식의 괄호는 GroupOpen(호출·매개변수 괄호는 아님), ..=는 Range다"},
    {"pieces-comments-strings-units", "module m;// c\nfn f(){let s=\"x\";/* b */let d=1[mg];}",
     "// c=LineComment ^^fn {=BlockOpen ^let \"x\"=String /* b */=BlockComment ^let [mg]=Unit }=BlockClose",
     "주석·문자열·대괄호를 포함한 단위는 각각 한 조각이다. 선언 앞 주석은 아직 표지가 없고 format()이 옮긴다"},
    {"pieces-closure-pattern-or", "module m;fn f(){match 1{1|2=>{}_=>{}}task::scope(async |s|{}).await;}",
     "^^fn {=BlockOpen ^match {=BlockOpen ^1 |=PatternOr {=BlockOpen }=BlockClose ^_ {=BlockOpen }=BlockClose "
     "}=BlockClose ^task |=BinderClose {=BlockOpen }=BlockClose }=BlockClose",
     "패턴의 |와 클로저 바인더를 닫는 |를 구별한다"},
};

void test_concrete_syntax() {
    Table table("concrete_syntax", kFormatBasis);
    constexpr auto source =
        "\xEF\xBB\xBF" "module  ct;\r\n"
        "// 픽셀\r\nfn f(){let s=\"x\\n\"; /* a /* b */ c */ let n=1[[degF]];} \t"sv;
    using salus::formatting::Role;
    using salus::formatting::SyntaxKind;
    using salus::formatting::parse_concrete;
    const auto syntax = parse_concrete(std::string(source));
    std::string result;
    for (const auto& piece : syntax.leaves) {
        if (piece.begin != result.size() || piece.end <= piece.begin || piece.end > syntax.source.size()) {
            result = "invalid byte partition";
            break;
        }
        result += syntax.source.substr(piece.begin, piece.end - piece.begin);
    }
    table.check("source-partition", "입력 버퍼 해제 뒤에도 BOM·CRLF·주석·리터럴·마지막 공백을 잇는다", source, result);

    std::string trivia;
    for (const auto& piece : syntax.leaves) {
        if (piece.role != Role::ByteOrderMark && piece.role != Role::Whitespace &&
            piece.role != Role::LineComment && piece.role != Role::BlockComment) continue;
        if (!trivia.empty()) trivia += '|';
        trivia += role_name(piece.role);
        trivia += ':';
        trivia += show(syntax.source.substr(piece.begin, piece.end - piece.begin));
    }
    table.check("trivia", "BOM, LF 앞 CR, 중첩 주석, 끝 탭의 구간과 역할",
                "ByteOrderMark:\"" "\xEF\xBB\xBF" "\"|Whitespace:\"  \"|Whitespace:\"\\r\\n\"|"
                "LineComment:\"// 픽셀\"|Whitespace:\"\\r\\n\"|Whitespace:\" \"|Whitespace:\" \"|Whitespace:\" \"|"
                "BlockComment:\"/* a /* b */ c */\"|Whitespace:\" \"|Whitespace:\" \"|Whitespace:\" \\t\"", trivia);

    constexpr auto nested_source = "module c; import local.factor; fn f(x:Phi<str>){"
                                   "let p:Phi<str>=x; let a=[1,2]; (a[0]) < 2} // keep"sv;
    const auto nested = parse_concrete(nested_source);
    struct ExpectedNode {
        SyntaxKind kind;
        std::string_view spelling;
        std::optional<std::size_t> parent;
    };
    const std::vector<ExpectedNode> expected = {
        {SyntaxKind::File, nested_source, std::nullopt},
        {SyntaxKind::Module, "module c;", 0},
        {SyntaxKind::Import, "import local.factor;", 0},
        {SyntaxKind::Declaration, "fn f(x:Phi<str>){let p:Phi<str>=x; let a=[1,2]; (a[0]) < 2}", 0},
        {SyntaxKind::Parentheses, "(x:Phi<str>)", 3},
        {SyntaxKind::Generic, "<str>", 4},
        {SyntaxKind::Block, "{let p:Phi<str>=x; let a=[1,2]; (a[0]) < 2}", 3},
        {SyntaxKind::Generic, "<str>", 6},
        {SyntaxKind::Brackets, "[1,2]", 6},
        {SyntaxKind::Grouping, "(a[0])", 6},
        {SyntaxKind::Index, "[0]", 9},
    };
    const bool group_match = expected.size() == nested.nodes.size() &&
        std::equal(expected.begin(), expected.end(), nested.nodes.begin(),
                   [&](const ExpectedNode& wanted, const auto& node) {
            return node.kind == wanted.kind && node.parent == wanted.parent && node.end >= node.begin &&
                   node.end <= nested.source.size() &&
                   std::string_view(nested.source).substr(node.begin, node.end - node.begin) == wanted.spelling;
        });
    table.check("hierarchy", "선언·중첩 블록/괄호·제네릭의 부모, >= 분리, 식의 비교는 그룹 없음",
                "true", yes(group_match));

    auto caller = std::string(R"SAL(module m; fn f(){f"n={ (1 + 2) } {{x}}"; 4[[degF]]})SAL");
    auto moved = parse_concrete(caller);
    caller.assign(caller.size(), '?');
    const auto owned = std::move(moved);
    std::string literals;
    for (const auto& piece : owned.leaves) {
        if (piece.role == Role::String || piece.role == Role::Unit) {
            literals += owned.source.substr(piece.begin, piece.end - piece.begin);
            literals += '\n';
        }
    }
    table.check("owned-literals", "이동 뒤에도 보간·이스케이프·UCUM이 각각 원문 잎으로 남는다",
                "f\"n={ (1 + 2) } {{x}}\"\n[[degF]]\n", literals);
    table.check("strict-error", "구체 구문도 선언 헤더를 생략한 입력을 기존 위치와 진단으로 거부한다",
                "1:1: [E_SYNTAX] a Salus source file must begin with 'module <name>;', e.g. module clinic.dosing;",
                attempt([&] {
                    (void)parse_concrete("fn f() {}");
                    return std::string("accepted");
                }));
}

void test_generated_programs() {
    Table table("generated_programs", "tests/fuzz/valid_programs.hpp의 고정 문법·배치·정수 조합");
    const auto programs = salus::test::valid_programs();
    std::set<std::string_view> distinct;
    for (const auto& example : programs) distinct.insert(example.source);
    table.check("grammar-corpus", "고정 48개와 조합식 24개의 원문이 서로 다르다", "72/72",
                std::to_string(distinct.size()) + "/" + std::to_string(programs.size()));

    const auto content = [](const salus::formatting::ConcreteSyntax& syntax) {
        using salus::formatting::Role;
        std::vector<std::pair<Role, std::string_view>> result;
        const std::string_view source = syntax.source;
        for (const auto& leaf : syntax.leaves) {
            if (leaf.role != Role::Whitespace)
                result.emplace_back(leaf.role, source.substr(leaf.begin, leaf.end - leaf.begin));
        }
        return result;
    };
    for (const auto& example : programs) {
        table.check(example.id, "정상 AST·타입, CST 바이트 경계, 포맷의 철자 보존과 멱등성", "checked",
                    attempt([&]() -> std::string {
            const auto program = salus::parse(example.source);
            salus::check(program);
            if (program.module_name != example.module || program.functions.size() != 1 ||
                program.functions.front().name != "main")
                return "unexpected module or entry point";

            const auto concrete = salus::formatting::parse_concrete(example.source);
            if (concrete.source != example.source) return "source bytes changed";
            std::size_t end = 0;
            for (const auto& leaf : concrete.leaves) {
                if (leaf.begin != end || leaf.end <= leaf.begin || leaf.end > example.source.size())
                    return "invalid CST leaf at byte " + std::to_string(end);
                end = leaf.end;
            }
            if (end != example.source.size()) return "incomplete CST byte range";

            const auto formatted = salus::formatting::format(example.source, "    ");
            const auto reparsed = salus::parse(formatted);
            salus::check(reparsed);
            const auto reformatted_tree = salus::formatting::parse_concrete(formatted);
            if (content(concrete) != content(reformatted_tree))
                return "formatting changed token or comment spelling";
            if (reparsed.module_name != example.module ||
                salus::formatting::format(formatted, "    ") != formatted)
                return "formatting did not preserve the module or reach a fixed layout";
            return "checked";
        }));
    }
}

void test_parsers() {
    {
        Table table("project_manifest", kProjectBasis);
        for (const ManifestRow& row : kManifests) table.check(row.id, row.pins, row.expected, manifest(row.source));
    }
    {
        Table table("project_manifest_report", kProjectBasis);
        for (const ManifestRow& row : kManifestReport)
            table.check(row.id, row.pins, row.expected, manifest_report(row.source));
    }
    {
        Table table("parse_for_check", kRecoveryBasis);
        for (const RecoveryRow& row : kRecovery) table.check(row.id, row.pins, row.expected, recover(row.source, row.limit));
        for (const Probe& row : kRecoveryProbes)
            table.check(row.id, row.pins, row.expected, attempt(row.actual), row.basis);
    }
    {
        Table table("parse_expression", kExprBasis);
        for (const ExprRow& row : kExpressions)
            table.check(row.id, row.pins, row.expected, attempt([&] { return sexpr(salus::parse_expression(row.source)); }));
    }
    {
        Table table("format_pieces", kFormatBasis);
        for (const PiecesRow& row : kPieces) table.check(row.id, row.pins, row.expected, roles(row.source));
    }
    {
        Table table("reload_interface", kReloadBasis);
        for (const ReloadRow& row : kReloads) table.check(row.id, row.pins, row.expected, reload(row.running, row.fresh));
    }
}

struct OwnershipRow {
    const char* id;
    std::string_view source;
    const char* expected;
    const char* pins;
};

constexpr OwnershipRow kOwnership[] = {
    {"inferred-ref-immutable",
     "fn view(p: &Pair) -> &Pair { p }\n"
     "fn f(p: &Pair) { var q = view(p); let r = &mut q.left; r.id = 77; }\n",
     "5:18: [E_BORROW] a local reference binding must be declared with `let`",
     "반환한 공유 참조도 var에 묶어 하위 필드를 변경할 수 없다"},
    {"inferred-ref-branch",
     "fn view(p: &Pair) -> &Pair { p }\n"
     "fn f(p: &Pair, b: bool) -> i32 { var q = if b { view(p) } else { view(p) }; q.left.id }\n",
     "5:34: [E_BORROW] a local reference binding must be declared with `let`",
     "분기에서 추론한 참조도 let에만 묶는다"},
    {"pattern-whole-ref",
     "fn view(p: &Pair) -> &Pair { p }\n"
     "fn f(p: &Pair) -> i32 { let q = view(p) else { return 0; }; q.left.id }\n",
     "5:29: [E_BORROW] bind a returned reference with a plain `let` instead of a pattern",
     "소유 패턴이 참조를 소유 값으로 인수하지 않는다"},
    {"inferred-ref-array",
     "fn view(p: &Pair) -> &Pair { p }\n"
     "fn f(p: &Pair) { let q = [view(p)]; }\n",
     "5:27: [E_BORROW] an array cannot store a structure reference",
     "공유 참조를 추론한 배열에 저장할 수 없다"},
    {"returned-ref-move",
     "fn view(p: &Pair) -> &Pair { p }\n"
     "fn f(p: &Pair) { let q = view(p).left; }\n",
     "5:34: [E_MOVE] cannot move field 'left' out of a borrowed structure",
     "호출 결과가 빌린 필드를 옮길 수 없다"},
    {"returned-ref-update",
     "fn view(p: &Pair) -> &Pair { p }\n"
     "fn f(p: &Pair) { let q = Pair { ..view(p) }; }\n",
     "5:35: [E_MOVE] cannot move field 'left' out of a borrowed structure",
     "구조체 갱신도 반환 참조에서 소유 필드를 꺼낼 수 없다"},
    {"returned-ref-read",
     "fn view(p: &Pair) -> &Pair { p }\n"
     "fn f(p: &mut Pair) -> i32 { let q = view(&p); let n = q.left.id; p.left.id += 1; n }\n",
     "accepted",
     "추론한 공유 참조를 마지막으로 읽은 뒤에는 소유자를 바꿀 수 있다"},
    {"returned-ref-reborrow",
     "struct Box { id: i32; fn read(&self, n: i32) -> i32 { self.id + n } }\n"
     "struct Row { q: Box; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> i32 { r.q.id += 1; 0 }\n"
     "fn f(r: &mut Row) -> i32 { let q = &mut r; view(&q).q.read(step(q)) }\n",
     "8:65: [E_BORROW] cannot move or change 'q' while a shared structure reference is live",
     "재대여 경로의 중간 이름으로도 수신자를 변경할 수 없다"},
    {"named-ref-receiver",
     "struct Box { id: i32; fn read(&self, n: i32) -> i32 { self.id + n } }\n"
     "struct Row { q: Box; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> i32 { r.q.id += 1; 0 }\n"
     "fn f(r: &mut Row) -> i32 { r.q.read(step(r)) }\n",
     "8:42: [E_BORROW] cannot move or change 'r' while a shared structure reference is live",
     "이름이 있는 수신자도 뒤 인자를 계산하는 동안 보호한다"},
    {"named-ref-option",
     "struct Row { item: Option<i32>; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> Option<i32> { r.item = Some(2); Some(1) }\n"
     "fn f(r: &mut Row) -> bool { r.item == step(r) }\n",
     "7:44: [E_BORROW] cannot move or change 'r' while a shared structure reference is live",
     "이름이 있는 Option의 공유 대여도 오른쪽을 계산하는 동안 유지한다"},
    {"returned-ref-index-done",
     "struct Row { a: [Token; 1]; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> i32 { r.a[0] = Token { id: 2 }; 0 }\n"
     "fn f(r: &mut Row) -> i32 { let id = view(&r).a[0].id; let _ = step(r); id }\n",
     "accepted",
     "첨자 계산을 마치고 스칼라를 읽은 뒤까지 대여를 연장하지 않는다"},
    {"returned-ref-receiver",
     "struct Box { id: i32; fn read(&self, n: i32) -> i32 { self.id + n } }\n"
     "struct Row { q: Box; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> i32 { r.q.id += 1; 0 }\n"
     "fn f(r: &mut Row) -> i32 { view(&r).q.read(step(r)) }\n",
     "8:49: [E_BORROW] cannot move or change 'r' while a shared structure reference is live",
     "임시 수신자의 공유 대여는 뒤 인자를 계산할 때도 살아 있다"},
    {"returned-ref-disjoint",
     "struct Box { id: i32; fn read(&self, n: i32) -> i32 { self.id + n } }\n"
     "struct Row { q: Box; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> i32 { r.q.id += 1; 0 }\n"
     "fn f(r: &mut Row, other: &mut Row) -> i32 { view(&r).q.read(step(other)) }\n",
     "accepted",
     "임시 수신자와 무관한 인자는 변경할 수 있다"},
    {"returned-ref-index",
     "struct Row { a: [Token; 1]; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> i32 { r.a[0] = Token { id: 2 }; 0 }\n"
     "fn f(r: &mut Row) -> i32 { view(&r).a[step(r)].id }\n",
     "7:44: [E_BORROW] cannot move or change 'r' while a shared structure reference is live",
     "반환 참조로 얻은 배열에서 첨자를 계산하는 동안 소유자를 보호한다"},
    {"returned-ref-option",
     "struct Row { item: Option<i32>; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn step(r: &mut Row) -> Option<i32> { r.item = Some(2); Some(1) }\n"
     "fn f(r: &mut Row) -> bool { view(&r).item == step(r) }\n",
     "7:51: [E_BORROW] cannot move or change 'r' while a shared structure reference is live",
     "Option 비교가 끝날 때까지 왼쪽 반환 참조의 대여를 보존한다"},
    {"returned-ref-handle",
     "struct Gate { handle: AtomicI32; }\n"
     "struct Row { slot: Gate; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn f(r: &Row) { view(r).slot.handle.store(7); }\n",
     "7:30: [E_BORROW] a shared structure parameter cannot expose a mutable shared handle",
     "중첩 필드도 반환 참조에서 가변 핸들을 노출할 수 없다"},
    {"returned-ref-inherited-handle",
     "struct Gate { handle: AtomicI32; }\n"
     "struct Row { slot: Gate; }\n"
     "fn view(r: &Row) -> &Row { r }\n"
     "fn f(r: &Row) { let g = Gate { ..view(r).slot }; }\n",
     "7:42: [E_BORROW] a shared structure parameter cannot expose a mutable shared handle",
     "구조체 갱신을 통해서도 공유 핸들을 가져올 수 없다"},
    {"shared-reborrow-blocks-parent-write",
     "fn f(p: &mut Pair) { let q = &mut p; let r = &q.left; q.left.id = r.id; }\n",
     "4:62: [E_BORROW] cannot move or change 'q.left.id' while it is borrowed",
     "공유로 다시 빌린 필드를 중간 가변 참조로 바꿀 수 없다"},
    {"shared-reborrow-allows-parent-read",
     "fn f(p: &mut Pair) -> i32 { let q = &mut p; let r = &q.left; q.left.id + r.id }\n",
     "accepted", "같은 필드를 두 공유 경로에서 함께 읽을 수 있다"},
    {"exclusive-reborrow-blocks-parent-read",
     "fn f(p: &mut Pair) -> i32 { let q = &mut p; let r = &mut q.left; q.left.id + r.id }\n",
     "4:73: [E_BORROW] cannot access 'q.left.id' while it is mutably borrowed",
     "가변으로 다시 빌린 동안은 중간 참조로 같은 필드를 읽을 수도 없다"},
    {"exclusive-reborrow-disjoint-field",
     "fn f(p: &mut Pair) { let q = &mut p; let r = &mut q.left; q.right.id = r.id; }\n",
     "accepted", "다시 빌린 필드와 겹치지 않는 필드는 바꿀 수 있다"},
    {"shared-reborrow-retains-original-exclusivity",
     "fn f(p: &mut Pair) -> i32 { let q = &mut p; let r = &q.left; p.left.id + r.id }\n",
     "4:69: [E_BORROW] cannot access 'p.left.id' while it is mutably borrowed",
     "중간 참조의 마지막 사용 뒤에도 파생된 대여가 끝날 때까지 원래 가변 대여를 지킨다"},
    {"deep-reborrow-projects-each-parent",
     "struct Root { pair: Pair; }\n"
     "fn f(p: &mut Root) { let q = &mut p; let mid = &mut q.pair; let r = &mid.left; q.pair.right.id = r.id; }\n",
     "accepted", "다시 빌릴 때마다 모든 중간 참조의 경로를 연장해 같은 부모의 다른 필드까지 막지 않는다"},
    {"deep-reborrow-parent-still-live",
     "struct Root { pair: Pair; }\n"
     "fn f(p: &mut Root) { let q = &mut p; let mid = &mut q.pair; let r = &mid.left; q.pair.right.id = r.id; let last = mid.right.id; }\n",
     "5:93: [E_BORROW] cannot access 'q.pair.right.id' while it is mutably borrowed",
     "대입 뒤에도 중간 참조를 쓰면 그 참조가 빌린 필드 전체가 아직 보호된다"},
    {"shared-reborrow-ended-before-write",
     "fn f(p: &mut Pair) { let q = &mut p; let r = &q.left; let n = r.id; q.left.id = n + 3; }\n",
     "accepted", "공유 참조를 마지막으로 쓴 뒤에는 같은 필드를 다시 바꿀 수 있다"},
    {"shared-argument-alongside-shared-loan",
     "fn read(t: &Token) -> i32 { t.id }\n"
     "fn f(p: &mut Pair) -> i32 { let a = &p.left; read(&p.left) + a.id }\n",
     "accepted", "공유로 빌린 필드를 다른 함수에도 공유 참조로 넘길 수 있다"},
    {"move-closure-mutates-own-capture",
     "fn step(p: &mut Token) -> i32 { p.id += 1; p.id }\n"
     "fn f() { var y = Token { id: 0 }; var bump = move || { step(&mut y) }; io::println(bump()); io::println(bump()); }\n",
     "accepted", "가변 클로저가 소유한 캡처를 여러 번 가변 인자로 넘길 수 있다"},
    {"second-reborrow-requires-exclusive-access",
     "fn f(p: &mut Pair) { let q = &mut p; let r = &q.left; let s = &mut q.left; s.id = r.id; }\n",
     "4:63: [E_BORROW] cannot borrow 'q.left' while it is already borrowed",
     "공유로 다시 빌린 참조가 살아 있는 동안 같은 필드를 가변으로 다시 빌릴 수 없다"},
    {"array-write-explicit-mutable-argument",
     "struct Row { a: [i32; 2]; }\nfn change(r: &mut Row) -> i32 { r.a[1] = 77; 0 }\n"
     "fn f() { var p = Row { a: [0; 2] }; p.a[0] = change(&mut p); }\n",
     "6:53: [E_BORROW] cannot change 'p' while evaluating an index into its owned value",
     "첨자 대입의 오른쪽에서 대상 배열의 소유자를 가변 인자로 빌릴 수 없다"},
    {"array-write-forwarded-mutable-argument",
     "struct Row { a: [i32; 2]; }\nfn change(r: &mut Row) -> i32 { r.a[1] = 77; 0 }\n"
     "fn f(p: &mut Row) { p.a[0] = change(p); }\n",
     "6:37: [E_BORROW] cannot change 'p' while evaluating an index into its owned value",
     "가변 참조를 그대로 넘겨도 같은 첨자 대입 충돌을 잡는다"},
    {"array-write-other-mutable-argument",
     "struct Row { a: [i32; 2]; }\nfn change(r: &mut Row) -> i32 { r.a[1] = 77; 0 }\n"
     "fn f(p: &mut Row, other: &mut Row) { p.a[0] = change(other); }\n",
     "accepted", "첨자 대입과 독립된 가변 매개변수는 그대로 넘길 수 있다"},
    {"mutable-borrow-of-capture-requires-fnmut",
     "struct Row { a: [i32; 2]; }\nfn change(r: &mut Row) -> i32 { r.a[1] = 77; 0 }\n"
     "fn f() { var p = Row { a: [0; 2] }; let bump = move || { change(&mut p) }; }\n",
     "6:37: [E_TYPE] a FnMut closure must be bound with var",
     "캡처한 구조체를 가변으로 빌려주는 클로저는 FnMut으로 분류한다"},
    {"move-before-live-join", "fn inspect(flag: bool, g: Token) {\n"
     "    if flag { let moved = g; }\n    let again = g;\n}\n",
     "6:17: [E_MOVE] use of moved value 'g'", "살아 있는 두 경로 중 하나에서 소비하면 합류 뒤 재사용할 수 없다"},
    {"move-before-return", "fn inspect(flag: bool, g: Token) {\n"
     "    if flag { let moved = g; return; }\n    let again = g;\n}\n",
     "accepted", "반환한 경로의 이동은 합류 뒤 살아 있는 경로에 전파되지 않는다"},
    {"move-field-then-sibling", "fn inspect(p: Pair) {\n"
     "    let left = p.left;\n    let right = p.right;\n}\n",
     "accepted", "서로 겹치지 않는 필드는 따로 이동할 수 있다"},
    {"move-field-then-whole", "fn inspect(p: Pair) {\n"
     "    let left = p.left;\n    let whole = p;\n}\n",
     "6:17: [E_MOVE] use of partially moved value 'p': field 'p.left' was moved",
     "부모 재사용 진단은 옮긴 필드와 부모를 다시 쓴 위치를 보고한다"},
    {"move-nested-field-twice", "fn inspect(p: Pair) {\n"
     "    let left = p.left;\n    io::println(p.left.id);\n}\n",
     "6:19: [E_MOVE] use of moved value 'p.left'", "더 깊은 필드 조회는 먼저 이동된 접두 경로를 진단한다"},
    // 아래 열두 행은 tools/mutate.py의 ownership.cpp 생존 변이에서 골랐다(review/mutation/ownership.json).
    {"contract-borrows-parameter", "fn take(t: Token) -> bool { t.id > 0 }\n"
     "fn check(t: Token) -> i32 pre(take(t)) { t.id }\n",
     "5:36: [E_MOVE] cannot move 't': it is only borrowed here",
     "계약은 매개변수를 관찰만 한다. 계약 검사 전에 매개변수를 대여로 표시하지 않으면 술어가 값을 옮겨도 통과한다"},
    {"pre-sees-entry-state", "fn take(t: Token) -> i32 { t.id }\n"
     "fn spend(t: Token) -> i32 pre(t.id > 0) { take(t) }\n",
     "accepted", "사전 조건은 진입 시점의 상태로 본다. 본문 끝의 상태로 보면 본문이 옮긴 매개변수를 읽는 사전 조건을 잘못 거부한다"},
    {"post-sees-returned-state", "fn take(t: Token) -> i32 { t.id }\n"
     "fn spend(t: Token) -> i32 post(r: t.id == r) { take(t) }\n",
     "5:35: [E_MOVE] use of moved value 't'",
     "사후 조건은 정상 반환 경로의 상태로 본다. 본문 끝의 꼬리 식 반환을 기록하지 않으면 본문이 옮긴 값을 읽는 사후 조건을 놓친다"},
    {"assign-moves-source", "fn inspect(g: Token) {\n"
     "    var x = Token { id: 0 };\n    x = g;\n    let again = g;\n}\n",
     "7:17: [E_MOVE] use of moved value 'g'", "대입의 오른쪽은 이동한다. 대입 대상만 보고 오른쪽을 검사하지 않으면 대입으로 옮긴 값의 재사용을 놓친다"},
    {"loop-reassigned-var", "fn inspect(n: i32, c: bool) {\n"
     "    var g = Token { id: 0 };\n    for i in 0..n {\n"
     "        if c { let moved = g; } else { g = Token { id: i }; }\n    }\n}\n",
     "7:28: [E_MOVE] use of moved value 'g'",
     "다시 대입하는 var는 반복의 다음 바퀴에서 실제로 옮긴 값을 쓰는 위치를 보고한다. 재대입 표시를 잃으면 반복문 머리의 일반 진단으로 바뀐다"},
    {"break-value-moves", "fn inspect(g: Token) -> Token {\n"
     "    let out = loop { break g; };\n    let again = g;\n    out\n}\n",
     "6:17: [E_MOVE] use of moved value 'g'", "`break 값`의 값은 반복문 밖으로 이동한다. 값을 검사하지 않으면 그 뒤의 재사용을 놓친다"},
    {"match-arms-start-from-subject", "fn take(t: Token) -> i32 { t.id }\n"
     "fn inspect(code: i32, g: Token) -> i32 {\n"
     "    match code {\n        1 => take(g),\n        _ => take(g),\n    }\n}\n",
     "accepted", "match의 갈래는 모두 대상 식을 평가한 직후의 상태에서 시작한다. 앞 갈래의 이동을 다음 갈래로 넘기면 갈래마다 한 번씩 옮기는 정상 코드를 거부한다"},
    {"expression-return-records-moves", "fn take(t: Token) -> i32 { t.id }\n"
     "fn hand(t: Token, code: i32) -> i32 post(r: t.id > 0) {\n"
     "    let v: i32 = match code { 1 => return take(t), _ => 0 };\n    v\n}\n",
     "5:45: [E_MOVE] use of moved value 't'",
     "식 위치의 return도 정상 반환이다. 반환 값의 이동이나 그 반환 경로를 기록하지 않으면 사후 조건이 옮긴 값을 읽는 것을 놓친다"},
    {"expression-return-ends-path", "fn take(t: Token) -> i32 { t.id }\n"
     "fn hand(t: Token, code: i32) -> i32 {\n"
     "    let v: i32 = match code { 1 => return take(t), _ => 0 };\n    take(t) + v\n}\n",
     "accepted", "식 위치의 return 뒤는 도달하지 못한다. 그 갈래의 이동을 합류로 넘기면 다른 갈래에서만 이어지는 정상 코드를 거부한다"},
    {"struct-update-moves-fields", "fn inspect(p: Pair, g: Token) {\n"
     "    let q = Pair { left: g, ..p };\n    let again = g;\n}\n",
     "6:17: [E_MOVE] use of moved value 'g'", "갱신 리터럴의 명시 필드 값도 이동한다. 상속 필드만 검사하면 명시 필드로 옮긴 값의 재사용을 놓친다"},
    {"destructor-temporary-field", "struct Guard { inner: Token; ~Guard() { io::println(\"drop\"); } }\n"
     "fn make() -> Guard { Guard { inner: Token { id: 1 } } }\n"
     "fn inspect() {\n    let t = make().inner;\n}\n",
     "7:20: [E_MOVE] cannot move field 'inner' out of a value whose type has a destructor",
     "소멸자가 있는 임시 값에서도 필드를 옮길 수 없다. 이름 붙은 장소만 검사하면 소멸자가 옮겨 간 필드를 다시 해제한다"},
    {"while-let-body-repeats", "enum Step { More(i32), Done }\nfn next() -> Step { Step::Done }\n"
     "fn take(t: Token) -> i32 { t.id }\nfn inspect(g: Token) {\n"
     "    while let Step::More(n) = next() {\n        take(g);\n    }\n}\n",
     "8:5: [E_MOVE] loop may move 'g' more than once",
     "while let의 본문도 반복된다. 패턴 갈래의 본문을 반복 분석에서 빼면 바퀴마다 같은 값을 옮기는 것을 놓친다"},
    // 아래 두 행은 동치로 잘못 기록했던 생존 변이(193:26:or-and, 196:20:ge-gt)를 교차 검증에서 구별한 입력이다.
    {"diverging-return-has-no-return-state", "fn take(t: Token) -> i32 { t.id }\n"
     "fn f(t: Token) -> i32 post(r: take(t) > 0) { return loop { }; }\n",
     "accepted",
     "반환 값 식이 발산하면 정상 반환이 없어 사후 조건을 평가하지 않는다. 죽은 상태의 return을 반환 상태로 기록하면 "
     "평가되지 않는 사후 조건의 이동을 거부한다"},
    {"post-result-reuses-loop-local-id", "fn take(t: Token) -> i32 { t.id }\n"
     "fn f(c: bool) -> i32 post(r: r > 0) {\n"
     "    while c { let g = Token { id: 1 }; let v = take(g); return v; }\n    1\n}\n",
     "accepted",
     "반환 상태에는 매개변수의 이동만 담는다. 첫 지역 바인딩의 이동까지 담으면 반복문이 끝나 그 ID를 다시 받은 결과 "
     "바인딩을 옮긴 값으로 본다"},
    // 아래 행은 측정 1에서 미처리로 남은 생존 변이를 2026-11-28에 다시 보며 골랐다. 행마다 그 변이 처리계에서만
    // 판정이 달라지는 가장 작은 입력이고, 놓칠 결함을 pins에 적었다.
    {"destructor-self-is-borrowed", "struct Holder { g: Token; ~Holder() { let x = self; } }\n",
     "4:47: [E_MOVE] cannot move 'self': it is only borrowed here", "소멸자의 self는 빌린 값이다. 소멸자의 self를 빌린 값으로 표시하지 않으면 소멸자 안에서 self 전체를 옮기는 것을 놓친다"},
    {"post-binding-shadows-parameter", "fn f(r: Token) -> Token post(r: r.id > 0) { r }\n",
     "accepted", "사후 조건의 결과 바인딩은 같은 이름의 매개변수를 가린다. 바인딩을 선언하지 않으면 본문이 옮긴 매개변수를 읽은 것으로 본다"},
    {"post-binding-ends-with-its-contract", "fn f(r: Token) -> Token post(r: r.id > 0) post(r.id > 0) { r }\n",
     "4:48: [E_MOVE] use of moved value 'r'", "결과 바인딩은 그 계약 안에서만 보인다. 계약의 스코프를 닫지 않으면 다음 계약의 r을 본문이 옮긴 매개변수 대신 앞 계약의 결과로 본다"},
    {"irrefutable-let-else-skips-else", "fn take(t: Token) -> i32 { t.id }\n" "fn f(t: Token, v: i32) -> i32 post(r: t.id > 0) {\n" "    let x = v else { take(t); return 0; };\n" "    x\n" "}\n",
     "accepted", "반박할 수 없는 패턴의 let-else는 else 블록을 실행하지 않는다. else의 반환을 반환 상태로 기록하면 사후 조건을 잘못 거부한다"},
    {"let-else-keeps-text-loan", "fn f() {\n" "    var owner = String::from(\"before\");\n" "    let view = &owner else { return; };\n" "    owner = String::from(\"after\");\n" "    io::println(view);\n" "}\n",
     "7:5: [E_BORROW] cannot change 'owner' while a shared string reference is live", "let-else로 받은 문자열 뷰도 소유자를 빌린다. 뷰가 살아 있는 동안 소유자를 바꾸면 거부한다"},
    {"code-after-return-statement", "fn take(t: Token) -> i32 { t.id }\n" "fn f(g: Token) {\n" "    take(g);\n" "    return;\n" "    take(g);\n" "}\n",
     "accepted", "return 문 뒤의 문장은 도달하지 못한다. 그 안의 재사용은 이동 오류가 아니다"},
    {"compound-assignment-reads-target-first", "struct Dial { n: i32;\n" "  fn g(&mut self, v: i32) -> i32 { v }\n" "  fn h(&mut self) -> i32 { self.g({ self.n += return 0; 1 }) }\n" "}\n",
     "6:42: [E_BORROW] cannot access 'self.n' while it is borrowed as a mutable method receiver", "복합 대입은 대상을 먼저 읽는다(평가 순서는 왼쪽에서 오른쪽, docs/04-dual-execution.md). 배타 수신자로 빌린 self의 필드를 인자 안에서 복합 대입하면 오른쪽이 끝나지 않아도 거부한다. 대상을 읽음으로 검사하지 않으면 오른쪽이 발산할 때 충돌을 놓친다"},
    {"move-closure-field-assignment-is-mutation", "struct S { n: i32; }\n" "fn f() {\n" "    var s = S { n: 0 };\n" "    let bump = move || { s.n = 1; };\n" "}\n",
     "7:5: [E_TYPE] a FnMut closure must be bound with var", "캡처한 구조체의 필드에 대입하는 클로저는 FnMut이라 var로 묶어야 한다. 대입을 캡처 변경으로 알리지 않으면 let에 묶은 변경 클로저를 받는다"},
    {"format-reads-moved-value", "fn take(t: Token) -> i32 { t.id }\n" "fn f(t: Token) {\n" "    take(t);\n" "    io::println(f\"{t.id}\");\n" "}\n",
     "7:20: [E_MOVE] use of moved value 't'", "형식 문자열의 피연산자도 값을 읽는다. 피연산자를 검사하지 않으면 옮긴 값을 형식 문자열에서 읽는 것을 놓친다"},
    {"move-closure-vec-push-is-mutation", "struct S { items: Vec<i32>; }\n" "fn f() {\n" "    var s = S { items: Vec::<i32>::new() };\n" "    let add = move || { s.items.push(1); };\n" "}\n",
     "7:5: [E_TYPE] a FnMut closure must be bound with var", "캡처한 구조체의 Vec 필드에 넣는 클로저도 FnMut이다. 수신자 변경을 캡처 변경으로 알리지 않으면 let에 묶은 변경 클로저를 받는다"},
    {"spawn-is-suspension", "async fn job() {}\n" "async fn f() {\n" "    let xs = Vec::<i32>::new();\n" "    task::scope(async |s| { for _ in &xs { s.spawn(job()); } }).await;\n" "}\n",
     "7:46: [E_BORROW] a shared Vec iteration cannot live across a suspension", "spawn은 중단 지점이다. 중단 지점으로 보지 않으면 공유 Vec 순회가 spawn을 넘어 살아 있는 것을 놓친다"},
    {"question-error-edge-returns", "fn take(t: Token) -> i32 { t.id }\n" "fn g() -> Result<i32> { Ok(1) }\n" "fn f(t: Token) -> Result<i32> post(r: t.id > 0) {\n" "    take(t);\n" "    g()?;\n" "    loop { }\n" "}\n",
     "6:39: [E_MOVE] use of moved value 't'", "?의 오류 간선은 정상 반환이다. 그 경로만 반환하는 함수에서도 사후 조건이 옮긴 매개변수를 읽으면 거부한다"},
    {"optional-chain-error-edge-returns", "fn take(t: Token) -> i32 { t.id }\n" "struct Box1 { v: i32; }\n" "fn g() -> Result<Box1> { Ok(Box1 { v: 1 }) }\n" "fn f(t: Token) -> Result<i32> post(r: t.id > 0) {\n" "    take(t);\n" "    let x = g()?.v;\n" "    loop { }\n" "}\n",
     "7:39: [E_MOVE] use of moved value 't'", "?.의 오류 간선도 정상 반환이다. 기록하지 않으면 그 경로로만 반환하는 함수의 사후 조건이 옮긴 값을 읽는 것을 놓친다"},
    {"optional-chain-reads-base", "struct Box1 { v: i32; }\n" "fn g() -> Result<Box1> { Ok(Box1 { v: 1 }) }\n" "fn f() -> Result<i32> {\n" "    let r = g();\n" "    let moved = r;\n" "    let x = r?.v;\n" "    let _ = moved;\n" "    Ok(x)\n" "}\n",
     "9:13: [E_MOVE] use of moved value 'r'", "?.의 앞 식도 값을 쓴다. 앞 식을 검사하지 않으면 옮긴 Result에 ?.를 쓰는 것을 놓친다"},
    {"optional-chain-checks-continuation", "fn take(t: Token) -> i32 { t.id }\n" "struct Box1 { v: i32; fn add(&self, t: Token) -> i32 { self.v + t.id } }\n" "fn g() -> Result<Box1> { Ok(Box1 { v: 1 }) }\n" "fn f(t: Token) -> Result<i32> {\n" "    take(t);\n" "    let x = g()?.add(t);\n" "    Ok(x)\n" "}\n",
     "9:22: [E_MOVE] use of moved value 't'", "?. 뒤의 호출 인자도 검사한다. 뒤쪽을 건너뛰면 그 인자로 옮긴 값을 다시 쓰는 것을 놓친다"},
    {"break-arm-ends-path", "fn take(t: Token) -> i32 { t.id }\n" "fn f(g: Token, c: i32) -> i32 {\n" "    loop {\n" "        match c { 1 => break take(g), _ => 0 };\n" "        return take(g);\n" "    }\n" "}\n",
     "accepted", "break로 끝나는 match 갈래는 match 뒤로 이어지지 않는다. 그 갈래의 이동을 다른 갈래와 합치면 정상 코드를 거부한다"},
    {"irrefutable-if-let-runs-then", "fn take(t: Token) -> i32 { t.id }\n" "fn f(g: Token, v: i32) {\n" "    if let x = v { take(g); }\n" "    take(g);\n" "}\n",
     "7:10: [E_MOVE] use of moved value 'g'", "반박할 수 없는 if let의 본문은 반드시 실행되고 else는 실행되지 않는다. 본문 대신 else를 건너뛰지 않으면 본문의 이동을 놓친다"},
    {"if-let-else-moves", "fn take(t: Token) -> i32 { t.id }\n" "fn f(g: Token, o: Option<i32>) {\n" "    if let Some(x) = o { io::println(x); } else { take(g); }\n" "    take(g);\n" "}\n",
     "7:10: [E_MOVE] use of moved value 'g'", "반박할 수 있는 if let의 else 갈래 이동도 합류 뒤에 남는다. else를 늘 건너뛰면 그 이동을 놓친다"},
    {"task-scope-body-moves", "fn take(t: Token) -> i32 { t.id }\n" "async fn f(g: Token) {\n" "    task::scope(async |s| { take(g); }).await;\n" "    take(g);\n" "}\n",
     "7:10: [E_MOVE] use of moved value 'g'", "task::scope 본문의 이동은 스코프 뒤에 남는다. 본문을 분석하지 않으면 스코프 안에서 옮긴 값의 재사용을 놓친다"},
    {"timeout-deadline-moves", "fn take(t: Token) -> i32 { t.id }\n" "async fn f(g: Token) {\n" "    let ok = task::timeout_at(take(g), async |s| { }).await;\n" "    take(g);\n" "}\n",
     "7:10: [E_MOVE] use of moved value 'g'", "task::timeout_at의 기한 식도 값을 옮긴다. 기한 식을 분석하지 않으면 그 이동을 놓친다"},
    {"timeout-body-may-be-skipped", "fn take(t: Token) -> i32 { t.id }\n" "async fn f() {\n" "    var x = Token { id: 0 };\n" "    take(x);\n" "    let ok = task::timeout_at(1, async |s| {\n" "        x = Token { id: 1 };\n" "        let inner = task::timeout_at(1, async |t| { }).await;\n" "    }).await;\n" "    take(x);\n" "}\n",
     "12:10: [E_MOVE] use of moved value 'x'", "시간 제한 본문은 실행되지 않을 수 있다. 본문 안에서 다시 대입했어도 본문 앞에서 옮긴 값은 뒤에서 쓸 수 없다(안쪽 시간 제한이 끝난 뒤에도 바깥 상태로 합친다)"},
    {"contract-cannot-loan-cell-parameter", "fn read(p: &Cell<i32>) -> i32 { p.get() }\n" "fn f(c: Cell<i32>) -> i32 pre(read(&c) > 0) { 1 }\n",
     "5:37: [E_MOVE] cannot take a shared Cell reference to 'c': it is only borrowed here", "계약 안의 매개변수는 빌린 값이라 공유 Cell 참조(&c)를 만들 수 없다. 빌린 바인딩을 확인하지 않으면 계약이 매개변수를 빌려줄 수 있다"},
    {"struct-literal-moves-fields", "fn f(g: Token) {\n" "    let q = Pair { left: g, right: Token { id: 1 } };\n" "    let again = g;\n" "}\n",
     "6:17: [E_MOVE] use of moved value 'g'", "구조체 리터럴의 필드 값은 이동한다. 필드 식을 분석하지 않으면 리터럴로 옮긴 값의 재사용을 놓친다"},
    {"diverging-default-argument", "fn take(t: Token) -> i32 { t.id }\n" "fn stop(x: i32 = loop { }) -> i32 { x }\n" "fn f(g: Token) {\n" "    take(g);\n" "    stop();\n" "    take(g);\n" "}\n",
     "accepted", "기본 인자가 끝나지 않는 호출은 never 타입이라 그 뒤는 도달하지 못한다. 발산하는 식 뒤를 살아 있는 경로로 두면 도달하지 못하는 재사용을 거부한다"},
    {"consumed-closure-called-before-arguments", "fn consume(t: Token) {}\n" "fn f(t: Token) {\n" "    let once = move |n: i32| { consume(t); };\n" "    once(1);\n" "    once(return);\n" "}\n",
     "8:5: [E_MOVE] use of moved value 'once'", "호출은 피호출 클로저를 인자보다 먼저 쓴다(왼쪽에서 오른쪽). 이미 소비한 FnOnce 클로저를 다시 부르면 인자가 끝나지 않아도 거부한다. 인자를 평가한 뒤에만 소비를 검사하면 인자가 발산할 때 놓친다"},
    {"receiver-of-indexed-element", "struct Dial { v: i32; fn read2(&self, n: i32) -> i32 { self.v + n } }\n" "fn drop_all(ps: [Dial; 1]) -> i32 { 0 }\n" "fn f() {\n" "    let ps = [Dial { v: 1 }];\n" "    ps[0].read2(drop_all(ps));\n" "}\n",
     "8:26: [E_MOVE] cannot move or change 'ps' while a shared structure reference is live", "배열 원소를 공유 수신자로 빌리는 동안 뒤 인자가 배열을 옮기면 거부한다. 인덱스 투영을 벗겨 배열 장소를 찾지 못하면 대여를 놓친다"},
    {"text-argument-loan-lasts-for-call", "fn show(s: &str, n: i32) { io::println(s); }\n" "fn f() {\n" "    var owner = String::from(\"before\");\n" "    show(&owner, { owner = String::from(\"after\"); 1 });\n" "}\n",
     "7:20: [E_BORROW] cannot change 'owner' while a shared string reference is live", "앞 인자의 문자열 대여는 호출이 끝날 때까지 이어진다. 인자의 대여를 모으지 않으면 뒤 인자에서 소유자를 바꾸는 것을 놓친다"},
    {"cell-loan-ends-with-call", "fn read(p: &Cell<i32>) -> i32 { p.get() }\n" "fn f() { var c = Cell::new(0); read(&c); c = Cell::new(1); }\n",
     "accepted", "호출 인자의 공유 Cell 참조는 호출이 끝나면 풀린다. 정리하지 않으면 호출 뒤 셀을 바꾸는 정상 코드를 거부한다"},
    {"format-loan-lasts-for-operands", "fn f() {\n" "    var owner = String::from(\"before\");\n" "    io::println(f\"{&owner}{ { owner = String::from(\"after\"); 1 } }\");\n" "}\n",
     "6:31: [E_BORROW] cannot change 'owner' while a shared string reference is live", "형식 문자열 앞 피연산자의 대여는 뒤 피연산자를 평가하는 동안 이어진다. 피연산자의 대여를 모으지 않으면 뒤에서 소유자를 바꾸는 것을 놓친다"},
    {"format-loan-ends-with-expression", "fn f() {\n" "    var owner = String::from(\"before\");\n" "    let shown = f\"{&owner}\";\n" "    owner = String::from(\"after\");\n" "    io::println(shown);\n" "}\n",
     "accepted", "형식 문자열이 만든 소유 문자열은 소유자를 빌리지 않는다. 피연산자의 대여를 식이 끝날 때 풀지 않으면 뒤의 정상 재대입을 거부한다"},
    {"option-comparison-reads-left", "fn drop_text(s: String?) {}\n" "fn f() -> bool {\n" "    let o: String? = Some(String::from(\"a\"));\n" "    drop_text(o);\n" "    o == None\n" "}\n",
     "8:5: [E_MOVE] use of moved value 'o'", "Option 비교의 왼쪽도 값을 읽는다. 왼쪽을 검사하지 않으면 옮긴 값의 비교를 놓친다"},
    {"while-true-exits-only-by-break", "fn take(t: Token) -> i32 { t.id }\n" "fn f() {\n" "    var x = Token { id: 0 };\n" "    take(x);\n" "    while true { x = Token { id: 1 }; break; }\n" "    take(x);\n" "}\n",
     "accepted", "while true는 break로만 빠져나간다. 머리의 상태를 출구로 보면 본문에서 다시 대입한 값을 옮긴 것으로 본다"},
    {"continue-drops-loop-local", "fn take(t: Token) -> i32 { t.id }\n" "fn f(c: bool, n: i32) -> i32 {\n" "    for i in 0..n { let t = Token { id: i }; if c { take(t); continue; } }\n" "    0\n" "}\n",
     "accepted", "continue 앞에서 옮긴 반복문 지역 값은 다음 바퀴의 이동이 아니다. continue 간선에서 지역 바인딩을 지우지 않으면 바퀴마다 새로 만든 값을 여러 번 옮긴다고 본다"},
    {"break-drops-loop-local", "fn take(t: Token) -> i32 { t.id }\n" "fn f() -> i32 {\n" "    loop { let t = Token { id: 1 }; take(t); break; }\n" "    let u = Token { id: 2 };\n" "    take(u)\n" "}\n",
     "accepted", "break 앞에서 옮긴 반복문 지역 값은 반복문 뒤의 새 바인딩과 상관없다. break 간선에서 지역 바인딩을 지우지 않으면 그 ID를 다시 받은 새 바인딩을 옮긴 값으로 본다"},
    {"match-subject-text-loan", "fn f() {\n" "    var owner = String::from(\"a\");\n" "    match &owner { v => { owner = String::from(\"b\"); io::println(v); } }\n" "}\n",
     "6:27: [E_BORROW] cannot change 'owner' while a shared string reference is live", "문자열 뷰를 대상으로 한 match의 갈래는 그 대여 안에 있다. 대상의 대여를 갈래 스코프에 두지 않으면 갈래 안에서 소유자를 바꾸는 것을 놓친다"},
    {"scope-binder-shadows-outer", "fn take(t: Token) -> i32 { t.id }\n" "async fn job() {}\n" "async fn f() {\n" "    let s = Token { id: 1 };\n" "    take(s);\n" "    task::scope(async |s| { s.spawn(job()); }).await;\n" "}\n",
     "accepted", "스코프 바인더는 같은 이름의 바깥 값을 가린다. 바인더를 선언하지 않으면 바인더 사용을 옮긴 바깥 값의 사용으로 본다"},
    {"scope-body-scope-ends", "async fn f() {\n" "    var c = Cell::new(0);\n" "    {\n" "        let r = &c;\n" "        task::scope(async |s| { }).await;\n" "    }\n" "    c = Cell::new(1);\n" "}\n",
     "accepted", "task::scope의 스코프는 본문 뒤에 닫힌다. 닫지 않으면 바깥 블록의 Cell 참조가 블록 뒤에도 남아 정상 재대입을 거부한다"},
    {"index-reads-receiver", "fn f() -> i32 {\n" "    let xs = [Token { id: 1 }];\n" "    let ys = xs;\n" "    xs[0].id\n" "}\n",
     "7:5: [E_MOVE] use of moved value 'xs'", "인덱스의 수신자도 값을 읽는다. 수신자를 검사하지 않으면 옮긴 배열의 인덱싱을 놓친다"},
    {"index-holds-only-indexed-field", "fn take(t: Token) -> i32 { t.id }\n" "struct Bag { items: Vec<i32>; tok: Token; }\n" "fn f(bag: Bag) -> i32 {\n" "    bag.items[take(bag.tok)]\n" "}\n",
     "accepted", "인덱스를 평가하는 동안 막는 것은 인덱싱하는 필드뿐이다. 필드 장소를 찾은 뒤에도 투영을 벗기면 형제 필드의 정상 이동을 거부한다"},
    {"index-of-call-result", "fn pick(n: i32) -> Vec<i32> { Vec::<i32>::new() }\n" "fn f() -> i32 {\n" "    var n: i32 = 1;\n" "    pick(n)[{ n = 2; 0 }]\n" "}\n",
     "accepted", "호출 결과를 인덱싱하면 호출 인자는 인덱스 평가 동안 막히지 않는다. 호출 식까지 투영처럼 벗기면 인자 변수의 정상 변경을 거부한다"},
    {"assignment-under-mutable-receiver", "struct Dial { amount: i32; fn replace(&mut self, n: i32) { self.amount = n; } }\n" "fn f() {\n" "    var dial = Dial { amount: 1 };\n" "    dial.replace({ dial = Dial { amount: 3 }; 2 });\n" "}\n",
     "7:20: [E_BORROW] cannot access 'dial' while it is borrowed as a mutable method receiver", "배타 수신자로 빌린 값에 인자 안에서 통째로 대입하면 거부한다. 대입 대상의 수신자 대여를 확인하지 않으면 놓친다"},
    {"index-allows-other-variable", "fn f() -> i32 {\n" "    let xs = Vec::<i32>::new();\n" "    var n: i32 = 1;\n" "    xs[{ n = 2; 0 }]\n" "}\n",
     "accepted", "인덱스 평가 중에도 수신자가 아닌 변수는 바꿀 수 있다. 바인딩과 경로 겹침 중 하나만 보면 다른 변수의 변경을 충돌로 본다"},
    {"struct-update-temporary-base", "fn take(t: Token) -> i32 { t.id }\n" "fn mk(t: Token) -> Pair { Pair { left: t, right: Token { id: 2 } } }\n" "fn f(t: Token) {\n" "    take(t);\n" "    let q = Pair { left: Token { id: 3 }, ..mk(t) };\n" "}\n",
     "8:48: [E_MOVE] use of moved value 't'", "갱신 리터럴의 임시 기반 식도 검사한다. 기반 식을 분석하지 않으면 그 호출 인자로 옮긴 값의 재사용을 놓친다"},
    {"struct-update-copies-from-moved", "struct Rec { tok: Token; n: i32; }\n" "fn f(r: Rec) {\n" "    let q = r;\n" "    let z = Rec { tok: Token { id: 1 }, ..r };\n" "}\n",
     "7:43: [E_MOVE] use of moved value 'r'", "갱신 리터럴이 복사하는 필드도 옮긴 기반에서는 읽을 수 없다. 복사 필드를 확인하지 않으면 옮긴 값을 읽는 것을 놓친다"},
    {"struct-update-several-owned-fields", "struct Trio { left: Token; right: Token; n: i32; }\n" "fn f(t: Trio) {\n" "    let z = Trio { n: 1, ..t };\n" "}\n",
     "accepted", "갱신 리터럴은 상속하는 소유 필드를 하나씩 옮긴다. 필드 경로를 되돌리지 않으면 두 번째 필드를 첫 필드 아래 경로로 보아 정상 코드를 거부한다"},
    {"timeout-cancel-keeps-unread-result", "fn parse(raw: i32) -> Result<u8> { Ok(u8::try_from(raw)?) }\n" "async fn f() -> Result<void> {\n" "    var r = parse(1);\n" "    r?;\n" "    let ok = task::timeout_at(1, async |s| {\n" "        r = parse(2);\n" "        let inner = task::timeout_at(1, async |t| { }).await;\n" "        let _ = r;\n" "    }).await;\n" "    r = parse(3);\n" "    r?;\n" "}\n",
     "13:5: [E_TYPE] unused Result in `r` is overwritten; handle it or discard it with `let _ = r;` on every path before assigning",
     "시간 제한 본문이 중단 지점에서 취소되면 본문에서 대입하고 아직 읽지 않은 값이 남는다. 중단 지점의 읽지 않은 값을 취소 경로에 합치지 않으면 그 값을 덮어쓰는 재대입을 놓친다(ANO-010)"},
};

void test_ownership() {
    Table table("ownership", "compiler/prototype/ownership.cpp (합류와 투영의 이동 상태), spec/claims.md (CL-31)");
    for (const OwnershipRow& row : kOwnership) {
        const std::string source = "module ownership;\nstruct Token { id: i32; }\n"
                                   "struct Pair { left: Token; right: Token; }\n" +
                                   std::string(row.source) + "fn main() {}\n";
        table.check(row.id, row.pins, row.expected, attempt([&] {
            salus::check(salus::parse(source));
            return "accepted";
        }));
    }
}

void test_owned_cell() {
    const auto actual = attempt([] {
        const auto program = salus::parse(R"sal(module cells;
fn transfer(value: Cell<i32>) -> Cell<i32> { value }
fn show(before: i32, after: i32) { io::println(f"{before} {after}"); }
fn main() {
    let left = Cell::new(10);
    let right = Cell::new(5);
    let before = left.get();
    left.set(20);
    let moved = transfer(left);
    assert(right.get() == 5);
    show(before, moved.get());
    show(moved.get(), { moved.set(30); moved.get() });
}
)sal");
        std::ostringstream ast_out, mir_out, audit;
        salus::execute(program, ast_out, audit);
        salus::mir::run(salus::mir::lower(program), mir_out, audit, nullptr, {});
        return ast_out.str() + mir_out.str();
    });
    Table table("owned_cell", "P1a 소유 셀");
    table.check("owned-cell/scalar-snapshots", "소유 셀의 읽기는 값의 사본을 만든다",
                "10 20\n20 30\n10 20\n20 30\n", actual);
    const auto diagnostic = [](std::string_view source) {
        return attempt([&] {
            salus::check(salus::parse("module cells;\n" + std::string(source)));
            return std::string("accepted");
        });
    };
    table.check("owned-cell/moved", "다른 바인딩으로 이동한 값은 다시 읽을 수 없다",
                "2:56: [E_MOVE] use of moved value 'cell'",
                diagnostic("fn main() { let cell = Cell::new(0); let moved = cell; cell.get(); }"));
    table.check("owned-cell/held-during-set", "인자를 평가하는 동안 수신자를 이동할 수 없다",
                "3:52: [E_MOVE] cannot change 'cell' while it is borrowed by this call",
                diagnostic("fn take(cell: Cell<i32>) -> i32 { cell.get() }\n"
                           "fn main() { let cell = Cell::new(0); cell.set(take(cell)); }"));
    table.check("owned-cell/wrong-type", "Cell requires a storable value type",
                "2:13: [E_TYPE] unsupported cell type `Cell<void>`; Cell requires a storable value type",
                diagnostic("fn wrong(c: Cell<void>) {}\nfn main() {}"));
    table.check("owned-cell/opaque", "정수와 같은 저장 표현을 쓰더라도 캐스트로 값을 꺼낼 수 없다",
                "2:43: [E_TYPE] Cell cast expects i32 but receives Cell<i32>",
                diagnostic("fn main() { let cell = Cell::new(0); cell as i32; }"));
    table.check("owned-cell/transitive-write", "계약 술어는 함수를 거쳐 셀을 변경할 수 없다",
                "3:20: [E_TYPE] contract predicate calls `change`, which can modify a Cell",
                diagnostic("fn change() -> bool { let c = Cell::new(0); c.set(1); true }\n"
                           "fn main() { assert(change()); }"));
    table.check("owned-cell/noninteger-set", "셀에 저장하는 값은 i32다",
                "2:47: [E_TYPE] value stored in Cell expects i32 but receives bool",
                diagnostic("fn main() { let cell = Cell::new(0); cell.set(true); }"));
    table.check("owned-cell/repeat", "반복 배열은 셀의 암시적 복사를 만들 수 없다",
                "2:51: [E_MOVE] array repetition would copy move-only Cell<i32>",
                diagnostic("fn main() { let cell = Cell::new(0); let copied = [cell; 2]; }"));
    table.check("owned-cell/parallel", "참조 실행기의 CPU 잡에 소유 셀을 넘길 수 없다",
                "3:88: [E_MOVE] cannot pass move-only Cell<i32> to a CPU job in the reference executor",
                diagnostic("fn value(c: Cell<i32>) -> i32 { c.get() }\n"
                           "async fn main() { let c = Cell::new(0); "
                           "task::scope(async |s| { s.spawn_parallel(value(c)); }).await; }"));
    table.check("owned-cell/borrowed-pattern", "패턴 가드에서 잠깐 빌린 값은 셀 변경에 쓸 수 없다",
                "3:100: [E_MOVE] cannot change 'bound': it is only borrowed here",
                diagnostic("enum Wrapped { Value(Cell<i32>), }\n"
                           "fn main() { let cell = Wrapped::Value(Cell::new(0)); "
                           "match cell { Wrapped::Value(bound) if { bound.set(1); true } => {}, _ => {} } }"));
}

void test_shared_cell() {
    Table table("shared_cell", "P1a 지역 공유 대여");
    const auto actual = attempt([] {
        const auto program = salus::parse(R"sal(module shared_cells;
fn update(first: &Cell<i32>, second: &Cell<i32>, next: i32) -> i32 {
    first.set(next);
    second.get()
}
fn main() {
    let owner = Cell::new(10);
    let alias = &owner;
    let updated = update(&owner, alias, 20);
    assert(updated == 20);
    assert(alias.get() == 20);
    owner.set(30);
    io::println(alias.get());
}
)sal");
        std::ostringstream ast_out, mir_out, audit;
        salus::execute(program, ast_out, audit);
        salus::mir::run(salus::mir::lower(program), mir_out, audit, nullptr, {});
        return ast_out.str() + mir_out.str();
    });
    table.check("shared-cell/one-location", "공유 인자와 지역 별칭은 같은 소유 셀의 갱신을 읽는다",
                "30\n30\n", actual);
    const auto diagnostic = [](std::string_view source) {
        return attempt([&] {
            salus::check(salus::parse("module cells;\n" + std::string(source)));
            return std::string("accepted");
        });
    };
    table.check("shared-cell/live-owner-move", "별칭이 스코프에 있는 동안 소유자를 이동할 수 없다",
                "2:59: [E_MOVE] cannot change 'c' while a shared Cell reference is live",
                diagnostic("fn main() { let c = Cell::new(0); let p = &c; let moved = c; }"));
    table.check("shared-cell/live-owner-rebind", "살아 있는 별칭이 가리키는 소유 바인딩을 교체할 수 없다",
                "2:47: [E_MOVE] cannot change 'c' while a shared Cell reference is live",
                diagnostic("fn main() { var c = Cell::new(0); let p = &c; c = Cell::new(1); }"));
    table.check("shared-cell/direct-ref-then-move", "먼저 만든 호출 인자의 공유 대여도 호출 동안 유효하다",
                "3:47: [E_MOVE] cannot change 'c' while a shared Cell reference is live",
                diagnostic("fn consume(p: &Cell<i32>, owned: Cell<i32>) {}\n"
                           "fn main() { let c = Cell::new(0); consume(&c, c); }"));
    table.check("shared-cell/move-then-direct-ref", "이미 이동한 값은 공유 대여할 수 없다",
                "3:47: [E_MOVE] use of moved value 'c'",
                diagnostic("fn consume(owned: Cell<i32>, p: &Cell<i32>) {}\n"
                           "fn main() { let c = Cell::new(0); consume(c, &c); }"));
    table.check("shared-cell/return", "공유 참조를 반환 타입으로 쓰지 못한다",
                "2:16: [E_TYPE] &Cell<i32> is only allowed as a local let binding or synchronous parameter",
                diagnostic("fn escape() -> &Cell<i32> { let c = Cell::new(0); &c }\nfn main() {}"));
    table.check("shared-cell/aggregate", "지역 별칭을 배열로 보관할 수 없다",
                "2:57: [E_TYPE] a shared Cell reference cannot escape its local binding",
                diagnostic("fn main() { let c = Cell::new(0); let p = &c; let xs = [p]; }"));
    table.check("shared-cell/temporary", "임시값을 소유자 자리에서 대여할 수 없다",
                "2:22: [E_TYPE] a shared Cell reference needs a named Cell<i32> owner",
                diagnostic("fn main() { let p = &Cell::new(0); }"));
    table.check("shared-cell/mutable-alias", "별칭 자체는 어휘적 대여 기간 동안 다시 가리킬 수 없다",
                "2:35: [E_TYPE] a shared Cell reference requires an immutable let binding",
                diagnostic("fn main() { let c = Cell::new(0); var p = &c; }"));
    table.check("shared-cell/cpu-job", "CPU 잡에 공유 참조를 보낼 수 없다",
                "3:87: [E_TYPE] a CPU job cannot capture a shared Cell reference",
                diagnostic("fn read(p: &Cell<i32>) -> i32 { p.get() }\n"
                           "async fn main() { let c = Cell::new(0); "
                           "task::scope(async |s| { s.spawn_parallel(read(&c)); }).await; }"));
    table.check("shared-cell/async-parameter", "공유 인자는 동기 함수에서만 받을 수 있다",
                "2:18: [E_TYPE] a shared Cell parameter requires a synchronous function",
                diagnostic("async fn read(p: &Cell<i32>) -> i32 { p.get() }\nfn main() {}"));
    table.check("shared-cell/write-in-assert", "공유 셀을 간접 변경하는 호출은 술어에 넣을 수 없다",
                "3:42: [E_TYPE] contract predicate calls `change`, which can modify a Cell",
                diagnostic("fn change(p: &Cell<i32>) -> bool { p.set(1); true }\n"
                           "fn main() { let c = Cell::new(0); assert(change(&c)); }"));
}

void test_move_closure() {
    Table table("move_closure", "P1a 렌더러 없는 뷰어");
    const auto actual = attempt([] {
        const auto source = std::filesystem::path(__FILE__).parent_path() /
                            "../../review/p1a-semantics/viewer_callback.sal";
        std::ifstream input(source);
        if (!input) return std::string("could not read viewer fixture");
        std::ostringstream text, ast_out, mir_out, audit;
        text << input.rdbuf();
        const auto program = salus::parse(text.str());
        salus::check(program);
        salus::execute(program, ast_out, audit);
        salus::mir::run(salus::mir::lower(program), mir_out, audit, nullptr, {});
        return "executed\n" + ast_out.str() + mir_out.str() + audit.str();
    });
    table.check("move-closure/viewer", "실제 축소 소스의 두 단언이 통과한다", "executed\n", actual);
    const auto diagnostic = [](std::string_view source) {
        return attempt([&] {
            salus::check(salus::parse("module cells;\n" + std::string(source)));
            return std::string("accepted");
        });
    };
    table.check("move-closure/capture-moves-owner", "캡처 이후 원래 소유 셀을 읽을 수 없다",
                "2:67: [E_MOVE] use of moved value 'c'",
                diagnostic("fn main() { let c = Cell::new(0); let read = move || { c.get() }; c.get(); }"));
    table.check("move-closure/capture-shared-ref", "지역 대여를 소유 캡처에 보관할 수 없다",
                "2:68: [E_TYPE] a move closure cannot capture &Cell<i32>; supported captures are owned Cell<i32>, Arc<T>, i32, bool and owned structures",
                diagnostic("fn main() { let c = Cell::new(0); let r = &c; let read = move || { r.get() }; }"));
    table.check("move-closure/capture-borrowed-owner", "공유 대여 중인 소유 셀을 옮길 수 없다",
                "2:58: [E_MOVE] cannot change 'c' while a shared Cell reference is live",
                diagnostic("fn main() { let c = Cell::new(0); let r = &c; let read = move || { c.get() }; }"));
    table.check("move-closure/callable-escape", "지역 호출자를 집합체에 저장할 수 없다",
                "2:56: [E_TYPE] a local move closure can only be called by name",
                diagnostic("fn main() { let read = move || { true }; let stored = [read]; }"));
    table.check("move-closure/argument-type", "호출은 숨은 캡처 인자가 아닌 작성한 인자에 타입 진단을 붙인다",
                "2:58: [E_TYPE] argument 1 (`v`) of `adjust` expects i32 but receives bool",
                diagnostic("fn main() { let adjust = move |v: i32| { v + 1 }; adjust(true); }"));
    table.check("move-closure/pure-context", "단언은 클로저와 별도 함수를 통한 셀의 간접 변경을 거부한다",
                "3:83: [E_TYPE] contract predicate calls `change`, which can modify a Cell",
                diagnostic("fn bump(r: &Cell<i32>) { r.set(1); }\n"
                           "fn main() { let c = Cell::new(0); let change = move || { bump(&c); true }; assert(change()); }"));
    table.check("move-closure/parallel", "인자가 없는 지역 클로저도 병렬 잡으로 제출할 수 없다",
                "2:114: [E_TYPE] a local move closure cannot be submitted as a task",
                diagnostic("async fn main() { let c = Cell::new(0); let read = move || { c.get() }; "
                           "task::scope(async |s| { s.spawn_parallel(read()); }).await; }"));
    table.check("move-closure/reusable-owner", "여러 번 호출하는 클로저에서 캡처한 소유 셀을 꺼낼 수 없다",
                "3:66: [E_MOVE] cannot move captured Cell `c` out of a reusable closure",
                diagnostic("fn consume(c: Cell<i32>) {}\n"
                           "fn main() { let c = Cell::new(0); let action = move || { consume(c); }; action(); }"));
    table.check("move-closure/bare-capture-alias", "캡처의 내부 참조가 암시적 별칭을 만들지 않는다",
                "2:70: [E_MOVE] cannot move captured Cell `c` out of a reusable closure",
                diagnostic("fn main() { let c = Cell::new(0); let action = move || { let alias = c; alias.get() }; action(); }"));
    table.check("move-closure/needs-explicit-borrow", "공유 인자에 캡처를 넘기려면 &를 쓴다",
                "3:63: [E_TYPE] expected &owner or the name of a shared Cell reference",
                diagnostic("fn read(p: &Cell<i32>) -> i32 { p.get() }\n"
                           "fn main() { let c = Cell::new(0); let action = move || { read(c) }; action(); }"));
    table.check("move-closure/definition-only", "클로저를 정의만 하면 바디의 셀 변경이 실행되지 않는다",
                "accepted",
                diagnostic("fn pure() -> bool { let c = Cell::new(0); "
                           "let unused = move || { c.set(1); true }; true }\nfn main() { assert(pure()); }"));
}

void test_unsigned_scalars() {
    Table table("unsigned_scalars", "docs/02-syntax.md §2.3 무손실 수치 변환");
    const auto actual = attempt([] {
        const auto program = salus::parse(R"sal(module widths;
fn widen(small: u8, large: u16) -> i32 {
    let widened: u16 = small as u16;
    (widened as i32) + (large as i32)
}
fn main() {
    let small: u8 = 255;
    let large: u16 = 65535;
    io::println(widen(small, large));
}
)sal");
        std::ostringstream ast_out, mir_out, audit;
        salus::execute(program, ast_out, audit);
        const auto mir = salus::mir::lower(program);
        const auto& widen = mir.functions.front();
        const bool fixed_widths = widen.slots.at(0) == salus::mir::Type::U8 &&
                                   widen.slots.at(1) == salus::mir::Type::U16 &&
            std::any_of(widen.code.begin(), widen.code.end(), [](const auto& instruction) {
                return instruction.op == salus::mir::Op::WidenUnsigned;
            });
        salus::mir::run(mir, mir_out, audit, nullptr, {});
        return yes(fixed_widths) + "\n" + ast_out.str() + mir_out.str();
    });
    table.check("unsigned-scalar/widen", "8비트·16비트 값 전송과 부호 없는 폭 확장",
                "true\n65790\n65790\n", actual);
    const auto narrow = attempt([] {
        salus::check(salus::parse("module widths;\n"
                                  "fn main() {\n    let x: i32 = 300;\n    let y: u8 = x as u8;\n}\n"));
        return std::string("accepted");
    });
    table.check("unsigned-scalar/narrow-as", "정수 타입 전체 범위를 담지 못하면 as를 거부한다",
                "4:19: [E_TYPE] cannot cast i32 to u8 without losing values", narrow);
    const auto diagnostic = [](std::string_view source) {
        return attempt([&] {
            salus::check(salus::parse("module widths;\nfn main() { " + std::string(source) + " }"));
            return std::string("accepted");
        });
    };
    table.check("unsigned-scalar/u8-literal-max", "u8에 256을 저장하지 않는다",
                "2:29: [E_TYPE] u8 literal is out of range [0, 255]", diagnostic("let value: u8 = 256;"));
    table.check("unsigned-scalar/u16-literal-max", "u16에 65536을 저장하지 않는다",
                "2:30: [E_TYPE] u16 literal is out of range [0, 65535]", diagnostic("let value: u16 = 65536;"));
    table.check("unsigned-scalar/negative-literal", "부호 없는 타입의 음수 리터럴을 거부한다",
                "2:29: [E_TYPE] u8 literal is out of range [0, 255]", diagnostic("let value: u8 = -1;"));
    table.check("unsigned-scalar/very-large-literal", "리터럴 변환 중 호스트 정수의 넘침도 거부한다",
                "2:30: [E_TYPE] u16 literal is out of range [0, 65535]",
                diagnostic("let value: u16 = 12345678901234567890;"));
    table.check("unsigned-scalar/narrow-unsigned-as", "런타임 값이 맞아도 더 좁은 폭을 as로 택할 수 없다",
                "2:58: [E_TYPE] cannot cast u16 to u8 without losing values",
                diagnostic("let value: u16 = 255; let narrow: u8 = value as u8;"));
    table.check("unsigned-scalar/implicit-narrow", "현재 i32 값이 맞아도 바인딩이 묵시적으로 자르지 않는다",
                "2:51: [E_TYPE] let narrow expects u8 but receives i32",
                diagnostic("let value: i32 = 42; let narrow: u8 = value;"));
    table.check("unsigned-scalar/implicit-widen", "손실 없는 폭 확장도 명시해야 한다",
                "2:49: [E_TYPE] let wide expects u16 but receives u8",
                diagnostic("let value: u8 = 42; let wide: u16 = value;"));
    table.check("unsigned-scalar/ordinary-arithmetic", "좁은 폭 계산에서 암시적 넘침이나 확장이 일어나지 않는다",
                "2:51: [E_TYPE] u8/u16 arithmetic requires explicit widening, e.g. with `as i32`",
                diagnostic("let value: u8 = 255; let next = value + value;"));
}

void test_block_constants() {
    Table table("block_constants", "docs/02-syntax.md §2.3 컴파일 타임 상수");
    const auto actual = attempt([] {
        const auto program = salus::parse(R"sal(module limits;
fn main() {
    const MAX_BED: u32 = 600;
    const MASK: u32 = (65536 * 65535) + 65535;
    io::println(MAX_BED);
    io::println(MASK);
    io::println(MASK as f64);
}
)sal");
        std::ostringstream ast_out, mir_out, audit;
        salus::execute(program, ast_out, audit);
        const auto mir = salus::mir::lower(program);
        const auto& code = mir.functions.front().code;
        const bool folded = std::none_of(code.begin(), code.end(), [](const auto& instruction) {
            return instruction.op == salus::mir::Op::Binary;
        });
        salus::mir::run(mir, mir_out, audit, nullptr, {});
        return yes(folded) + "\n" + ast_out.str() + mir_out.str();
    });
    table.check("block-const/u32-fold", "상수 초기식은 컴파일할 때 접히고 u32 최댓값을 보존한다",
                "true\n600\n4294967295\n4294967295\n600\n4294967295\n4294967295\n", actual);
    const auto diagnosis = [](std::string_view code, std::string_view expected) {
        const auto result = attempt([&] {
            salus::check(salus::parse("module limits;\nfn main() { " + std::string(code) + " }"));
            return std::string("accepted");
        });
        return result.find(expected) == std::string::npos ? result : std::string("rejected");
    };
    table.check("block-const/runtime-init", "효과 호출을 상수 초기식에서 거부한다",
                "rejected", diagnosis("const VALUE: u32 = io::println(7);",
                                      "[E_TYPE] a compile-time scalar expression can only call a visible constexpr fn"));
    table.check("block-const/overflow", "중간 결과가 타입 범위를 벗어나면 검사에서 거부한다",
                "rejected", diagnosis("const VALUE: u32 = (4294967295 + 1) - 1;",
                                      "[E_TYPE] u32 const expression is out of range [0, 4294967295]"));
    table.check("block-const/underflow", "부호 없는 상수의 뺄셈도 범위를 검사한다",
                "rejected", diagnosis("const VALUE: u32 = 0 - 1;",
                                      "[E_TYPE] u32 const expression is out of range [0, 4294967295]"));
    table.check("block-const/immutable", "선언 뒤 상수 이름에 다시 쓸 수 없다",
                "rejected", diagnosis("const VALUE: u32 = 1; VALUE = 2;", "[E_TYPE] cannot assign"));
    table.check("block-const/literal-bound", "일반 u32 리터럴도 2의 32제곱을 허용하지 않는다",
                "rejected", diagnosis("let value: u32 = 4294967296;",
                                      "[E_TYPE] u32 literal is out of range [0, 4294967295]"));
    table.check("block-const/non-widening-cast", "작은 값도 u32에서 i32로 as 변환할 수 없다",
                "rejected", diagnosis("const VALUE: u32 = 42; let signed = VALUE as i32;",
                                      "[E_TYPE] cannot cast u32 to i32 without losing values"));
}

void test_i64_widening() {
    Table table("i64_widening", "docs/02-syntax.md §2.3 무손실 into");
    const auto actual = attempt([] {
        const auto program = salus::parse(R"sal(module wide;
fn via_into(x: i32) -> i64 { x.into() }
fn echo(n: i64) -> i64 { n }
fn main() {
    let x: i32 = -17;
    let z: i64 = x.into();
    let lower: i64 = -9223372036854775808;
    let upper: i64 = 9223372036854775807;
    let bits: u32 = 4294967295;
    assert(lower < upper);
    io::println(z);
    io::println(via_into(x));
    io::println(echo(bits.into()));
    io::println(lower);
    io::println(upper);
}
)sal");
        std::ostringstream ast_out, mir_out, audit;
        salus::execute(program, ast_out, audit);
        const auto mir = salus::mir::lower(program);
        salus::mir::run(mir, mir_out, audit, nullptr, {});
        return ast_out.str() + mir_out.str();
    });
    const std::string expected = "-17\n-17\n4294967295\n-9223372036854775808\n9223372036854775807\n";
    table.check("i64-widening/evaluate", "대입·반환·인자 문맥과 64비트 경계값", expected + expected, actual);
    const auto diagnosis = [](std::string_view code, std::string_view expected_diagnostic) {
        const auto result = attempt([&] {
            salus::check(salus::parse("module wide;\nfn main() { " + std::string(code) + " }"));
            return std::string("accepted");
        });
        return result.find(expected_diagnostic) == std::string::npos ? result : std::string("rejected");
    };
    table.check("i64-widening/upper-bound", "2의 63제곱을 i64 리터럴로 저장할 수 없다", "rejected",
                diagnosis("let value: i64 = 9223372036854775808;", "[E_TYPE] i64 literal is out of range"));
    table.check("i64-widening/lower-bound", "i64 최솟값보다 작은 값은 거부한다", "rejected",
                diagnosis("let value: i64 = -9223372036854775809;", "[E_TYPE] i64 literal is out of range"));
    table.check("i64-widening/binary64-loss", "현재 값이 맞아도 i64 전체 범위는 f64에 들어가지 않는다", "rejected",
                diagnosis("let value: i64 = 42; let result = value as f64;", "[E_TYPE] cannot cast i64 to f64 without losing values"));
    table.check("i64-widening/integer-loss", "범위를 줄이는 i64 as 변환은 불가하다", "rejected",
                diagnosis("let value: i64 = 42; let result = value as i32;", "[E_TYPE] cannot cast i64 to i32 without losing values"));
    table.check("i64-widening/into-target", "into는 변환의 대상 타입을 문맥에서 알아야 한다", "rejected",
                diagnosis("let value: i32 = 42; let result = value.into();", "[E_TYPE] .into() needs an expected i64 type"));
    table.check("i64-widening/into-loss", "f64는 정수로 무손실 확장할 수 없다", "rejected",
                diagnosis("let value: f64 = 42.0; let result: i64 = value.into();",
                          "[E_TYPE] cannot convert f64 to i64 with .into() without losing values"));
    table.check("i64-widening/implicit", "i64로의 확장도 묵시적으로 일어나지 않는다", "rejected",
                diagnosis("let value: i32 = 42; let result: i64 = value;", "[E_TYPE] let result expects i64 but receives i32"));
}

void test_checked_results() {
    Table table("checked_results", "docs/02-syntax.md §2.3·2.7 범위 변환과 오류 전파");
    const auto result = attempt([] {
        const auto program = salus::parse(R"sal(module checked;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn convert(n: i32) -> Result<u8> {
    let outer = Guard { label: "outer" };
    let value = {
        let inner = Guard { label: "inner" };
        u8::try_from(n)?
    };
    trace::audit("converted");
    Result::Ok(value)
}
fn consume(n: i32) -> Result<void> {
    let caller = Guard { label: "caller" };
    let value = convert(n)?;
    io::println(value);
}
fn show(n: i32) {
    match consume(n) {
        Result::Ok => trace::audit("ok"),
        Result::Err(Error::OutOfRange(_, line, column)) => {
            assert(line == 7);
            assert(column > 0);
            trace::audit("err");
        },
    };
}
fn main() {
    show(-1);
    show(0);
    show(255);
    show(256);
    show(300);
}
)sal");
        std::ostringstream out, audit;
        salus::execute(program, out, audit);
        const auto mir = salus::mir::lower(program);
        std::ostringstream vm_out, vm_audit;
        salus::mir::run(mir, vm_out, vm_audit, nullptr, {});
        return out.str() + audit.str() + vm_out.str() + vm_audit.str();
    });
    const std::string expected =
        "0\n255\naudit:inner\naudit:outer\naudit:caller\naudit:err\n"
        "audit:inner\naudit:converted\naudit:outer\naudit:caller\naudit:ok\n"
        "audit:inner\naudit:converted\naudit:outer\naudit:caller\naudit:ok\n"
        "audit:inner\naudit:outer\naudit:caller\naudit:err\n"
        "audit:inner\naudit:outer\naudit:caller\naudit:err\n";
    table.check("checked-result/propagate-and-drop", "경계를 구분해 Err를 반환하고 스코프를 한 번씩 해제한다",
                expected + expected, result);
    const auto diagnosis = [](std::string_view code, std::string_view expected_diagnostic) {
        const auto actual = attempt([&] {
            salus::check(salus::parse("module checked;\n" + std::string(code)));
            return std::string("accepted");
        });
        return actual.find(expected_diagnostic) == std::string::npos ? actual : std::string("rejected");
    };
    table.check("checked-result/non-result-return", "Result를 반환하지 않는 함수에서 ?를 거부한다",
                "rejected", diagnosis("fn main() { let n = u8::try_from(0)?; }",
                                      "[E_TYPE] `?` requires a function returning Result"));
    table.check("checked-result/non-result-operand", "Result 아닌 피연산자에 ?를 쓰지 않는다",
                "rejected", diagnosis("fn f() -> Result<void> { let n: i32 = 0; n?; } fn main() {}",
                                      "[E_TYPE] `?` expects a Result operand"));
    table.check("checked-result/unused", "Result를 문장으로 버릴 수 없다",
                "rejected", diagnosis("fn main() { u8::try_from(0); }",
                                      "[E_TYPE] unused Result; handle it or bind it with `let _ =`"));
    table.check("checked-result/explicit-ignore", "let _는 명시적 무시다", "accepted",
                attempt([] { salus::check(salus::parse("module checked; fn main() { let _ = u8::try_from(-1); }"));
                             return std::string("accepted"); }));
    table.check("checked-result/predicate-return", "술어에서 ?로 둘러싼 함수를 끝낼 수 없다",
                "rejected", diagnosis("fn f() -> Result<void> { assert(u8::try_from(0)? == 0); } fn main() {}",
                                      "[E_TYPE] `?` cannot return from this context"));
    table.check("checked-result/consumes-operand", "같은 Result를 두 번 전파하지 않는다",
                "rejected", diagnosis("fn f() -> Result<void> { let r = u8::try_from(0); let n = r?; let again = r?; } fn main() {}",
                                      "[E_MOVE]"));
    table.check("checked-result/task-return", "인라인 태스크 본문에서 둘러싼 함수로 전파할 수 없다",
                "rejected", diagnosis("async fn f() -> Result<void> { "
                                      "task::scope(async |s| { let n = u8::try_from(0)?; }).await; } fn main() {}",
                                      "[E_TYPE] `?` cannot return from this context"));

    const auto entry = [](std::string_view body) {
        const auto program = salus::parse("module checked; async fn main() -> Result<void> { "
                                          "time::sleep_until(1).await; " + std::string(body) + " }");
        const auto analysis = salus::detail::analyze(program);
        std::ostringstream out, ast_audit, mir_audit;
        const auto ast = salus::detail::execute_checked(analysis, out, ast_audit, {});
        const auto mir = salus::mir::run(salus::mir::lower(program), out, mir_audit, nullptr, {});
        return describe_return(ast) + '\n' + ast_audit.str() + describe_return(mir) + '\n' + mir_audit.str();
    };
    table.check("checked-result/entry-ok", "AST·MIR 진입점은 암묵적 Ok와 종료 코드 0을 반환한다",
                "return Result<void>:ok status=0\nreturn Result<void>:ok status=0\n",
                attempt([&] { return entry("let value = u8::try_from(0)?;"); }));
    table.check("checked-result/entry-err", "AST·MIR 진입점은 전파한 Err와 종료 코드 1을 반환한다",
                "return Result<void>:err status=1\nsalus: [E_MAIN_ERR] main returned Err\n"
                "return Result<void>:err status=1\nsalus: [E_MAIN_ERR] main returned Err\n",
                attempt([&] { return entry("let value = u8::try_from(-1)?;"); }));
}

struct MirGuardRow {
    const char* id;
    const char* statement;
    const char* expected;
    const char* pins;
};

constexpr MirGuardRow kMirGuards[] = {
    {"i32-add-at-max", "let value: i32 = 2147483646 + 1;",
     "return 2147483647\nstdout:\nbefore\nafter\naudit:\naudit:cleanup\nresult:\nresult i32:2147483647\n",
     "경계 안의 덧셈은 결과를 반환하고 정상 소멸을 실행한다"},
    {"i32-add-overflow", "let value: i32 = 2147483647 + 1;",
     "6:33: [E_RUNTIME] i32 overflow in `+`\nstdout:\nbefore\naudit:\naudit:cleanup\nresult:\n"
     "hit panic.integer-overflow 6:33\n", "넘침은 연산자 위치를 쓰고 결과를 게시하지 않은 채 소멸자를 실행한다"},
    {"i32-divide-zero", "let value: i32 = 9 / 0;",
     "6:24: [E_RUNTIME] i32 division by zero\nstdout:\nbefore\naudit:\naudit:cleanup\nresult:\n"
     "hit panic.integer-div-zero 6:24\n", "0으로 나누기는 정수 넘침과 다른 적중을 보고한다"},
    {"array-last-index", "let value = [5 as i32, 11][1];",
     "return 11\nstdout:\nbefore\nafter\naudit:\naudit:cleanup\nresult:\nresult i32:11\n",
     "마지막 유효 인덱스의 원소를 반환한다"},
    {"array-negative-index", "let value = [5 as i32, 11][-1];",
     "6:31: [E_RUNTIME] array index out of bounds\nstdout:\nbefore\naudit:\naudit:cleanup\nresult:\n"
     "hit panic.index 6:31\n", "음수 인덱스는 여는 대괄호 위치에서 패닉한다"},
    {"array-past-end", "let value = [5 as i32, 11][2];",
     "6:31: [E_RUNTIME] array index out of bounds\nstdout:\nbefore\naudit:\naudit:cleanup\nresult:\n"
     "hit panic.index 6:31\n", "길이와 같은 인덱스는 원소를 읽기 전에 패닉한다"},
    {"array-empty", "let value = [5 as i32; 0][0];",
     "6:30: [E_RUNTIME] array index out of bounds\nstdout:\nbefore\naudit:\naudit:cleanup\nresult:\n"
     "hit panic.index 6:30\n", "길이 0인 반복 배열의 첫 인덱스도 차단한다"},
};

std::string observe_mir(const MirGuardRow& row) {
    const std::string source = "module guards;\nstruct Guard { ~Guard() { trace::audit(\"cleanup\"); } }\n"
                               "fn main() -> i32 {\n    let guard = Guard {};\n    io::println(\"before\");\n    " +
                               std::string(row.statement) + "\n    io::println(\"after\");\n    value\n}\n";
    const auto module = salus::mir::lower(salus::parse(source));
    std::ostringstream out, audit, hits, result_trace;
    salus::RunOptions options;
    options.result_trace = &result_trace;
    const auto ending = attempt([&] {
        return describe_return(salus::mir::run(module, out, audit, &hits, options));
    });
    std::string observation = ending + "\nstdout:\n" + out.str() + "audit:\n" + audit.str() +
                              "result:\n" + result_trace.str();
    std::istringstream hit_lines(hits.str());
    for (std::string hit; std::getline(hit_lines, hit);) {
        if (hit.starts_with("hit panic.")) observation += hit + '\n';
    }
    return observation;
}

void test_mir_guards() {
    Table table("mir_guards", "compiler/prototype/mir.hpp (명령 위치), compiler/prototype/mir_vm.cpp (검사·패닉·되감기)");
    for (const MirGuardRow& row : kMirGuards) {
        table.check(row.id, row.pins, row.expected, attempt([&] { return observe_mir(row); }));
    }
}

struct MirInputRow {
    const char* id;
    const char* bytes;
    std::ios::iostate state;
    const char* expected;
    const char* pins;
};

constexpr const char* kReadFailure =
    "6:17: [E_RUNTIME] cannot read a UTF-8 input line\nstdout:\nbefore\naudit:\naudit:cleanup\n";

const MirInputRow kMirInput[] = {
    {"read-badbit", "tail", std::ios::badbit, kReadFailure,
     "읽을 바이트가 남아 있어도 badbit는 읽기 위치에서 패닉을 일으킨다"},
    {"read-failbit", "tail", std::ios::failbit, kReadFailure,
     "EOF 없이 설정된 failbit는 정상 EOF를 뜻하지 않는다"},
    {"read-badbit-at-eof", "tail", std::ios::badbit | std::ios::eofbit, kReadFailure,
     "eofbit가 함께 있어도 badbit의 실패 경로를 우선한다"},
    {"read-empty-eof", "", std::ios::failbit | std::ios::eofbit,
     "return unit\nstdout:\nbefore\nfirst=[]\nsecond=[]\naudit:\naudit:cleanup\n",
     "EOF와 failbit가 함께 있으며 새 바이트가 없으면 빈 문자열을 반환한다"},
    {"read-tail-then-eof", "tail", std::ios::goodbit,
     "return unit\nstdout:\nbefore\nfirst=[tail]\nsecond=[]\naudit:\naudit:cleanup\n",
     "개행 없는 마지막 줄은 보존하고 다음 EOF 읽기에서 빈 문자열을 반환한다"},
};

void test_mir_input() {
    Table table("mir_input", "compiler/prototype/scalar_io.cpp (스트림 상태), mir_vm.cpp (ReadLine의 실패와 정리)");
    const auto module = salus::mir::lower(salus::parse(
        "module stream;\n"
        "struct Guard { ~Guard() { trace::audit(\"cleanup\"); } }\n"
        "fn main() {\n"
        "    let guard = Guard {};\n"
        "    io::println(\"before\");\n"
        "    let first = io::read_line();\n"
        "    io::println(f\"first=[{first}]\");\n"
        "    let second = io::read_line();\n"
        "    io::println(f\"second=[{second}]\");\n"
        "}\n"));
    for (const MirInputRow& row : kMirInput) {
        std::istringstream input(row.bytes);
        input.setstate(row.state);
        std::ostringstream out, audit;
        salus::RunOptions options;
        options.input = &input;
        const auto ending = attempt([&] {
            return describe_return(salus::mir::run(module, out, audit, nullptr, options));
        });
        table.check(row.id, row.pins, row.expected, ending + "\nstdout:\n" + out.str() + "audit:\n" + audit.str());
    }
}

constexpr std::string_view kProjectionSource =
    "module projections;\n"
    "struct Guard { label: str; ~Guard() { trace::audit(self.label); } }\n"
    "struct Pair { left: Guard; right: Guard; }\n"
    "fn fields(stop: bool) {\n"
    "    let pair = Pair { left: Guard { label: \"left\" }, right: Guard { label: \"right\" } };\n"
    "    io::println(pair.left.label);\n"
    "    let chosen = pair.left;\n"
    "    io::println(chosen.label); trace::audit(\"field-taken\");\n"
    "    assert(!stop);\n"
    "    io::println(pair.right.label); trace::audit(\"field-complete\");\n"
    "}\n"
    "fn elements(stop: bool) {\n"
    "    let values = [Guard { label: \"first\" }, Guard { label: \"second\" }, Guard { label: \"third\" }];\n"
    "    io::println(values[0].label);\n"
    "    for item in values {\n"
    "        io::println(item.label); trace::audit(\"loop-item\");\n"
    "        assert(!stop);\n"
    "        break;\n"
    "    }\n"
    "    trace::audit(\"after-loop\");\n"
    "}\n"
    "fn scalars() {\n"
    "    for item in [5 as i32, 11] { io::println(item); break; }\n"
    "}\n";

struct ProjectionRow {
    const char* id;
    const char* function;
    Position pos;
    const char* expected;
    const char* pins;
};

const ProjectionRow kProjections[] = {
    {"field-borrow", "fields", {6, 22}, "Field source=1 result=0 ownable=true",
     "중첩 필드 읽기는 이동 전용 Guard를 빌리며 별도 소유 슬롯을 만들지 않는다"},
    {"field-take", "fields", {7, 23}, "TakeField source=1 result=1 ownable=true",
     "필드를 소비하면 이동 전용 결과를 소유하고 원본도 남은 필드의 소유 슬롯이다"},
    {"array-index-borrow", "elements", {14, 23}, "IndexArray source=1 result=0 ownable=true",
     "일반 인덱싱으로 이동 전용 원소를 빌리며 원본 배열의 소유권을 유지한다"},
    {"array-for-take", "elements", {15, 5}, "TakeElement source=1 result=1 ownable=true",
     "이동 전용 배열의 for는 소유한 스냅숏에서 원소를 꺼내 별도로 소유한다"},
    {"array-for-copy", "scalars", {23, 5}, "IndexArray source=0 result=0 ownable=false",
     "복사 가능한 정수 배열의 for는 일반 인덱싱을 쓰며 소유 슬롯을 만들지 않는다"},
};

std::string_view projection_name(salus::mir::Op op) {
    using salus::mir::Op;
    switch (op) {
        case Op::Field: return "Field";
        case Op::TakeField: return "TakeField";
        case Op::IndexArray: return "IndexArray";
        case Op::TakeElement: return "TakeElement";
        default: return {};
    }
}

std::string observe_projection(const salus::mir::Module& module, const ProjectionRow& row) {
    const auto function = std::find_if(module.functions.begin(), module.functions.end(),
        [&](const salus::mir::Function& fn) { return fn.name == row.function; });
    if (function == module.functions.end()) return "missing function";
    const salus::mir::Instruction* projection = nullptr;
    for (const auto& ins : function->code) {
        if (ins.pos != row.pos || projection_name(ins.op).empty()) continue;
        if (projection) return "multiple projections at source position";
        projection = &ins;
    }
    if (!projection) return "no projection at source position";
    const auto owner_count = [&](salus::mir::Index slot) {
        return std::to_string(std::count(function->owners.begin(), function->owners.end(), slot));
    };
    return std::string(projection_name(projection->op)) + " source=" + owner_count(projection->args.at(0)) +
           " result=" + owner_count(projection->dst) + " ownable=" + yes(module.owns(function->slots.at(projection->dst)));
}

struct ProjectionRunRow {
    const char* id;
    const char* call;
    const char* expected;
    const char* pins;
};

const ProjectionRunRow kProjectionRuns[] = {
    {"field-return", "fields(false)",
     "return unit\nleft\nleft\naudit:field-taken\nright\naudit:field-complete\naudit:left\naudit:right\n",
     "대여→이동→형제 읽기 뒤 이동한 필드와 남은 형제를 각각 한 번 해제한다"},
    {"field-unwind", "fields(true)",
     "9:5: [E_RUNTIME] assertion failed\nleft\nleft\naudit:field-taken\naudit:left\naudit:right\n",
     "이동 뒤 패닉은 후속 읽기를 건너뛰고 이동한 필드와 남은 형제를 한 번씩 되감는다"},
    {"array-break", "elements(false)",
     "return unit\nfirst\nfirst\naudit:loop-item\naudit:first\naudit:third\naudit:second\naudit:after-loop\n",
     "break에서 이동한 첫 원소를 먼저, 미방문 원소를 역순으로 한 번씩 해제한다"},
    {"array-unwind", "elements(true)",
     "17:9: [E_RUNTIME] assertion failed\nfirst\nfirst\naudit:loop-item\naudit:first\naudit:third\naudit:second\n",
     "첫 원소를 꺼낸 뒤 패닉에서도 이동한 원소와 미방문 원소를 한 번씩 되감는다"},
    {"array-copy-return", "scalars()", "return unit\n5\n",
     "복사 배열은 첫 값을 출력하고 소멸 감사 없이 끝난다"},
};

salus::mir::Module lower_projections(std::string_view call) {
    const std::string source = std::string(kProjectionSource) + "fn main() { " + std::string(call) + "; }\n";
    return salus::mir::lower(salus::parse(source));
}

void test_mir_projections() {
    Table table("mir_projections", "compiler/prototype/mir_lower.cpp (투영과 for), mir.hpp (소유 슬롯), mir_vm.cpp (이동·정리)");
    // 세 함수를 모두 호출하므로 일반 main에서 도달하는 함수만 내려도 관측 대상이 남는다.
    for (const ProjectionRow& row : kProjections) {
        table.check(row.id, row.pins, row.expected, attempt([&] {
            return observe_projection(lower_projections("fields(false); elements(false); scalars()"), row);
        }));
    }
    for (const ProjectionRunRow& row : kProjectionRuns) {
        table.check(row.id, row.pins, row.expected, attempt([&] {
            const auto module = lower_projections(row.call);
            std::ostringstream effects;
            const auto ending = attempt([&] {
                return describe_return(salus::mir::run(module, effects, effects, nullptr, {}));
            });
            return ending + '\n' + effects.str();
        }));
    }
}

void test_array_write() {
    using namespace salus::native;
    Table table("array_write", "compiler/prototype/native_arrays.cpp");
    auto* a = salus_array_new(1, static_cast<int>(ArrayElement::SharedText));
    auto* cell = static_cast<Cell*>(salus_array_at(a, 0));
    cell->text = make_text("x");
    const auto before = capture_bytes(a);
    auto* updated = salus_array_for_write(a, 1, 1);
    table.check("unique", "같은 슬롯의 단독 소유 배열을 재사용한다", "true", yes(updated == a));
    salus_array_release(a);
    cell = static_cast<Cell*>(salus_array_at(updated, 0));
    salus_text_release(cell->text);
    cell->text = make_text("abcd");
    table.check("capture", "텍스트 교체 후 캡처 크기를 다시 계산한다", "true",
                yes(capture_bytes(updated) == before + 3));
    auto* other = salus_array_for_write(updated, 1, 0);
    table.check("other-slot", "목적지가 다르면 원본을 보존한다", "true", yes(other != updated));
    salus_array_release(other);
    salus_array_retain(updated);
    auto* detached = salus_array_for_write(updated, 1, 1);
    table.check("shared", "공유 중인 배열은 복제한다", "true", yes(detached != updated));
    salus_array_release(detached);
    salus_array_release(updated);
    auto* expanded = salus_array_for_write(updated, 3, 1);
    table.check("repeat", "반복 배열은 원소별 저장소로 펼친다", "true",
                yes(salus_array_at(expanded, 0) != salus_array_at(expanded, 2)));
    salus_array_release(expanded);
    salus_array_release(updated);
}

void test_decimal_f32() {
    Table table("decimal_f32", "compiler/prototype/scalar_io.cpp");
    const int saved = std::fegetround();
    const bool changed = saved >= 0 && std::fesetround(FE_DOWNWARD) == 0;
    const auto overflow = salus::parse_decimal_scalar("1e50", 5);
    const auto midpoint = salus::parse_decimal_scalar("0.9999999701976776123046875", 5);
    const auto tiny = salus::parse_decimal_scalar("8e-46", 5);
    const bool preserved = changed && std::fegetround() == FE_DOWNWARD;
    if (changed) std::fesetround(saved);
    table.check("overflow", "아래로 반올림해도 오버플로를 거부한다", "true", yes(!overflow));
    table.check("midpoint", "정확히 중간인 수를 짝수 가수로 반올림한다", "true", yes(midpoint == 0x3f800000));
    table.check("subnormal", "최소 비정규 수를 보존한다", "true", yes(tiny == 1));
    table.check("restore", "호출자의 반올림 방향을 복원한다", "true", yes(preserved));
}

void test_derive_clone() {
    Table table("derive_clone", "P1a derive(Clone) 최소 확장과 격리");
    const std::string valid_source =
        "module derive_demo;\n"
        "#[derive(Clone)]\n"
        "struct Dose {\n"
        "    mg: f64[mg];\n"
        "    label: String;\n"
        "}\n"
        "fn main() {\n"
        "    let a = Dose { mg: 5.0[mg], label: String::from(\"bolus\") };\n"
        "    let b = a.clone();\n"
        "    io::println(f\"{a.mg == b.mg} {a.label} {b.label}\");\n"
        "}\n";
    auto run_once = [&] {
        const auto program = salus::parse(valid_source);
        const auto lowered = salus::mir::lower(program);
        std::ostringstream ast_out, mir_out, audit;
        salus::execute(program, ast_out, audit);
        salus::mir::run(lowered, mir_out, audit, nullptr, {});
        return std::string(lowered.live_io ? "io" : "isolated") + ":" + ast_out.str() + mir_out.str();
    };
    const auto first = attempt(run_once);
    const auto second = attempt(run_once);
    table.check("derive-clone/reproducible-and-isolated",
                "같은 입력의 확장 결과가 재현되고 파일·네트워크 I/O 없이 격리 실행된다",
                "isolated:true bolus bolus\ntrue bolus bolus\n", first);
    table.check("derive-clone/identical-runs", "두 번 확장 실행한 결과가 동일하다", first, second);

    const auto non_copy_error = attempt([] {
        const auto program = salus::parse(
            "module derive_err;\n"
            "#[derive(Clone)]\n"
            "struct Bad {\n"
            "    cell: Cell<i32>;\n"
            "}\n"
            "fn main() {}\n");
        salus::check(program);
        return std::string("accepted");
    });
    table.check("derive-clone/error-maps-to-field",
                "확장된 clone 본문의 소유권 오류가 원래 필드 선언 행(4행)에 보고된다",
                "4:5: [E_MOVE] cannot move 'self.cell': it is only borrowed here",
                non_copy_error);
}

void test_intrusive_arc_and_iterative_array_release() {
    using namespace salus::native;
    Table table("intrusive_arc_and_array_release", "compiler/prototype/native_object.cpp");

    auto* box = salus_owned_new(1, nullptr, nullptr, 1, 1);
    const bool zero_before = (box->shared_refs.load() == 0);
    auto* arc1 = salus_arc_wrap(box);
    const bool wrap_ok = zero_before && (arc1 == box) && (box->shared_refs.load() == 1);
    table.check("arc/wrap-is-intrusive", "salus_arc_wrap reuses box without extra allocation", "true", yes(wrap_ok));

    auto* arc2 = salus_arc_clone(arc1);
    auto* borrowed = salus_arc_borrow(arc2);
    const bool clone_ok = (arc2 == box) && (borrowed == box) && (box->shared_refs.load() == 2);
    table.check("arc/clone-borrow", "salus_arc_clone and borrow share single atomic control block", "true", yes(clone_ok));

    box->shared_refs.fetch_sub(1, std::memory_order_acq_rel); // release arc2 handle
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([arc1] {
            for (int k = 0; k < 5000; ++k) {
                auto* tmp = salus_arc_clone(arc1);
                tmp->shared_refs.fetch_sub(1, std::memory_order_acq_rel);
            }
        });
    }
    for (auto& w : workers) w.join();
    const bool mt_ok = (box->shared_refs.load() == 1) && (box->shared_refs.fetch_sub(1, std::memory_order_acq_rel) == 1);
    delete box;
    table.check("arc/concurrent-refcount", "concurrent intrusive clones leave exact final refcount", "true", yes(mt_ok));

    bool array_ok = false;
    std::thread array_worker([&] {
        constexpr std::size_t depth = 100000;
        Array* cur = salus_array_new(1, static_cast<int>(ArrayElement::Scalar));
        for (std::size_t i = 0; i < depth; ++i) {
            Array* parent = salus_array_new(1, static_cast<int>(ArrayElement::NestedArray));
            auto* cell = static_cast<Cell*>(salus_array_at(parent, 0));
            cell->child = cur;
            cur = parent;
        }
        salus_array_release(cur);
        array_ok = true;
    });
    array_worker.join();
    table.check("array/iterative-release-100k", "iterative salus_array_release frees 100k nested nodes on worker stack", "true", yes(array_ok));
}

void test_test_only_and_type_aliases() {
    Table table("test_only_and_type_aliases",
                "compiler/prototype/frontend/{parse,navigation}.cpp, reload_interface.cpp");

    const auto parsed_to = salus::parse(
        "module u_test_only;\n"
        "#[test_only] const LIMIT: i32 = 5;\n"
        "#[test_only] type CountAlias = i32;\n"
        "#[test_only] enum Flag { On, Off }\n"
        "#[test_only] struct Mock { val: i32; fn read(&self) -> i32 { self.val } }\n"
        "struct Live { v: i32; #[test_only] fn dbg(&self) -> i32 { self.v } }\n"
        "#[test_only] fn helper() -> i32 { 1 }\n"
        "fn main() {}\n");
    const bool parse_ok =
        parsed_to.constants.size() == 1 && parsed_to.constants[0].is_test_only &&
        parsed_to.structures.size() == 4 &&
        parsed_to.structures[0].is_test_only && parsed_to.structures[0].type_alias &&
        parsed_to.structures[1].is_test_only &&
        parsed_to.structures[2].is_test_only &&
        !parsed_to.structures[3].is_test_only &&
        parsed_to.functions.size() == 4 &&
        parsed_to.functions[0].is_test_only &&
        parsed_to.functions[1].is_test_only &&
        parsed_to.functions[2].is_test_only &&
        !parsed_to.functions[3].is_test_only;
    table.check("parse/test-only-targets",
                "#[test_only] marks const, type alias, enum, struct (+methods), and fn selectively",
                "true", yes(parse_ok));

    const auto parsed_alias = salus::parse(
        "module u_alias;\n"
        "type ModAlias = Vec<i32>;\n"
        "fn main() {\n"
        "    type LocalAlias = i32;\n"
        "}\n");
    const bool alias_ok =
        parsed_alias.structures.size() == 1 &&
        parsed_alias.structures[0].type_alias &&
        parsed_alias.structures[0].type_alias->name == "Vec<i32>" &&
        parsed_alias.functions.size() == 1 &&
        parsed_alias.functions[0].body.size() == 1 &&
        parsed_alias.functions[0].body[0].type_alias &&
        parsed_alias.functions[0].body[0].type_alias->name == "i32";
    table.check("parse/general-type-alias",
                "module and local general type aliases populate type_alias on Structure and Statement",
                "true", yes(alias_ok));

    table.check("reload/test-only-flip",
                "toggling #[test_only] on a function invalidates hot-reload compatibility",
                "incompatible",
                reload("module m;\nfn helper() -> i32 { 1 }\nfn main() {}\n",
                       "module m;\n#[test_only] fn helper() -> i32 { 1 }\nfn main() {}\n"));

    table.check("reload/type-alias-target",
                "changing a type alias target invalidates hot-reload compatibility",
                "incompatible",
                reload("module m;\ntype N = i32;\nfn main() {}\n",
                       "module m;\ntype N = i64;\nfn main() {}\n"));

    std::ostringstream nav_top;
    salus::navigation::inspect("module nav_a;\ntype PairAlias = Vec<i32>;\nfn main() {}\n", nav_top);
    table.check("nav/top-type-alias",
                "navigation::inspect renders top-level general type alias description",
                "true", yes(nav_top.str().find("type PairAlias = Vec<i32>") != std::string::npos));

    std::ostringstream nav_local;
    salus::navigation::inspect("module nav_b;\nfn main() { type LocalAlias = i32; }\n", nav_local);
    table.check("nav/local-type-alias",
                "navigation::inspect renders local general type alias description",
                "true", yes(nav_local.str().find("type LocalAlias = i32") != std::string::npos));

    const auto rel_mir = salus::mir::lower(salus::parse(
        "module dev.rel_ir;\n"
        "#[test_only] struct MockBuf { x: i32; ~MockBuf() { trace::audit(\"REL_DROP_STRIP\"); } }\n"
        "struct LiveGuard { y: i32; ~LiveGuard() { trace::audit(\"REL_LIVE_KEEP\"); } }\n"
        "#[test_only] fn mock_fn() -> i32 { let _m = MockBuf { x: 1 }; trace::audit(\"REL_FN_STRIP\"); 1 }\n"
        "#[test] fn t_fn() { let _ = mock_fn(); }\n"
        "fn main() {\n"
        "    var v: Vec<LiveGuard> = Vec::<LiveGuard>::new();\n"
        "    v.push(LiveGuard { y: 2 });\n"
        "    let f = |n: i32| -> i32 { trace::audit(\"DEV_CLOSURE_KEEP\"); n + 1 };\n"
        "    io::println(f(3));\n"
        "}\n"));
    std::ostringstream ir_nonrel, ir_rel;
    salus::mir::emit_llvm(rel_mir, "rel.sal", ir_nonrel, false, salus::RunOptions{}, false, nullptr, {}, false);
    salus::mir::emit_llvm(rel_mir, "rel.sal", ir_rel, false, salus::RunOptions{}, false, nullptr, {}, true);
    const bool nonrel_has =
        ir_nonrel.str().find("REL_DROP_STRIP") != std::string::npos &&
        ir_nonrel.str().find("REL_FN_STRIP") != std::string::npos &&
        ir_nonrel.str().find("DEV_CLOSURE_KEEP") != std::string::npos &&
        ir_nonrel.str().find("REL_LIVE_KEEP") != std::string::npos;
    table.check("codegen/non-release-keeps-test-only-ir",
                "non-release emit_llvm retains test_only and test IR alongside product and dev-closure IR",
                "true", yes(nonrel_has));
    const bool rel_stripped =
        ir_rel.str().find("REL_DROP_STRIP") == std::string::npos &&
        ir_rel.str().find("REL_FN_STRIP") == std::string::npos &&
        ir_rel.str().find("DEV_CLOSURE_KEEP") != std::string::npos &&
        ir_rel.str().find("REL_LIVE_KEEP") != std::string::npos;
    table.check("codegen/release-strips-test-only-ir",
                "release emit_llvm strips #[test]/#[test_only] IR & destructors while keeping Vec<T> dtor and dev non-test closure",
                "true", yes(rel_stripped));
}

void test_stage4_features() {
    Table table("stage4_ucum_and_release_hardening",
                "compiler/prototype/frontend/{parse,units}.cpp, codegen/mir_llvm.cpp");

    table.check("check/clinical-unit-aliases",
                "salus::check accepts f64[mmHg] and f64[[hnsf'U]] and unifies them with mm[Hg] and HU",
                "ok",
                attempt([] {
                    salus::check(salus::parse("module u_clin;\n"
                                              "fn bp(x: f64[mmHg]) -> f64[mm[Hg]] { x }\n"
                                              "fn hu(y: f64[[hnsf'U]]) -> f64[HU] { y }\n"
                                              "fn main() {}\n"));
                    return std::string("ok");
                }));

    const std::string outside_quote_err =
        attempt([] {
            salus::check(salus::parse("module u_quote;\nfn main() { let _ = a.'b'; }\n"));
            return std::string("ok");
        });
    table.check("parse/unit-quote-scoped-to-brackets",
                "single quote outside unit brackets triggers E_SYNTAX",
                "true", yes(outside_quote_err.find("[E_SYNTAX]") != std::string::npos));

    const auto sync_mir = salus::mir::lower(salus::parse("module u_sync;\nfn main() { io::println(1); }\n"));
    std::ostringstream sync_dev, sync_rel, sync_anti;
    salus::mir::emit_llvm(sync_mir, "sync.sal", sync_dev, false, salus::RunOptions{}, false, nullptr, {}, false);
    salus::mir::emit_llvm(sync_mir, "sync.sal", sync_rel, false, salus::RunOptions{}, false, nullptr, {}, true);
    salus::mir::emit_llvm(sync_mir, "sync.sal", sync_anti, false, salus::RunOptions{}, false, nullptr, {}, true, true);
    const bool sync_ok =
        sync_dev.str().find("salus_native_main_release") == std::string::npos &&
        sync_dev.str().find("salus_release_harden") == std::string::npos &&
        sync_rel.str().find("@salus_native_main_release(") != std::string::npos &&
        sync_rel.str().find("salus_release_harden_anti_attach") == std::string::npos;
    table.check("codegen/sync-release-hardening-entry",
                "release emit_llvm routes sync main through @salus_native_main_release without anti-attach by default",
                "true", yes(sync_ok));

    const auto async_mir = salus::mir::lower(salus::parse("module u_async;\nasync fn main() { io::println(1); }\n"));
    std::ostringstream async_dev, async_rel, async_anti;
    salus::mir::emit_llvm(async_mir, "async.sal", async_dev, false, salus::RunOptions{}, false, nullptr, {}, false);
    salus::mir::emit_llvm(async_mir, "async.sal", async_rel, false, salus::RunOptions{}, false, nullptr, {}, true);
    salus::mir::emit_llvm(async_mir, "async.sal", async_anti, false, salus::RunOptions{}, false, nullptr, {}, true, true);
    const bool async_ok =
        async_dev.str().find("@salus_release_harden") == std::string::npos &&
        async_rel.str().find("@salus_release_harden()") != std::string::npos &&
        async_rel.str().find("salus_release_harden_anti_attach") == std::string::npos;
    table.check("codegen/async-release-hardening-call",
                "release emit_llvm emits @salus_release_harden() in async @main without anti-attach by default",
                "true", yes(async_ok));

    const auto async_res_mir = salus::mir::lower(salus::parse(
        "module u_async_res;\n"
        "async fn main() -> Result<void> {\n"
        "    if env::arg_count() < 0 { return Err(Error::OutOfRange(0, 0, 1)); }\n"
        "    return Ok(());\n"
        "}\n"));
    std::ostringstream async_res_dev, async_res_rel, async_res_anti;
    salus::mir::emit_llvm(async_res_mir, "async_res.sal", async_res_dev, false, salus::RunOptions{}, false, nullptr, {}, false);
    salus::mir::emit_llvm(async_res_mir, "async_res.sal", async_res_rel, false, salus::RunOptions{}, false, nullptr, {}, true);
    salus::mir::emit_llvm(async_res_mir, "async_res.sal", async_res_anti, false, salus::RunOptions{}, false, nullptr, {}, true, true);
    const bool async_res_ok =
        async_res_dev.str().find("call i32 @salus_tasks_main_result(") != std::string::npos &&
        async_res_dev.str().find("call i32 @salus_tasks_main_result_release(") == std::string::npos &&
        async_res_dev.str().find("salus_release_harden") == std::string::npos &&
        async_res_rel.str().find("call i32 @salus_tasks_main_result_release(") != std::string::npos &&
        async_res_rel.str().find("call i32 @salus_tasks_main_result(") == std::string::npos &&
        async_res_rel.str().find("salus_release_harden_anti_attach") == std::string::npos;
    table.check("codegen/async-result-dev-vs-release-hardening",
                "dev emit_llvm calls @salus_tasks_main_result; release calls @salus_tasks_main_result_release without anti-attach",
                "true", yes(async_res_ok));

    const bool anti_attach_ok =
        sync_anti.str().find("call void @salus_release_harden_anti_attach()") != std::string::npos &&
        async_anti.str().find("call void @salus_release_harden_anti_attach()") != std::string::npos &&
        async_res_anti.str().find("call void @salus_release_harden_anti_attach()") != std::string::npos;
    table.check("codegen/release-anti-attach-opt-in",
                "anti_attach=true emits @salus_release_harden_anti_attach() across sync, async, and async Result release IR",
                "true", yes(anti_attach_ok));
}

void test_type_expr_ast() {
    Table table("type_expr_ast",
                "compiler/prototype/frontend/{syntax.hpp,parse.cpp}, mir/reload_interface.cpp");
    using K = salus::TypeExpr::Kind;

    const auto parsed = salus::parse(
        "module u_type_expr;\n"
        "struct Foo { x: i32; }\n"
        "struct Box<T> { v: T; }\n"
        "fn kinds(\n"
        "    u0: (),\n"
        "    u1: void,\n"
        "    n0: i32,\n"
        "    n1: task::Priority,\n"
        "    q0: f64[mg],\n"
        "    q1: i32[mL/h],\n"
        "    r0: &str,\n"
        "    r1: &Foo,\n"
        "    r2: &mut Foo,\n"
        "    r3: &mut Bytes,\n"
        "    r4: &Cell<i32>,\n"
        "    s0: &[i32],\n"
        "    s1: &mut [u8],\n"
        "    p0: *const u8,\n"
        "    p1: *mut i32,\n"
        "    a0: [f64[mg]; 3],\n"
        "    t0: (i32,),\n"
        "    t1: (i32, bool),\n"
        "    g0: Vec<i32>,\n"
        "    g1: Result<i32, Error>,\n"
        "    g2: Point3<Lps>,\n"
        "    g3: Affine<Ras, Lps>,\n"
        "    g4: Code<Kcd<8>>,\n"
        "    g5: Phi<str>,\n"
        "    o0: i32?,\n"
        "    o1: i32??,\n"
        ") -> () {\n"
        "    let _x: i32 = 1 as i32;\n"
        "    let _v = Vec::<i32>::new();\n"
        "    let _pt = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);\n"
        "    let _b = Box::<i32> { v: 1 };\n"
        "}\n"
        "concept HasItem {\n"
        "    type Item;\n"
        "    fn get(&self) -> Self::Item;\n"
        "}\n"
        "struct Dummy { v: i32; }\n"
        "impl HasItem for Dummy {\n"
        "    type Item = m::Bar;\n"
        "    fn get(&self) -> Self::Item { loop {} }\n"
        "}\n"
        "fn main() {}\n");

    const auto& fn = parsed.functions.at(0);
    const auto& ps = fn.params;
    const bool unit_ok =
        ps[0].type.kind == K::Unit && ps[0].type.name == "void" &&
        ps[1].type.kind == K::Unit && ps[1].type.name == "void" &&
        fn.result.kind == K::Unit && fn.result.name == "void";
    table.check("type-expr/unit", "() and void parse to TypeExpr::Kind::Unit", "true", yes(unit_ok));

    const auto& self_item = parsed.concepts.at(0).methods.at(0).result;
    const auto& mod_bar = parsed.impls.at(0).associated_types.at(0).second;
    const bool named_ok =
        ps[2].type.kind == K::Named && ps[2].type.base == "i32" && ps[2].type.name == "i32" &&
        ps[3].type.kind == K::Named && ps[3].type.base == "task::Priority" &&
        self_item.kind == K::Named && self_item.base == "Self::Item" &&
        mod_bar.kind == K::Named && mod_bar.base == "m::Bar";
    table.check("type-expr/named", "primitives, qualified names, task::Priority, and Self::Item parse to Named",
                "true", yes(named_ok));

    const bool qty_ok =
        ps[4].type.kind == K::Quantity && ps[4].type.base == "f64" && ps[4].type.unit == "mg" &&
        ps[4].type.name == "f64[mg]" &&
        ps[5].type.kind == K::Quantity && ps[5].type.base == "i32" && ps[5].type.unit == "mL/h" &&
        ps[5].type.name == "i32[mL/h]";
    table.check("type-expr/quantity", "quantity types parse to Kind::Quantity with preserved unit",
                "true", yes(qty_ok));

    const bool ref_ok =
        ps[6].type.kind == K::Ref && !ps[6].type.is_mut && ps[6].type.is_str_ref() &&
        !ps[6].type.is_shared_structure_param() &&
        ps[7].type.kind == K::Ref && !ps[7].type.is_mut && ps[7].type.is_shared_structure_param() &&
        ps[7].type.inner && ps[7].type.inner->base == "Foo" &&
        ps[8].type.kind == K::Ref && ps[8].type.is_mut && ps[8].type.is_shared_structure_param() &&
        ps[9].type.kind == K::Ref && ps[9].type.is_mut && ps[9].type.is_live_handle_borrow() &&
        !ps[9].type.is_shared_structure_param() &&
        ps[10].type.kind == K::Ref && !ps[10].type.is_mut && ps[10].type.is_shared_cell_ref() &&
        !ps[10].type.is_shared_structure_param();
    table.check("type-expr/ref-predicates", "Ref nodes and structural predicates classify borrows accurately",
                "true", yes(ref_ok));

    const bool slice_ptr_ok =
        ps[11].type.kind == K::Slice && !ps[11].type.is_mut && ps[11].type.is_slice() &&
        !ps[11].type.is_mutable_slice() && ps[11].type.inner && ps[11].type.inner->base == "i32" &&
        ps[12].type.kind == K::Slice && ps[12].type.is_mut && ps[12].type.is_slice() &&
        ps[12].type.is_mutable_slice() && ps[12].type.inner && ps[12].type.inner->base == "u8" &&
        ps[13].type.kind == K::RawPtr && !ps[13].type.is_mut && ps[13].type.name == "*const u8" &&
        ps[14].type.kind == K::RawPtr && ps[14].type.is_mut && ps[14].type.name == "*mut i32";
    table.check("type-expr/slice-and-raw-ptr", "Slice and RawPtr parse into structured nodes",
                "true", yes(slice_ptr_ok));

    const bool array_tuple_ok =
        ps[15].type.kind == K::Array && ps[15].type.array_length == "3" &&
        ps[15].type.name == "[f64[mg];3]" && ps[15].type.inner &&
        ps[15].type.inner->kind == K::Quantity && ps[15].type.inner->unit == "mg" &&
        ps[16].type.kind == K::Tuple && ps[16].type.args.size() == 1 && ps[16].type.name == "(i32,)" &&
        ps[17].type.kind == K::Tuple && ps[17].type.args.size() == 2 && ps[17].type.name == "(i32,bool)";
    table.check("type-expr/array-and-tuple", "Array and Tuple parse with canonical names and child TypeExprs",
                "true", yes(array_tuple_ok));

    const bool generic_opt_ok =
        ps[18].type.kind == K::Generic && ps[18].type.base == "Vec" && ps[18].type.args.size() == 1 &&
        ps[19].type.kind == K::Generic && ps[19].type.base == "Result" && ps[19].type.args.size() == 2 &&
        ps[20].type.kind == K::Generic && ps[20].type.base == "Point3" && ps[20].type.args[0].base == "Lps" &&
        ps[21].type.kind == K::Generic && ps[21].type.base == "Affine" &&
        ps[21].type.args.size() == 2 && ps[21].type.name == "Affine<Ras,Lps>" &&
        ps[22].type.kind == K::Generic && ps[22].type.base == "Code" &&
        ps[22].type.args[0].kind == K::Generic && ps[22].type.args[0].base == "Kcd" &&
        ps[22].type.args[0].args[0].base == "8" &&
        ps[23].type.kind == K::Generic && ps[23].type.base == "Phi" && ps[23].type.args[0].base == "str" &&
        ps[24].type.kind == K::Optional && ps[24].type.name == "Option<i32>" &&
        ps[24].type.inner && ps[24].type.inner->base == "i32" &&
        ps[25].type.kind == K::Optional && ps[25].type.name == "Option<Option<i32>>" &&
        ps[25].type.inner && ps[25].type.inner->kind == K::Optional;
    table.check("type-expr/generics-and-optional", "Generic and Optional parse recursively with canonical spelling",
                "true", yes(generic_opt_ok));

    const auto& body = fn.body;
    const auto& cast_expr = body.at(0).values.at(0);
    const auto& vec_expr = body.at(1).values.at(0);
    const auto& pt_expr = body.at(2).values.at(0);
    const auto& box_expr = body.at(3).values.at(0);
    const bool expr_type_ok =
        cast_expr.cast_type && cast_expr.cast_type->kind == K::Named && cast_expr.cast_type->base == "i32" &&
        vec_expr.path_generic && vec_expr.path_generic->base == "Vec" &&
        vec_expr.path_generic->rest == "::new" && vec_expr.path_generic->args.size() == 1 &&
        vec_expr.path_generic->args[0].base == "i32" &&
        pt_expr.path_generic && pt_expr.path_generic->base == "Point3" &&
        pt_expr.path_generic->rest == "::new" && pt_expr.path_generic->args[0].base == "Lps" &&
        box_expr.path_generic && box_expr.path_generic->base == "Box" &&
        box_expr.path_generic->rest.empty() && box_expr.path_generic->args[0].base == "i32";
    table.check("type-expr/cast-and-path-generic", "Expr::cast_type and Expr::path_generic preserve parsed types",
                "true", yes(expr_type_ok));

    const salus::Position p0{1, 1, 0};
    const auto fn_ty = salus::TypeExpr::fn_ptr(
        p0, {salus::TypeExpr::named(p0, "i32"), salus::TypeExpr::named(p0, "str")},
        salus::TypeExpr::named(p0, "bool"));
    const auto fn_void = salus::TypeExpr::fn_ptr(p0, {}, salus::TypeExpr::unit_type(p0));
    const bool fn_ptr_ok =
        fn_ty.kind == K::FnPtr && fn_ty.args.size() == 2 && fn_ty.inner &&
        fn_ty.inner->base == "bool" && fn_ty.name == "fn(i32, str) -> bool" &&
        fn_void.kind == K::FnPtr && fn_void.args.empty() && fn_void.name == "fn()";
    table.check("type-expr/fn-ptr-ast", "TypeExpr::fn_ptr formats canonical function pointer spellings",
                "true", yes(fn_ptr_ok));

    table.check("reload/optional-vs-option-and-unit-vs-void",
                "T? vs Option<T> and () vs void are structurally identical for hot reload",
                "compatible {}",
                reload("module m;\nfn f(x: i32?) -> () {}\nfn main() {}\n",
                       "module m;\nfn f(x: Option<i32>) -> void {}\nfn main() {}\n"));
}

void test_type_id_core() {
    Table table("type_id_core",
                "compiler/prototype/typeck/{analysis.hpp,ownership.hpp,engine_types.cpp}");
    using namespace salus::detail;

    TypeInterner interner;
    const salus::Unit u_mg = salus::parse_unit("mg", Position{});
    const TypeId i32_a = interner.prim(Kind::Int32);
    const TypeId i32_b = interner.prim(Kind::Int32);
    const TypeId f64_bare = interner.prim(Kind::Number);
    const TypeId f64_dimless = interner.prim(Kind::Number, salus::Unit{}, true);
    const TypeId f64_mg_a = interner.prim(Kind::Number, u_mg, true);
    const TypeId f64_mg_b = interner.prim(Kind::Number, u_mg, true);
    const TypeId pt_lps = interner.prim(Kind::Point, salus::Unit{}, false, false, Frame::Lps);
    const TypeId pt_ras = interner.prim(Kind::Point, salus::Unit{}, false, false, Frame::Ras);
    const bool prim_ok =
        i32_a.valid() && i32_a == i32_b && f64_mg_a == f64_mg_b &&
        f64_bare != f64_dimless && f64_dimless != f64_mg_a && pt_lps != pt_ras &&
        interner.borrow_kind(i32_a) == BorrowKind::None &&
        interner.peel_ref(i32_a) == i32_a;
    table.check("type-id/interner-prim", "Prim nodes deduplicate identically and distinguish units/frames",
                "true", yes(prim_ok));

    const TypeId str_id = interner.prim(Kind::Text);
    const TypeId ref_sh_a = interner.ref(Mutability::Shared, str_id);
    const TypeId ref_sh_b = interner.ref(Mutability::Shared, str_id);
    const TypeId ref_mut = interner.ref(Mutability::Mutable, str_id);
    const bool ref_ok =
        ref_sh_a == ref_sh_b && ref_sh_a != ref_mut &&
        interner.is_ref(ref_sh_a) && interner.is_ref(ref_mut) &&
        interner.borrow_kind(ref_sh_a) == BorrowKind::Shared &&
        interner.borrow_kind(ref_mut) == BorrowKind::Mutable &&
        interner.peel_ref(ref_sh_a) == str_id && interner.peel_ref(ref_mut) == str_id;
    table.check("type-id/interner-ref", "Ref(Mut, TypeId) interns canonical shared/mutable borrows",
                "true", yes(ref_ok));

    const TypeId bool_id = interner.prim(Kind::Bool);
    const TypeId sl_sh = interner.slice(Mutability::Shared, i32_a);
    const TypeId sl_mut = interner.slice(Mutability::Mutable, i32_a);
    const TypeId ptr_c = interner.raw_ptr(Mutability::Shared, bool_id);
    const TypeId ptr_m = interner.raw_ptr(Mutability::Mutable, bool_id);
    const bool slice_ptr_ok =
        sl_sh != sl_mut && interner.is_slice(sl_sh) &&
        interner.borrow_kind(sl_sh) == BorrowKind::Shared &&
        interner.borrow_kind(sl_mut) == BorrowKind::Mutable &&
        ptr_c != ptr_m && interner.is_raw_ptr(ptr_c) &&
        interner.borrow_kind(ptr_c) == BorrowKind::None &&
        interner.slice(Mutability::Shared, i32_b) == sl_sh &&
        interner.raw_ptr(Mutability::Mutable, bool_id) == ptr_m;
    table.check("type-id/interner-slice-raw-ptr", "Slice and RawPtr nodes intern with mutability",
                "true", yes(slice_ptr_ok));

    const TypeId arr_a = interner.array(i32_a, 3, 1);
    const TypeId arr_b = interner.array(i32_b, 3, 1);
    const TypeId arr_c = interner.array(i32_a, 4, 1);
    const TypeId tup_a = interner.tuple({i32_a, bool_id});
    const TypeId tup_b = interner.tuple({i32_b, bool_id});
    const TypeId fn_a = interner.fn_ptr({i32_a, ref_sh_a}, bool_id);
    const TypeId fn_b = interner.fn_ptr({i32_b, ref_sh_b}, bool_id);
    const TypeId fn_c = interner.fn_ptr({i32_a}, bool_id);
    const bool comp_ok =
        arr_a == arr_b && arr_a != arr_c &&
        tup_a == tup_b && fn_a == fn_b && fn_a != fn_c &&
        interner.get(fn_a)->ctor == TypeCtor::FnPtr;
    table.check("type-id/interner-array-tuple-fnptr", "Array, Tuple, and FnPtr intern structurally",
                "true", yes(comp_ok));

    StructInfo dummy_a;
    StructInfo dummy_b;
    const ClosureInfo* dummy_clos_a = reinterpret_cast<const ClosureInfo*>(std::uintptr_t{0x1000});
    const ClosureInfo* dummy_clos_b = reinterpret_cast<const ClosureInfo*>(std::uintptr_t{0x2000});
    const TypeId nom_a = interner.nominal(&dummy_a);
    const TypeId nom_b = interner.nominal(&dummy_a);
    const TypeId nom_c = interner.nominal(&dummy_b);
    const TypeId wrap_phi = interner.builtin_wrapper(BuiltinWrapperKind::Phi, {str_id});
    const TypeId wrap_vec = interner.builtin_wrapper(BuiltinWrapperKind::Vec, {i32_a});
    const TypeId clos_a = interner.closure(dummy_clos_a);
    const TypeId clos_b = interner.closure(dummy_clos_b);
    const bool nom_ok =
        nom_a == nom_b && nom_a != nom_c &&
        wrap_phi != wrap_vec &&
        interner.builtin_wrapper(BuiltinWrapperKind::Vec, {i32_b}) == wrap_vec &&
        clos_a != clos_b && interner.closure(dummy_clos_a) == clos_a &&
        interner.get(nom_a)->ctor == TypeCtor::Nominal &&
        interner.get(wrap_phi)->ctor == TypeCtor::BuiltinWrapper &&
        interner.get(clos_a)->ctor == TypeCtor::Closure;
    table.check("type-id/interner-nominal-wrapper-closure",
                "Nominal, BuiltinWrapper, and Closure constructors intern canonically",
                "true", yes(nom_ok));

    const auto parsed = salus::parse(
        "module u_type_id;\n"
        "struct Item { value: i32; }\n"
        "fn take(a: &Item, b: &mut Item, c: &str, d: &[i32], e: &mut [i32]) -> &Item { a }\n"
        "fn read_cell(c: &Cell<i32>) -> i32 { c.get() }\n"
        "fn main() {\n"
        "    let x = Item { value: 1 };\n"
        "    var y = Item { value: 2 };\n"
        "    let a0 = [1 as i32; 2];\n"
        "    var a1 = [1 as i32; 2];\n"
        "    let r = take(&x, &mut y, \"ok\", &a0, &mut a1);\n"
        "    let c = Cell::new(3 as i32);\n"
        "    let _cv = read_cell(&c);\n"
        "    let bare = 1;\n"
        "    let _u = r.value;\n"
        "    let _b = bare;\n"
        "}\n");
    const Analysis analysis = analyze(parsed);
    const auto& take_fn = parsed.functions.at(0);
    const auto& take_sig = analysis.signatures.at(&take_fn);
    const auto& p0 = take_sig.params.at(0);
    const auto& p1 = take_sig.params.at(1);
    const auto& p2 = take_sig.params.at(2);
    const auto& p3 = take_sig.params.at(3);
    const auto& p4 = take_sig.params.at(4);
    const auto& res = take_sig.result;
    const bool sig_ok =
        p0.is_ref() && p0.is_borrowed_value() && !p0.is_exclusive_borrow() && p0.type_id.valid() &&
        p1.is_ref() && p1.is_exclusive_borrow() && p1.type_id.valid() && p1.type_id != p0.type_id &&
        analysis.types.peel_ref(p1.type_id) == analysis.types.peel_ref(p0.type_id) &&
        p2.is_ref() && p2.is_str_ref() && !p2.is_borrowed_value() && p2.is_text() && p2.type_id.valid() &&
        p3.is_slice() && !p3.is_mutable_slice() && p3.borrow_kind() == BorrowKind::Shared &&
        p4.is_slice() && p4.is_mutable_slice() && p4.borrow_kind() == BorrowKind::Mutable &&
        p4.type_id != p3.type_id &&
        res.type_id == p0.type_id;
    table.check("type-id/analyze-signatures",
                "Analyzed signatures populate interned TypeIds with unified Ref and Slice",
                "true", yes(sig_ok));

    const auto& main_fn = parsed.functions.at(2);
    const salus::Statement& let_r = main_fn.body.at(4);
    const salus::Statement& let_bare = main_fn.body.at(7);
    const Type& r_type = analysis.locals.at(&let_r);
    const Type& bare_type = analysis.locals.at(&let_bare);
    const bool locals_ok =
        r_type.type_id == res.type_id && r_type.is_borrowed_value() && !r_type.is_exclusive_borrow() &&
        bare_type.type_id.valid() && bare_type.kind == Kind::Int32 && !bare_type.quantity;
    table.check("type-id/analyze-locals-and-exprs",
                "Analyzed locals receive canonical TypeIds and match signature borrows",
                "true", yes(locals_ok));

    const auto& cell_fn = parsed.functions.at(1);
    const Type& cell_ref_p = analysis.signatures.at(&cell_fn).params.at(0);
    const TypeNode* cell_ref_node = analysis.types.get(cell_ref_p.type_id);
    const TypeNode* cell_inner_node = cell_ref_node ? analysis.types.get(cell_ref_node->inner) : nullptr;
    const bool cell_ok =
        cell_ref_p.is_ref() && cell_ref_p.is_cell_ref() && !cell_ref_p.is_borrowed_value() &&
        cell_ref_node && cell_ref_node->ctor == TypeCtor::Ref &&
        cell_inner_node && cell_inner_node->ctor == TypeCtor::BuiltinWrapper &&
        cell_inner_node->wrapper == BuiltinWrapperKind::Cell;
    table.check("type-id/analyze-cell-ref",
                "&Cell<i32> unifies under Ref(Shared, BuiltinWrapper(Cell))",
                "true", yes(cell_ok));

    const auto scalar_ref_ok = salus::parse(
        "module u;\nfn add1(x: &i32) -> i32 { *x + 1 }\nfn bump(x: &mut i32) { *x += 1; }\nfn main() {}\n");
    const auto scalar_ref_analysis = analyze(scalar_ref_ok);
    table.check("type-id/scalar-ref-params-accepted",
                "General &i32 and &mut i32 parameters are accepted in Phase 2B",
                "true", yes(!scalar_ref_analysis.functions.empty()));

    const std::string field_ref_diag = attempt([&] {
        const auto bad = salus::parse("module u;\nstruct Bad { x: &i32; }\nfn main() {}\n");
        static_cast<void>(analyze(bad));
        return std::string("accepted");
    });
    table.check("type-id/reject-struct-field-ref",
                "Struct field &i32 rejection is preserved",
                "2:17: [E_TYPE] a shared structure reference is only allowed as a function or method parameter",
                field_ref_diag);

    table.check("type-id/preserve-bare-int-default",
                "Bare integer literal defaults to i32 (Kind::Int32) in Phase 2B",
                "true", yes(bare_type.kind == Kind::Int32 && !bare_type.quantity));
}

void test_struct_meta_and_spec_cache() {
    Table table("struct_meta_and_spec_cache",
                "compiler/prototype/typeck/{analysis.hpp,engine_types.cpp,engine_checker_decls.cpp,engine.cpp}");
    using namespace salus::detail;

    const auto p_nominal = salus::parse(
        "module u_meta;\n"
        "struct Item { value: i32; }\n"
        "struct SensorFrame;\n"
        "type Dose = i32 in 0..=100;\n"
        "type ItemAlias = Item;\n"
        "fn helper(_p: Point3<SensorFrame>, _d: Dose, a: ItemAlias) -> i32 { a.value }\n"
        "async fn make_future() -> i32 { let fut = async move { 1 as i32 }; fut.await }\n"
        "fn main() {\n"
        "    struct LocalFrame;\n"
        "    let lf = Point3::<LocalFrame>::new(0.0[mm], 0.0[mm], 0.0[mm]);\n"
        "    let v: Vec<i32> = Vec::<i32>::new();\n"
        "    let o: Option<i32> = Option::Some(1 as i32);\n"
        "    let res: Result<i32> = Result::Ok(1 as i32);\n"
        "    let tup = (1 as i32, true);\n"
        "    let arc_val = Arc::new(1 as i32);\n"
        "    let mtx = Mutex::new(1 as i32);\n"
        "    let rwl = RwLock::new(1 as i32);\n"
        "    let _lf = lf;\n"
        "    let _v = v;\n"
        "    let _o = o;\n"
        "    let _ = res;\n"
        "    let _t = tup;\n"
        "    let _a = arc_val;\n"
        "    let _m = mtx;\n"
        "    let _w = rwl;\n"
        "}\n");
    const Analysis meta_analysis = analyze(p_nominal);

    const StructInfo& item_st = meta_analysis.structures.at("Item");
    const bool nominal_ok =
        item_st.is_nominal() && !item_st.is_builtin_or_special() &&
        !item_st.is_vector() && !item_st.is_tuple() && !item_st.is_arc() &&
        !item_st.is_option() && !item_st.is_result() && !item_st.is_sync() &&
        item_st.sync_kind() == SyncKind::None && !item_st.sync_payload() &&
        !item_st.vector_element() && !item_st.owned_future() &&
        !item_st.bounded_range() && !item_st.aliased_type() &&
        !item_st.coordinate_marker_ptr() && !item_st.standard_frame();
    table.check("struct-meta/nominal", "User nominal struct carries NominalMeta with all special accessors null",
                "true", yes(nominal_ok));

    const StructInfo& sensor_st = meta_analysis.structures.at("SensorFrame");
    const StructInfo* local_frame_st = nullptr;
    for (const auto& ls : meta_analysis.local_structures) {
        if (ls && ls->info.coordinate_marker_ptr() && ls->info.coordinate_marker_ptr()->local) {
            local_frame_st = &ls->info;
            break;
        }
    }
    const bool frame_ok =
        !sensor_st.is_nominal() && sensor_st.is_builtin_or_special() &&
        sensor_st.frame_meta() != nullptr && sensor_st.coordinate_marker_ptr() != nullptr &&
        !sensor_st.coordinate_marker_ptr()->local && !sensor_st.standard_frame() &&
        local_frame_st != nullptr && !local_frame_st->is_nominal() &&
        local_frame_st->coordinate_marker_ptr()->local;
    table.check("struct-meta/frame-marker", "Coordinate markers populate FrameMarkerMeta distinctly from nominal",
                "true", yes(frame_ok));

    const StructInfo& dose_st = meta_analysis.structures.at("Dose");
    const bool range_ok =
        !dose_st.is_nominal() && dose_st.bounded_range() != nullptr &&
        dose_st.bounded_range()->base.kind == Kind::Int32 &&
        !dose_st.is_vector() && !dose_st.aliased_type();
    table.check("struct-meta/bounded-range", "Range types populate BoundedRange in StructMeta",
                "true", yes(range_ok));

    const StructInfo& alias_st = meta_analysis.structures.at("ItemAlias");
    const bool alias_ok =
        !alias_st.is_nominal() && alias_st.alias_meta() != nullptr &&
        alias_st.is_alias_resolved() && !alias_st.is_alias_resolving() &&
        alias_st.aliased_type() != nullptr && alias_st.aliased_type()->structure == &item_st;
    table.check("struct-meta/type-alias", "Type aliases populate TypeAliasMeta in StructMeta",
                "true", yes(alias_ok));

    const auto& main_fn = p_nominal.functions.at(2);
    const StructInfo* vec_st = meta_analysis.locals.at(&main_fn.body.at(2)).structure;
    const StructInfo* opt_st = meta_analysis.locals.at(&main_fn.body.at(3)).structure;
    const StructInfo* res_st = meta_analysis.locals.at(&main_fn.body.at(4)).structure;
    const StructInfo* tup_st = meta_analysis.locals.at(&main_fn.body.at(5)).structure;
    const bool wrappers_ok =
        vec_st && !vec_st->is_nominal() && vec_st->is_vector() &&
        vec_st->vector_element() && vec_st->vector_element()->kind == Kind::Int32 &&
        opt_st && !opt_st->is_nominal() && opt_st->is_option() &&
        res_st && !res_st->is_nominal() && res_st->is_result() && res_st->is_concrete_result() &&
        tup_st && !tup_st->is_nominal() && tup_st->is_tuple();
    table.check("struct-meta/vec-option-result-tuple",
                "Vec, Option, Result, and Tuple hold isolated StructMeta alternatives",
                "true", yes(wrappers_ok));

    const StructInfo* arc_st = meta_analysis.locals.at(&main_fn.body.at(6)).structure;
    const StructInfo* mtx_st = meta_analysis.locals.at(&main_fn.body.at(7)).structure;
    const StructInfo* rwl_st = meta_analysis.locals.at(&main_fn.body.at(8)).structure;
    const bool sync_ok =
        arc_st && !arc_st->is_nominal() && arc_st->is_arc() &&
        mtx_st && !mtx_st->is_nominal() && mtx_st->is_sync() &&
        mtx_st->sync_kind() == SyncKind::Mutex && mtx_st->sync_payload() &&
        mtx_st->sync_payload()->kind == Kind::Int32 &&
        rwl_st && !rwl_st->is_nominal() && rwl_st->sync_kind() == SyncKind::RwLock;
    table.check("struct-meta/arc-and-sync", "Arc, Mutex, and RwLock hold ArcMeta / SyncMeta in StructMeta",
                "true", yes(sync_ok));

    const StructInfo* future_st = nullptr;
    for (const auto& cl : meta_analysis.closures) {
        if (cl && cl->future.has_value()) {
            future_st = &cl->future->info;
            break;
        }
    }
    const bool future_ok =
        future_st != nullptr && !future_st->is_nominal() &&
        future_st->owned_future_meta() != nullptr && future_st->owned_future() != nullptr;
    table.check("struct-meta/owned-future", "async move storage populates OwnedFutureMeta in StructMeta",
                "true", yes(future_ok));

    const auto p_spec = salus::parse(
        "module u_spec;\n"
        "fn id<T>(x: T) -> T { x }\n"
        "fn unused<T>(x: T) -> T { x }\n"
        "fn main() {\n"
        "    let _a = id::<i32>(1 as i32);\n"
        "    let _b = id::<i32>(2 as i32);\n"
        "    let _c = id::<f64>(1.0);\n"
        "    let _d = id::<String>(String::from(\"s\"));\n"
        "    let _e = id::<f64[mg]>(1.0[mg]);\n"
        "    let _f = id::<f64[g]>(1.0[g]);\n"
        "}\n");
    Analysis spec_analysis = analyze(p_spec);
    const salus::Function& id_fn = p_spec.functions.at(0);
    const salus::Function& unused_fn = p_spec.functions.at(1);
    const TypeId tid_i32 = spec_analysis.types.prim(Kind::Int32);
    const TypeId tid_f64 = spec_analysis.types.prim(Kind::Number);
    const TypeId tid_mg = spec_analysis.types.prim(Kind::Number, salus::parse_unit("mg", Position{}), true);
    const TypeId tid_g = spec_analysis.types.prim(Kind::Number, salus::parse_unit("g", Position{}), true);
    const auto it_i32 = spec_analysis.method_instance_cache.find(MethodSpecKey{&id_fn, {tid_i32}});
    const auto it_f64 = spec_analysis.method_instance_cache.find(MethodSpecKey{&id_fn, {tid_f64}});
    const auto it_mg = spec_analysis.method_instance_cache.find(MethodSpecKey{&id_fn, {tid_mg}});
    const auto it_g = spec_analysis.method_instance_cache.find(MethodSpecKey{&id_fn, {tid_g}});
    const bool spec_ok =
        spec_analysis.method_instances.size() == 5 &&
        spec_analysis.method_instance_counts.at(&id_fn) == 5 &&
        !spec_analysis.method_instance_counts.contains(&unused_fn) &&
        it_i32 != spec_analysis.method_instance_cache.end() &&
        it_f64 != spec_analysis.method_instance_cache.end() &&
        it_mg != spec_analysis.method_instance_cache.end() &&
        it_g != spec_analysis.method_instance_cache.end() &&
        it_i32->second->origin == &id_fn &&
        it_i32->second != it_f64->second &&
        it_mg->second != it_g->second;
    table.check("spec-cache/dedup-and-typeid-keys",
                "method_instance_cache deduplicates identical TypeId tuples and separates distinct units/types",
                "true", yes(spec_ok));

    const auto p_rec_ok = salus::parse(
        "module u_rec_ok;\n"
        "struct Echo { fn fixed<T>(&self, n: i32) -> i32 { if n == 0 { 3 } else { self.fixed::<i32>(n - 1) } } }\n"
        "fn main() { let e = Echo {}; let _v = e.fixed::<i32>(2); }\n");
    const std::string rec_same_ok = attempt([&] {
        const Analysis a = analyze(p_rec_ok);
        return a.method_instances.size() == 1 ? std::string("accepted") : std::string("wrong-count");
    });
    const std::string rec_mismatch_diag = attempt([&] {
        const auto bad = salus::parse(
            "module u_rec_bad;\n"
            "struct Echo { fn fixed<T>(&self, n: i32) -> i32 { if n == 0 { 3 } else { self.fixed::<i32>(n - 1) } } }\n"
            "fn main() { let e = Echo {}; let _first = e.fixed::<i32>(1); let _second = e.fixed::<String>(1); }\n");
        static_cast<void>(analyze(bad));
        return std::string("accepted");
    });
    table.check("spec-cache/recursive-reuse-and-mismatch",
                "Same-type recursion hits cache while cached mismatched recursion fails with E_TYPE",
                "accepted|2:79: [E_TYPE] recursive method specialization must reuse the same type argument",
                rec_same_ok + "|" + rec_mismatch_diag);

    TypeInterner trunc_interner;
    const TypeId t0 = trunc_interner.prim(Kind::Int32);
    const TypeId t1 = trunc_interner.prim(Kind::Bool);
    const std::size_t mark = trunc_interner.size();
    const TypeId t_arr = trunc_interner.array(t0, 4, 1);
    const TypeId t_ref = trunc_interner.ref(Mutability::Shared, t1);
    const std::size_t grown = trunc_interner.size();
    trunc_interner.truncate(mark + 100);
    const std::size_t after_noop = trunc_interner.size();
    trunc_interner.truncate(mark);
    const std::size_t after_trunc = trunc_interner.size();
    const TypeId t_arr2 = trunc_interner.array(t0, 4, 1);
    const TypeId t_ref2 = trunc_interner.ref(Mutability::Shared, t1);
    const bool trunc_ok =
        mark == 2 && grown == 4 && after_noop == 4 && after_trunc == 2 &&
        t_arr == t_arr2 && t_ref == t_ref2 && trunc_interner.size() == 4 &&
        trunc_interner.prim(Kind::Int32) == t0;
    table.check("spec-cache/type-interner-truncate",
                "TypeInterner::truncate cleanly drops rolled-back entries and allows re-interning",
                "true", yes(trunc_ok));
}

void test_local_int_float_inference() {
    Table table("local_int_float_inference",
                "compiler/prototype/typeck/{engine_checker.hpp,engine_checker_expr.cpp,engine_checker_decls.cpp,engine_checker_calls.cpp}");
    using namespace salus::detail;

    const auto no_infer_leak = [](const Analysis& a) {
        for (const auto& [_, ei] : a.exprs) {
            if (ei.type.is_numeric_var()) return false;
        }
        for (const auto& [_, lt] : a.locals) {
            if (lt.is_numeric_var() || (lt.kind != Kind::Void && lt.kind != Kind::Never && !lt.type_id.valid()))
                return false;
        }
        for (const auto& [_, pi] : a.patterns) {
            for (const auto& b : pi.bindings) {
                if (b.type.is_numeric_var()) return false;
            }
        }
        for (const auto& [_, sig] : a.signatures) {
            if (sig.result.is_numeric_var()) return false;
            for (const auto& p : sig.params) {
                if (p.is_numeric_var()) return false;
            }
        }
        return true;
    };

    {
        const auto p = salus::parse(
            "module u_inf_defaults;\n"
            "fn main() {\n"
            "    let x = 1;\n"
            "    let a = [1, 2, 3];\n"
            "    let d = -7 / 2;\n"
            "    let hx = 0xff;\n"
            "    let _used = (x, a[0], d, hx);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const Type& tx = a.locals.at(&body.at(0));
        const Type& ta = a.locals.at(&body.at(1));
        const Type& td = a.locals.at(&body.at(2));
        const Type& thx = a.locals.at(&body.at(3));
        const bool ok = no_infer_leak(a) &&
            tx.kind == Kind::Int32 && !tx.quantity &&
            ta.kind == Kind::Array && ta.element && ta.element->kind == Kind::Int32 && ta.length == 3 &&
            td.kind == Kind::Int32 && thx.kind == Kind::Int32;
        table.check("infer/unconstrained-int-i32",
                    "Unconstrained bare integers default to i32 / [i32; 3]",
                    "true", yes(ok));
    }

    {
        const auto p = salus::parse(
            "module u_inf_bounds;\n"
            "fn main() {\n"
            "    let x8 = -128;\n"
            "    let y8: i8 = x8;\n"
            "    let x32 = -2147483648;\n"
            "    let y32: i32 = x32;\n"
            "    let x64 = -9223372036854775808;\n"
            "    let y64: i64 = x64;\n"
            "    let _u = (y8, y32, y64);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const bool ok = no_infer_leak(a) &&
            a.locals.at(&body.at(0)).kind == Kind::Int8 &&
            a.locals.at(&body.at(2)).kind == Kind::Int32 &&
            a.locals.at(&body.at(4)).kind == Kind::Int64;
        const std::string bad_i8 = attempt([&] {
            salus::check(salus::parse("module u;\nfn main() { let x = -129; let _y: i8 = x; }\n"));
            return std::string("accepted");
        });
        table.check("infer/negative-literal-bounds",
                    "Negative literal propagation checks min bounds of i8, i32, and i64",
                    "true", yes(ok && bad_i8.find("[E_TYPE]") != std::string::npos));
    }

    {
        const auto p = salus::parse(
            "module u_inf_flow;\n"
            "fn pick(flag: bool) -> (u8, u16, u64, f32) {\n"
            "    let x = 1;\n"
            "    let y = if flag { x } else { 2 };\n"
            "    let z: u16 = y;\n"
            "    let k = loop { if flag { break 4; } break 5; };\n"
            "    let m: u64 = k;\n"
            "    let t = (255, 1.5);\n"
            "    let pair: (u8, f32) = t;\n"
            "    (pair.0, z, m, pair.1)\n"
            "}\n"
            "fn main() { let _ = pick(true); }\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const bool ok = no_infer_leak(a) &&
            a.locals.at(&body.at(0)).kind == Kind::UInt16 &&
            a.locals.at(&body.at(1)).kind == Kind::UInt16 &&
            a.locals.at(&body.at(3)).kind == Kind::UInt64 &&
            a.locals.at(&body.at(5)).structure &&
            a.locals.at(&body.at(5)).structure->fields.at(0).kind == Kind::UInt8 &&
            a.locals.at(&body.at(5)).structure->fields.at(1).kind == Kind::Float32;
        table.check("infer/cross-stmt-branch-loop-tuple",
                    "Constraints unify across let, if-else, loop break, and tuples",
                    "true", yes(ok));
    }

    {
        const auto p = salus::parse(
            "module u_inf_wrappers;\n"
            "fn res() -> Result<i64> { Ok(42) }\n"
            "fn main() {\n"
            "    let opt = Some(7);\n"
            "    let typed_opt: Option<i16> = opt;\n"
            "    var v: Vec<i64> = Vec::<i64>::new();\n"
            "    v.push(10);\n"
            "    let folded: i64 = v.fold(0, |acc, x| acc + x);\n"
            "    let r = res();\n"
            "    let _ = (typed_opt, folded, r);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(1).body;
        const Type& opt_t = a.locals.at(&body.at(0));
        const Type& fold_t = a.locals.at(&body.at(4));
        const bool ok = no_infer_leak(a) &&
            opt_t.structure && opt_t.structure->variants.at(0).fields.at(0).kind == Kind::Int16 &&
            fold_t.kind == Kind::Int64;
        table.check("infer/option-result-vec-fold",
                    "Numeric vars unify through Option, Result, and Vec.fold closures",
                    "true", yes(ok));
    }

    {
        const auto p = salus::parse(
            "module u_inf_float;\n"
            "fn main() {\n"
            "    let a = 1.5;\n"
            "    let b = 2e3;\n"
            "    let c = 5.0[mg];\n"
            "    let d = 3.25[mg];\n"
            "    let d32: f32[mg] = d;\n"
            "    let _ = (a, b, c, d32);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const bool ok = no_infer_leak(a) &&
            a.locals.at(&body.at(0)).kind == Kind::Number &&
            a.locals.at(&body.at(1)).kind == Kind::Number &&
            a.locals.at(&body.at(2)).kind == Kind::Number && a.locals.at(&body.at(2)).quantity &&
            a.locals.at(&body.at(3)).kind == Kind::Float32 && a.locals.at(&body.at(3)).quantity;
        const std::string bad_int = attempt([&] {
            salus::check(salus::parse("module u;\nfn main() { let a = 1.5; let _b: i32 = a; }\n"));
            return std::string("accepted");
        });
        table.check("infer/float-literals-and-rejects",
                    "FloatVar defaults to f64, adapts to f32, and rejects integer targets",
                    "true", yes(ok && bad_int.find("[E_TYPE]") != std::string::npos));
    }

    {
        const auto p = salus::parse(
            "module u_inf_unit_int;\n"
            "fn main() {\n"
            "    let def_mg = 5[mg];\n"
            "    let i32_src = 5[mg];\n"
            "    let i32_dst: i32[mg] = i32_src;\n"
            "    let dur: Duration = 5[s];\n"
            "    let _ = (def_mg, i32_dst, dur);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const bool ok = no_infer_leak(a) &&
            a.locals.at(&body.at(0)).kind == Kind::Number && a.locals.at(&body.at(0)).quantity &&
            a.locals.at(&body.at(1)).kind == Kind::Int32 && a.locals.at(&body.at(1)).quantity &&
            a.locals.at(&body.at(3)).kind == Kind::Int64 && a.locals.at(&body.at(3)).quantity;
        const std::string bad_dur = attempt([&] {
            salus::check(salus::parse("module u;\nfn main() { let s = 5[s]; let _d: Duration = s; }\n"));
            return std::string("accepted");
        });
        table.check("infer/unit-int-duration-rules",
                    "Integer unit literals default to f64[U], adapt to i32[U]/direct Duration, and block indirect Duration scaling",
                    "true", yes(ok && bad_dur.find("[E_UNIT]") != std::string::npos));
    }

    {
        const auto p = salus::parse(
            "module u_inf_float_width_link;\n"
            "fn main() {\n"
            "    let m = 10[m];\n"
            "    let s = 2[s];\n"
            "    let v = m / s;\n"
            "    let v32: f32[m/s] = v;\n"
            "    let def_w = 10[m] / 2[s];\n"
            "    let _ = (v32, def_w);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const bool ok = no_infer_leak(a) &&
            a.locals.at(&body.at(0)).kind == Kind::Float32 &&
            a.locals.at(&body.at(1)).kind == Kind::Float32 &&
            a.locals.at(&body.at(2)).kind == Kind::Float32 &&
            a.locals.at(&body.at(4)).kind == Kind::Number;
        table.check("infer/unit-mul-div-float-width-link",
                    "Unit multiplication/division propagates f32 backwards via FloatWidthLink",
                    "true", yes(ok));
    }

    {
        const auto p = salus::parse(
            "module u_inf_cast_separate;\n"
            "fn main() {\n"
            "    let x = 1;\n"
            "    let y = x as f64;\n"
            "    let _ = (x, y);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const bool ok = no_infer_leak(a) &&
            a.locals.at(&body.at(0)).kind == Kind::Int32 &&
            a.locals.at(&body.at(1)).kind == Kind::Number;
        table.check("infer/cast-preserves-local-i32",
                    "Explicit `x as f64` keeps unconstrained local `x` as i32",
                    "true", yes(ok));
    }

    {
        const std::string bad_mod = attempt([&] {
            salus::check(salus::parse("module u;\nfn main() { let x = 7 % 2; let _f: f64 = x; }\n"));
            return std::string("accepted");
        });
        const std::string bad_bit = attempt([&] {
            salus::check(salus::parse("module u;\nfn main() { let x = 1 << 2; let _f: f32 = x; }\n"));
            return std::string("accepted");
        });
        const std::string bad_not = attempt([&] {
            salus::check(salus::parse("module u;\nfn main() { let x = 1; let y = ~x; let _f: f64 = y; }\n"));
            return std::string("accepted");
        });
        table.check("infer/int-only-rejects-float",
                    "Remainder and bitwise ops mark IntVar int_only and reject float unification",
                    "true",
                    yes(bad_mod.find("[E_TYPE]") != std::string::npos &&
                        bad_bit.find("[E_TYPE]") != std::string::npos &&
                        bad_not.find("[E_TYPE]") != std::string::npos));
    }

    {
        const auto p = salus::parse(
            "module u_inf_mixed_arith;\n"
            "fn main() {\n"
            "    let x = 1 + 2.0;\n"
            "    let a = 1;\n"
            "    let b = a + 2.0;\n"
            "    let z: f32 = 1 + 2.0;\n"
            "    let _ = (x, b, z);\n"
            "}\n");
        const Analysis a = analyze(p);
        const auto& body = p.functions.at(0).body;
        const bool ok = no_infer_leak(a) &&
            a.locals.at(&body.at(0)).kind == Kind::Number &&
            a.locals.at(&body.at(1)).kind == Kind::Number &&
            a.locals.at(&body.at(2)).kind == Kind::Number &&
            a.locals.at(&body.at(3)).kind == Kind::Float32;
        table.check("infer/mixed-int-float-arithmetic",
                    "Bare IntVar without int_only unifies cleanly with FloatVar/f32/f64",
                    "true", yes(ok));
    }

    {
        const auto p = salus::parse(
            "module u_inf_no_leak;\n"
            "fn main() {\n"
            "    let x = -7 / 2;\n"
            "    let f = |n: i32| { let k = 3; n + k };\n"
            "    let r: Result<i64> = Ok(42);\n"
            "    let a = [1, 2];\n"
            "    let y = match r { Ok(v) => v, Err(_) => 0 };\n"
            "    let _ = (x, f(1), a[0], y);\n"
            "}\n");
        const Analysis a = analyze(p);
        table.check("infer/zero-leak-to-analysis",
                    "No IntVar or FloatVar remains in Analysis after check",
                    "true", yes(no_infer_leak(a)));
    }

    {
        const auto p = salus::parse(
            "module u_inf_parity;\n"
            "fn main() {\n"
            "    let x = -7 / 2;\n"
            "    let a = [10, 20, 30];\n"
            "    let y = 1 + 2.0;\n"
            "    let d: f32[m/s] = 10[m] / 2[s];\n"
            "    io::println(x);\n"
            "    io::println(a[1]);\n"
            "    io::println(y);\n"
            "    io::println(d);\n"
            "}\n");
        salus::check(p);
        std::ostringstream ast_out, mir_out, audit;
        salus::execute(p, ast_out, audit);
        salus::mir::run(salus::mir::lower(p), mir_out, audit, nullptr, {});
        const std::string want = "-3\n20\n3\n5 m/s\n";
        table.check("infer/ast-mir-parity",
                    "AST and MIR VM execute local int/float inference identically",
                    "true", yes(ast_out.str() == want && mir_out.str() == want));
    }
}

void test_mir_verify() {
    Table table("mir_verify", "compiler/prototype/mir/{mir_verify.hpp,mir_verify.cpp}");
    using namespace salus::mir;

    const auto mk_instr = [](Op op, Index dst = none, std::vector<Index> args = {},
                             Index target = 0, std::int64_t integer = 0, std::string text = {}) {
        Instruction ins{};
        ins.op = op;
        ins.dst = dst;
        ins.args = std::move(args);
        ins.target = target;
        ins.integer = integer;
        ins.text = std::move(text);
        return ins;
    };
    const auto mk_ref = [](Module& m, Type elem, bool is_mut) {
        RefShape r{};
        r.element = elem;
        r.is_mut = is_mut;
        const Index id = m.refs.size();
        m.refs.push_back(r);
        return Type{Type::Ref, id};
    };
    const auto mk_slice = [](Module& m, Type elem, bool is_mut) {
        SliceShape s{};
        s.element = elem;
        s.is_mut = is_mut;
        const Index id = m.slices.size();
        m.slices.push_back(s);
        return Type{Type::Slice, id};
    };
    const auto mk_array = [](Module& m, Type elem, std::int64_t length) {
        ArrayShape a{};
        a.element = elem;
        a.length = length;
        const Index id = m.arrays.size();
        m.arrays.push_back(a);
        return Type{Type::Array, id};
    };
    const auto mk_owned_struct = [](Module& m, std::vector<Type> fields = {Type::I32},
                                    std::optional<Type> vec_elem = std::nullopt) {
        StructShape st{};
        st.fields = std::move(fields);
        if (vec_elem) {
            st.vector_element = *vec_elem;
            st.fields.clear();
        } else {
            st.is_arc = true;
        }
        const Index id = m.structures.size();
        m.structures.push_back(std::move(st));
        return Type{Type::Struct, id};
    };
    const auto single_fn_module = [](Function fn) {
        Module m{};
        m.entry = 0;
        m.functions.push_back(std::move(fn));
        return m;
    };
    const auto rule_of = [](const Module& m) -> std::string {
        const auto err = verify(m);
        return err ? err->rule : std::string("OK");
    };

    // 1. V1 structural checks: slot bounds, jump bounds, missing terminator, Call arity, MakeStruct variant/fields.
    {
        Function bad_slot{};
        bad_slot.name = "bad_slot";
        bad_slot.slots = {Type::I32};
        bad_slot.code = {mk_instr(Op::Copy, 0, {99}), mk_instr(Op::Return)};

        Function bad_jump{};
        bad_jump.name = "bad_jump";
        bad_jump.code = {mk_instr(Op::Jump, none, {}, 5)};

        Function no_term{};
        no_term.name = "no_term";
        no_term.slots = {Type::I32};
        no_term.code = {mk_instr(Op::Integer, 0)};

        Module call_m{};
        Function callee{};
        callee.name = "callee";
        callee.parameters = 1;
        callee.slots = {Type::I32};
        callee.code = {mk_instr(Op::Return)};
        Function bad_call{};
        bad_call.name = "bad_call";
        bad_call.code = {mk_instr(Op::Call, none, {}, 1), mk_instr(Op::Return)};
        call_m.entry = 0;
        call_m.functions = {std::move(bad_call), std::move(callee)};

        Module variant_m{};
        StructShape enum_sh{};
        enum_sh.variants = {{Type::I32}, {}};
        variant_m.structures.push_back(enum_sh);
        Function bad_enum{};
        bad_enum.name = "bad_enum";
        bad_enum.slots = {Type{Type::Struct, 0}, Type::I32};
        bad_enum.code = {mk_instr(Op::MakeStruct, 0, {}, 0, 2), mk_instr(Op::Return)};
        variant_m.entry = 0;
        variant_m.functions.push_back(std::move(bad_enum));

        const std::string got =
            rule_of(single_fn_module(bad_slot)) + "|" + rule_of(single_fn_module(bad_jump)) + "|" +
            rule_of(single_fn_module(no_term)) + "|" + rule_of(call_m) + "|" + rule_of(variant_m);
        table.check("v1/structural-rejections",
                    "V1 rejects out-of-range slot, bad jump target, missing terminator, Call arity, and bad variant tag",
                    "V1|V1|V1|V1|V1", got);
    }

    // 2. V2 type checks: Branch, Binary, Scale, DurationFromSeconds, FloatMin, IntUnitConvert, Ref strengthening.
    {
        Function br{};
        br.name = "br";
        br.slots = {Type::I32};
        br.code = {mk_instr(Op::Integer, 0),
                   [&] { auto i = mk_instr(Op::Branch, none, {0}, 1); i.otherwise = 2; return i; }(),
                   mk_instr(Op::Return), mk_instr(Op::Return)};

        Function bin{};
        bin.name = "bin";
        bin.slots = {Type::I32, Type::F64, Type::I32};
        bin.code = {mk_instr(Op::Integer, 0), mk_instr(Op::Float, 1),
                    mk_instr(Op::Binary, 2, {0, 1}, 0, 0, "+"), mk_instr(Op::Return)};

        Function scale{};
        scale.name = "scale";
        scale.slots = {Type::I32, Type::I32};
        scale.code = {mk_instr(Op::Integer, 0), mk_instr(Op::Scale, 1, {0}), mk_instr(Op::Return)};

        Function dur_bad{};
        dur_bad.name = "dur_bad";
        dur_bad.slots = {Type::F64, Type::F64};
        dur_bad.code = {mk_instr(Op::Float, 0), mk_instr(Op::DurationFromSeconds, 1, {0}), mk_instr(Op::Return)};

        Function fmin_bad_arity{};
        fmin_bad_arity.name = "fmin_arity";
        fmin_bad_arity.slots = {Type::F64, Type::F64};
        fmin_bad_arity.code = {mk_instr(Op::Float, 0), mk_instr(Op::FloatMin, 1, {0}), mk_instr(Op::Return)};

        Function fmin_bad_type{};
        fmin_bad_type.name = "fmin_type";
        fmin_bad_type.slots = {Type::I32, Type::F64, Type::F64};
        fmin_bad_type.code = {mk_instr(Op::Integer, 0), mk_instr(Op::Float, 1),
                              mk_instr(Op::FloatMin, 2, {0, 1}), mk_instr(Op::Return)};

        Function fmin_ok{};
        fmin_ok.name = "fmin_ok";
        fmin_ok.slots = {Type::F64, Type::F64, Type::F64};
        fmin_ok.code = {mk_instr(Op::Float, 0), mk_instr(Op::Float, 1),
                        mk_instr(Op::FloatMin, 2, {0, 1}), mk_instr(Op::Return)};

        Function iuc_ok{};
        iuc_ok.name = "iuc_ok";
        iuc_ok.slots = {Type::I32, Type::I32, Type::Bool, Type::I32};
        iuc_ok.code = {mk_instr(Op::Integer, 0), mk_instr(Op::Integer, 1),
                       mk_instr(Op::IntUnitConvertOk, 2, {0, 1}),
                       mk_instr(Op::IntUnitConvertValue, 3, {0, 1}), mk_instr(Op::Return)};

        Function iuc_bad_mode{};
        iuc_bad_mode.name = "iuc_bad";
        iuc_bad_mode.slots = {Type::I32, Type::F64, Type::Bool};
        iuc_bad_mode.code = {mk_instr(Op::Integer, 0), mk_instr(Op::Float, 1),
                             mk_instr(Op::IntUnitConvertOk, 2, {0, 1}), mk_instr(Op::Return)};

        Function parse_f32_ok{};
        parse_f32_ok.name = "parse_f32_ok";
        parse_f32_ok.slots = {Type::Text, Type::F32};
        parse_f32_ok.code = {mk_instr(Op::String, 0), mk_instr(Op::TextParseIntValue, 1, {0}, 0, 5),
                             mk_instr(Op::Return)};

        Function parse_f32_bad{};
        parse_f32_bad.name = "parse_f32_bad";
        parse_f32_bad.slots = {Type::Text, Type::I32};
        parse_f32_bad.code = {mk_instr(Op::String, 0), mk_instr(Op::TextParseIntValue, 1, {0}, 0, 5),
                              mk_instr(Op::Return)};

        Function widen_char_ok{};
        widen_char_ok.name = "widen_char_ok";
        widen_char_ok.slots = {Type::U8, Type::Char, Type::U32};
        widen_char_ok.code = {mk_instr(Op::Integer, 0), mk_instr(Op::WidenUnsigned, 1, {0}),
                              mk_instr(Op::WidenUnsigned, 2, {1}), mk_instr(Op::Return)};

        Function widen_bad{};
        widen_bad.name = "widen_bad";
        widen_bad.slots = {Type::I32, Type::U8};
        widen_bad.code = {mk_instr(Op::Integer, 0), mk_instr(Op::WidenUnsigned, 1, {0}), mk_instr(Op::Return)};

        Module ref_str_m{};
        const Type sh = mk_ref(ref_str_m, Type::I32, false);
        const Type mu = mk_ref(ref_str_m, Type::I32, true);
        Function ref_bad{};
        ref_bad.name = "ref_bad";
        ref_bad.parameters = 1;
        ref_bad.slots = {sh, mu};
        ref_bad.code = {mk_instr(Op::Copy, 1, {0}), mk_instr(Op::Return)};
        ref_str_m.entry = 0;
        ref_str_m.functions.push_back(std::move(ref_bad));

        const std::string got =
            rule_of(single_fn_module(br)) + "|" + rule_of(single_fn_module(bin)) + "|" +
            rule_of(single_fn_module(scale)) + "|" + rule_of(single_fn_module(dur_bad)) + "|" +
            rule_of(single_fn_module(fmin_bad_arity)) + "|" + rule_of(single_fn_module(fmin_bad_type)) + "|" +
            rule_of(single_fn_module(fmin_ok)) + "|" + rule_of(single_fn_module(iuc_ok)) + "|" +
            rule_of(single_fn_module(iuc_bad_mode)) + "|" + rule_of(single_fn_module(parse_f32_ok)) + "|" +
            rule_of(single_fn_module(parse_f32_bad)) + "|" + rule_of(single_fn_module(widen_char_ok)) + "|" +
            rule_of(single_fn_module(widen_bad)) + "|" + rule_of(ref_str_m);
        table.check("v2/op-type-checks",
                    "V2 rejects Branch/Binary/Scale/DurationFromSeconds/FloatMin/IntUnitConvert/TextParse/Widen/Ref errors and accepts valid forms",
                    "V2|V2|V2|V2|V1|V2|OK|OK|V2|OK|V2|OK|V2|V2", got);
    }

    // 3. V2 positive: &mut [T] -> &[T] and &mut T -> &T weakening accepted.
    {
        Module m{};
        const Type mu_sl = mk_slice(m, Type::I32, true);
        const Type sh_sl = mk_slice(m, Type::I32, false);
        const Type mu_r = mk_ref(m, Type::I32, true);
        const Type sh_r = mk_ref(m, Type::I32, false);
        Function fn{};
        fn.name = "weaken";
        fn.parameters = 2;
        fn.slots = {mu_sl, mu_r, sh_sl, sh_r};
        fn.code = {mk_instr(Op::Copy, 2, {0}), mk_instr(Op::Copy, 3, {1}), mk_instr(Op::Return)};
        m.entry = 0;
        m.functions.push_back(std::move(fn));
        table.check("v2/mut-to-shared-weakening",
                    "V2 accepts weakening &mut [T] -> &[T] and &mut T -> &T",
                    "OK", rule_of(m));
    }

    // 4. V3 uninitialized slot read rejected.
    {
        Function fn{};
        fn.name = "uninit";
        fn.parameters = 1;
        fn.slots = {Type::Bool, Type::I32, Type::I32};
        auto br = mk_instr(Op::Branch, none, {0}, 1);
        br.otherwise = 3;
        fn.code = {
            br,
            mk_instr(Op::Integer, 1),
            mk_instr(Op::Jump, none, {}, 3),
            mk_instr(Op::Copy, 2, {1}),
            mk_instr(Op::Return),
        };
        table.check("v3/uninit-read-rejected",
                    "V3 rejects reading a slot initialized on only one incoming path",
                    "V3", rule_of(single_fn_module(fn)));
    }

    // 5. V3 positive edge cases: 0-slot loop{}, Drop of conditionally initialized owner, 0..1 loop move.
    {
        Function empty_loop{};
        empty_loop.name = "empty_loop";
        empty_loop.code = {mk_instr(Op::Jump, none, {}, 0)};

        Module cond_drop_m{};
        const Type st = mk_owned_struct(cond_drop_m);
        Function cond_drop{};
        cond_drop.name = "cond_drop";
        cond_drop.parameters = 2;
        cond_drop.slots = {Type::Bool, Type::I32, st};
        cond_drop.owners = {2};
        auto br = mk_instr(Op::Branch, none, {0}, 1);
        br.otherwise = 3;
        cond_drop.code = {
            br,
            mk_instr(Op::MakeStruct, 2, {1}),
            mk_instr(Op::Jump, none, {}, 3),
            mk_instr(Op::Drop, none, {2}),
            mk_instr(Op::Return),
        };
        cond_drop_m.entry = 0;
        cond_drop_m.functions.push_back(std::move(cond_drop));

        const auto p_once = salus::parse(
            "module u_once_move;\n"
            "struct Item { x: String; ~Item() { trace::audit(self.x); } }\n"
            "fn consume(v: Item) {}\n"
            "fn main() {\n"
            "    let a = Item { x: String::from(\"ok\") };\n"
            "    for i in 0..1 { consume(a); }\n"
            "}\n");
        const Module once_m = lower(p_once);

        const std::string got = rule_of(single_fn_module(empty_loop)) + "|" + rule_of(cond_drop_m) + "|" +
                                rule_of(once_m);
        table.check("v3/edge-cases-accepted",
                    "V3 handles 0-slot loop{}, Drop of conditionally uninit slot, and single-iter 0..1 move",
                    "OK|OK|OK", got);
    }

    // 6. V4 live owner at Return and CancelReturn rejected.
    {
        Module m_ret{};
        const Type st = mk_owned_struct(m_ret);
        Function f_ret{};
        f_ret.name = "leak_ret";
        f_ret.parameters = 1;
        f_ret.slots = {Type::I32, st};
        f_ret.owners = {1};
        f_ret.code = {mk_instr(Op::MakeStruct, 1, {0}), mk_instr(Op::Return)};
        m_ret.entry = 0;
        m_ret.functions.push_back(std::move(f_ret));

        Module m_cancel = m_ret;
        m_cancel.functions[0].name = "leak_cancel";
        m_cancel.functions[0].code.back() = mk_instr(Op::CancelReturn);

        table.check("v4/live-owner-at-return-rejected",
                    "V4 rejects returning or cancelling while an owning slot holds a live value",
                    "V4|V4", rule_of(m_ret) + "|" + rule_of(m_cancel));
    }

    // 7. V4 positive ownership transfers via CopyToOwner, Call, Return, RepeatArray(len=1 vs 0), StoreField, VecPush.
    {
        Module m{};
        const Type elem = mk_owned_struct(m);
        const Type vec_t = mk_owned_struct(m, {}, elem);
        const Type outer = mk_owned_struct(m, {elem});
        const Type arr1 = mk_array(m, elem, 1);
        const Type arr0 = mk_array(m, elem, 0);

        Function sink{};
        sink.name = "sink";
        sink.parameters = 1;
        sink.slots = {elem};
        sink.owners = {0};
        sink.code = {mk_instr(Op::Drop, none, {0}), mk_instr(Op::Return)};

        Function make_ret{};
        make_ret.name = "make_ret";
        make_ret.slots = {Type::I32, elem};
        make_ret.owners = {1};
        make_ret.result = elem;
        make_ret.code = {mk_instr(Op::Integer, 0), mk_instr(Op::MakeStruct, 1, {0}),
                         mk_instr(Op::Return, none, {1})};

        Function caller{};
        caller.name = "caller";
        caller.slots = {
            Type::I32, elem, elem, outer, arr1, elem, arr0, vec_t, elem
        };
        caller.owners = {1, 2, 3, 4, 5, 6, 7, 8};
        caller.code = {
            mk_instr(Op::Integer, 0),
            mk_instr(Op::MakeStruct, 1, {0}),
            mk_instr(Op::Copy, 2, {1}),                  // CopyToOwner transfers 1 -> 2
            mk_instr(Op::Call, none, {2}, 0),            // Call transfers 2 into sink's owner param
            mk_instr(Op::Call, 1, {}, 1),                // Call receives returned owner
            mk_instr(Op::MakeStruct, 3, {1}),            // MakeStruct consumes 1
            mk_instr(Op::Drop, none, {3}),
            mk_instr(Op::MakeStruct, 1, {0}),
            mk_instr(Op::RepeatArray, 4, {1}),           // RepeatArray len 1 transfers 1 -> 4
            mk_instr(Op::Drop, none, {4}),
            mk_instr(Op::MakeStruct, 5, {0}),
            mk_instr(Op::RepeatArray, 6, {5}),           // RepeatArray len 0 does not transfer 5
            mk_instr(Op::Drop, none, {5}),               // so 5 still needs Drop
            mk_instr(Op::Drop, none, {6}),
            mk_instr(Op::MakeStruct, 1, {0}),
            mk_instr(Op::MakeStruct, 3, {1}),
            mk_instr(Op::MakeStruct, 8, {0}),
            mk_instr(Op::StoreField, none, {3, 8}),      // StoreField transfers 8 -> 3
            mk_instr(Op::Drop, none, {3}),
            mk_instr(Op::MakeStruct, 7, {}),
            mk_instr(Op::MakeStruct, 8, {0}),
            mk_instr(Op::VecPush, none, {7, 8}),         // VecPush transfers 8 -> 7
            mk_instr(Op::Drop, none, {7}),
            mk_instr(Op::Return),
        };
        m.entry = 2;
        m.functions = {std::move(sink), std::move(make_ret), std::move(caller)};
        table.check("v4/ownership-transfers-accepted",
                    "V4 accepts CopyToOwner, Call, Return, RepeatArray(len=1 vs 0), StoreField, and VecPush",
                    "OK", rule_of(m));
    }

    // 8. V5 Drop targeting unregistered slot rejected.
    {
        Module m{};
        const Type st = mk_owned_struct(m);
        Function f_owned{};
        f_owned.name = "unreg_owned";
        f_owned.slots = {Type::I32, st};
        f_owned.code = {mk_instr(Op::Integer, 0), mk_instr(Op::MakeStruct, 1, {0}),
                        mk_instr(Op::Drop, none, {1}), mk_instr(Op::Return)};

        Function f_scalar{};
        f_scalar.name = "unreg_scalar";
        f_scalar.slots = {Type::I32};
        f_scalar.code = {mk_instr(Op::Integer, 0), mk_instr(Op::Drop, none, {0}), mk_instr(Op::Return)};

        table.check("v5/unregistered-drop-rejected",
                    "V5 rejects Op::Drop targeting a slot not in Function::owners",
                    "V5|V5", rule_of([&] {
                        Module c = m;
                        c.entry = 0;
                        c.functions.push_back(std::move(f_owned));
                        return c;
                    }()) + "|" + rule_of(single_fn_module(f_scalar)));
    }

    // 9. All 4 real lowering paths (default, debug, retain_destructors, repl_cell) verify clean.
    {
        const std::string got = attempt([&] {
            const auto prog = salus::parse(
                "module u_four_paths;\n"
                "struct Res { tag: i32; ~Res() { trace::audit(\"drop\"); } }\n"
                "fn bump(r: &mut i32) -> i32 { *r += 1; *r }\n"
                "fn main() {\n"
                "    let r = Res { tag: 1 };\n"
                "    var xs = Vec::<i32>::new();\n"
                "    xs.push(4);\n"
                "    var x: i32 = 2;\n"
                "    let y = bump(&mut x);\n"
                "    let _m = 1.0.min(2.0);\n"
                "    let _d = Duration::from_secs_f64(1.5, round: Nearest);\n"
                "    let _s = 100.0[mg] as f64[g];\n"
                "    let m1: i32[mg] = 1000[mg];\n"
                "    let m2: i32[mg] = 1500[mg];\n"
                "    let _c = m1.checked_convert::<i32[g]>();\n"
                "    let _rc = m2.round_convert::<i32[g]>(RoundingMode::HalfEven);\n"
                "    io::println(r.tag + xs[0] + y);\n"
                "}\n");
            salus::detail::Effects effects;
            const auto analysis = salus::detail::analyze(prog, true, nullptr, &effects);
            const Module m_def = lower(prog, false);
            const Module m_dbg = lower(prog, true);
            const Module m_ret = lower(prog, analysis, true, true);

            salus::Statement repl_stmt = salus::parse_repl_cell("1 + 2");
            repl_stmt.kind = salus::Statement::Kind::Tail;
            salus::Function repl_cell{};
            repl_cell.pos = repl_cell.result.pos = repl_stmt.pos;
            repl_cell.name = "<repl>";
            repl_cell.body.push_back(std::move(repl_stmt));
            salus::detail::CellBindings staged;
            const auto repl_analysis = salus::detail::analyze_repl_cell(prog, effects, repl_cell, staged);
            const Module m_repl = lower_repl_cell(repl_cell, repl_analysis);

            return rule_of(m_def) + "|" + rule_of(m_dbg) + "|" +
                   rule_of(m_ret) + "|" + rule_of(m_repl);
        });
        table.check("lower/four-paths-zero-violations",
                    "default, debug, retain_destructors, and repl_cell lowerings all pass mir::verify",
                    "OK|OK|OK|OK", got);
    }

    // 9b. Used and unused generic struct destructors lower cleanly across all 4 paths (#608).
    {
        const std::string got = attempt([&] {
            const auto prog = salus::parse(
                "module u_generic_dtor_four_paths;\n"
                "export struct UsedGuard<T> { export v: T; ~UsedGuard() { io::println(1); } }\n"
                "export struct UnusedGuard<T> { export v: T; ~UnusedGuard() { io::println(2); } }\n"
                "fn main() {\n"
                "    let g = UsedGuard::<i32> { v: 7 };\n"
                "    io::println(g.v);\n"
                "}\n");
            salus::detail::Effects effects;
            const auto analysis = salus::detail::analyze(prog, true, nullptr, &effects);
            const Module m_def = lower(prog, false);
            const Module m_dbg = lower(prog, true);
            const Module m_ret = lower(prog, analysis, true, true);

            salus::Statement repl_stmt = salus::parse_repl_cell("{ let g = UnusedGuard::<i32> { v: 9 }; g.v }");
            repl_stmt.kind = salus::Statement::Kind::Tail;
            salus::Function repl_cell{};
            repl_cell.pos = repl_cell.result.pos = repl_stmt.pos;
            repl_cell.name = "<repl>";
            repl_cell.body.push_back(std::move(repl_stmt));
            salus::detail::CellBindings staged;
            const auto repl_analysis = salus::detail::analyze_repl_cell(prog, effects, repl_cell, staged);
            const Module m_repl = lower_repl_cell(repl_cell, repl_analysis);
            const bool has_cell_dtor = std::ranges::any_of(m_repl.functions, [](const Function& fn) {
                return fn.name == "~UnusedGuard::<i32>" && !fn.code.empty();
            });

            return rule_of(m_def) + "|" + rule_of(m_dbg) + "|" +
                   rule_of(m_ret) + "|" + rule_of(m_repl) + "|" + (has_cell_dtor ? "dtor" : "missing");
        });
        table.check("lower/generic-struct-destructor-four-paths",
                    "used and unused generic struct destructors pass mir::verify across all 4 lowering paths",
                    "OK|OK|OK|OK|dtor", got);
    }

    // 9c. Phase 2C Box<T>, nested Vec<T>, and raw pointer / slice ops pass mir::verify and reject malformed IR (#591).
    {
        const std::string got = attempt([&] {
            const auto prog = salus::parse(
                "module u_phase2c_verify;\n"
                "enum Tree { Leaf(i32), Node(Box<Tree>, Box<Tree>) }\n"
                "fn main() {\n"
                "    let t = Tree::Node(Box::new(Tree::Leaf(1)), Box::new(Tree::Leaf(2)));\n"
                "    var vv = Vec::<Vec<i32>>::new();\n"
                "    var row = Vec::<i32>::new();\n"
                "    row.push(7);\n"
                "    vv.push(row);\n"
                "    var arr: [i32; 2] = [3, 4];\n"
                "    let pc = ptr::from_ref(&arr[0]);\n"
                "    let pm = ptr::from_mut(&mut arr[1]);\n"
                "    let n = ptr::null::<i32>();\n"
                "    #[safety(\"unit verify raw ptr ops\")]\n"
                "    unsafe {\n"
                "        *pm = *pc + 1;\n"
                "        let len2: usize = 2;\n"
                "        let s = slice::from_raw_parts(pc, len2);\n"
                "        io::println(s[0] + vv[0][0]);\n"
                "    }\n"
                "    let _ = n.is_null();\n"
                "    let _ = t;\n"
                "}\n");
            salus::detail::Effects effects;
            const auto analysis = salus::detail::analyze(prog, true, nullptr, &effects);
            const Module m_def = lower(prog, false);
            const Module m_dbg = lower(prog, true);
            const Module m_ret = lower(prog, analysis, true, true);

            Function bad_null{};
            bad_null.name = "bad_null";
            bad_null.slots = {Type::I32};
            bad_null.code = {mk_instr(Op::RawPtrNull, 0), mk_instr(Op::Return)};

            Function bad_write{};
            bad_write.name = "bad_write";
            bad_write.slots = {Type::I32, Type::I32};
            bad_write.code = {mk_instr(Op::Integer, 0), mk_instr(Op::Integer, 1),
                              mk_instr(Op::RawPtrWrite, none, {0, 1}), mk_instr(Op::Return)};

            Function bad_slice{};
            bad_slice.name = "bad_slice";
            bad_slice.slots = {Type::RawPtr, Type::I32, Type::Bool};
            bad_slice.code = {mk_instr(Op::RawPtrNull, 0), mk_instr(Op::Integer, 1),
                              mk_instr(Op::SliceFromRawParts, 2, {0, 1}), mk_instr(Op::Return)};

            return rule_of(m_def) + "|" + rule_of(m_dbg) + "|" + rule_of(m_ret) + "|" +
                   rule_of(single_fn_module(bad_null)) + "|" +
                   rule_of(single_fn_module(bad_write)) + "|" +
                   rule_of(single_fn_module(bad_slice));
        });
        table.check("lower/phase2c-box-vec-rawptr-verify",
                    "Phase 2C Box<T>, nested Vec<T>, and RawPtr/SliceFromRawParts pass mir::verify and reject bad IR",
                    "OK|OK|OK|V2|V2|V2", got);
    }

    // 9d. Phase 3 pinned Secret<T>, normalized PatientId, and cohort Phi aggregation ops pass mir::verify and reject bad IR (#592).
    {
        const std::string got = attempt([&] {
            const auto prog = salus::parse(
                "module u_phase3_verify;\n"
                "fn main() {\n"
                "    let s1 = Secret::new(\"alpha\");\n"
                "    let s2 = Secret::new(\"alpha\");\n"
                "    let _ = s1.ct_eq(&s2);\n"
                "    let _ = s1.byte_len();\n"
                "    let _ = s1.is_empty();\n"
                "    let _ = s1.try_mlock();\n"
                "    let p1 = PatientId::new(\"  MRN-7  \");\n"
                "    let phi = Phi::new(\"MRN-7\");\n"
                "    let p2 = PatientId::from_phi(&phi);\n"
                "    let _ = p1.matches(&p2);\n"
                "    let _ = p1.is_empty();\n"
                "    let c = loinc!(\"2345-7\");\n"
                "    let _ = c.as_str();\n"
                "    let vals: [Phi<i32>; 3] = [Phi::new(10), Phi::new(20), Phi::new(30)];\n"
                "    let _ = Phi::aggregate_count(&vals, 3);\n"
                "    let _ = Phi::aggregate_sum_i32(&vals, 3);\n"
                "}\n");
            salus::detail::Effects effects;
            const auto analysis = salus::detail::analyze(prog, true, nullptr, &effects);
            const Module m_def = lower(prog, false);
            const Module m_dbg = lower(prog, true);
            const Module m_ret = lower(prog, analysis, true, true);

            Function bad_secret{};
            bad_secret.name = "bad_secret";
            bad_secret.slots = {Type::I32, Type::I32};
            bad_secret.code = {mk_instr(Op::Integer, 0), mk_instr(Op::SecretByteLen, 1, {0}), mk_instr(Op::Return)};

            Function bad_pid{};
            bad_pid.name = "bad_pid";
            bad_pid.slots = {Type::I32, Type::Bool};
            bad_pid.code = {mk_instr(Op::Integer, 0), mk_instr(Op::PatientIdIsEmpty, 1, {0}), mk_instr(Op::Return)};

            return rule_of(m_def) + "|" + rule_of(m_dbg) + "|" + rule_of(m_ret) + "|" +
                   rule_of(single_fn_module(bad_secret)) + "|" +
                   rule_of(single_fn_module(bad_pid));
        });
        table.check("lower/phase3-secret-patientid-verify",
                    "Phase 3 Secret<T>, PatientId, and cohort Phi ops pass mir::verify and reject bad IR",
                    "OK|OK|OK|V2|V2", got);
    }

    // 10. Deterministic single-instruction mutation harness over lowered MIR modules.
    {
        const std::string got = attempt([&] {
            const std::vector<std::string> corpus_sources = {
                "module mut_owner;\n"
                "struct Own { v: i32; ~Own() { trace::audit(\"o\"); } }\n"
                "fn main() { let o = Own { v: 1 }; io::println(o.v); }\n",
                "module mut_ctrl;\n"
                "fn step(n: i32) -> i32 { if n > 0 { n + 1 } else { n + 2 } }\n"
                "fn main() { var s: i32 = 0; for i in 0..3 { s = s + step(i); } io::println(s); }\n",
                "module mut_ops;\n"
                "struct Boxed { label: String; ~Boxed() { trace::audit(self.label); } }\n"
                "fn main() {\n"
                "    let b = Boxed { label: String::from(\"x\") };\n"
                "    let _d = Duration::from_secs_f64(2.0, round: Nearest);\n"
                "    let _m = 3.0.min(4.0);\n"
                "    let a: i32 = 10;\n"
                "    let c: i32 = a + 20;\n"
                "    io::println(f\"{b.label} {c}\");\n"
                "}\n",
            };
            std::size_t drop_total = 0, drop_v4 = 0;
            std::size_t owner_total = 0, owner_v5 = 0;
            std::size_t jump_total = 0, jump_v1 = 0;
            std::size_t type_total = 0, type_v2 = 0;
            std::size_t uninit_total = 0, uninit_v3 = 0;
            std::size_t comp_total = 0, comp_caught = 0;

            for (const std::string& src : corpus_sources) {
                const Module base = lower(salus::parse(src));
                for (Index fi = 0; fi < base.functions.size(); ++fi) {
                    const Function& fn = base.functions[fi];
                    for (Index pc = 0; pc < fn.code.size(); ++pc) {
                        const Instruction& ins = fn.code[pc];
                        if (ins.op == Op::Drop) {
                            for (Index target_slot : ins.args) {
                                ++owner_total;
                                Module m = base;
                                auto& owners = m.functions[fi].owners;
                                owners.erase(std::remove(owners.begin(), owners.end(), target_slot), owners.end());
                                if (rule_of(m) == "V5") ++owner_v5;
                            }
                            if (fn.name == "main") {
                                ++drop_total;
                                Module m = base;
                                m.functions[fi].code[pc] = mk_instr(Op::Site, none, {}, none);
                                if (rule_of(m) == "V4") ++drop_v4;
                            }
                        } else if (ins.op == Op::Jump) {
                            ++jump_total;
                            Module m = base;
                            m.functions[fi].code[pc].target = m.functions[fi].code.size();
                            if (rule_of(m) == "V1") ++jump_v1;
                        } else if (ins.op == Op::Binary && !ins.args.empty()) {
                            if (ins.text == "+") {
                                ++comp_total;
                                Module m = base;
                                m.functions[fi].code[pc].text = "-";
                                if (verify(m)) ++comp_caught;
                            }
                            if (fn.slots[ins.args[0]] == Type::I32) {
                                ++type_total;
                                Module mt = base;
                                mt.functions[fi].slots[ins.args[0]] = Type::F32;
                                if (rule_of(mt) == "V2") ++type_v2;

                                ++uninit_total;
                                Module mu = base;
                                const Index fresh = mu.functions[fi].slots.size();
                                mu.functions[fi].slots.push_back(Type::I32);
                                mu.functions[fi].code[pc].args[0] = fresh;
                                if (rule_of(mu) == "V3") ++uninit_v3;
                            }
                        } else if (ins.op == Op::Integer && fn.slots[ins.dst] == Type::I32) {
                            ++comp_total;
                            Module m = base;
                            m.functions[fi].code[pc].integer += 1;
                            if (verify(m)) ++comp_caught;
                        }
                    }
                }
            }
            const bool mut_ok =
                drop_v4 >= 2 && drop_total >= drop_v4 &&
                owner_total > 0 && owner_v5 == owner_total &&
                jump_total > 0 && jump_v1 == jump_total &&
                type_total > 0 && type_v2 == type_total &&
                uninit_total > 0 && uninit_v3 == uninit_total &&
                comp_total > 0 && comp_caught == 0;
            if (mut_ok) return std::string("true");
            return "drop=" + std::to_string(drop_v4) + "/" + std::to_string(drop_total) +
                   " owner=" + std::to_string(owner_v5) + "/" + std::to_string(owner_total) +
                   " jump=" + std::to_string(jump_v1) + "/" + std::to_string(jump_total) +
                   " type=" + std::to_string(type_v2) + "/" + std::to_string(type_total) +
                   " uninit=" + std::to_string(uninit_v3) + "/" + std::to_string(uninit_total) +
                   " comp=" + std::to_string(comp_caught) + "/" + std::to_string(comp_total);
        });
        table.check("mutation/single-instruction-harness",
                    "Deterministic single mutations catch V1/V2/V3/V4/V5 while ignoring +/- and int constant flips",
                    "true", got);
    }

    const auto entry_rule_of = [](auto&& fn) -> std::string {
        try {
            fn();
            return "OK";
        } catch (const VerificationFailure& failure) {
            return failure.error.rule;
        }
    };

    const Module unit_mod = lower(salus::parse(
        "module u_entry_u;\n"
        "fn helper(x: i32) { io::println(\"BAD\"); }\n"
        "fn main() {}\n"));
    const Module i32_mod = lower(salus::parse(
        "module u_entry_i;\n"
        "fn main() -> i32 { 0 }\n"));
    const Module res_mod = lower(salus::parse(
        "module u_entry_r;\n"
        "struct S { x: i32; }\n"
        "fn s_fn() -> S { S { x: 1 } }\n"
        "fn main() -> Result<void> { Result::Ok(()) }\n"));

    // 11. mir::run rejects invalid entry index, parameterized entry, and result_main mismatches before execution.
    {
        std::ostringstream out, audit;
        const auto run_check = [&](Module m) {
            return entry_rule_of([&] { (void)salus::mir::run(m, out, audit, nullptr, {}); });
        };
        Module m1 = unit_mod;
        m1.entry = m1.functions.size();
        Module m2 = unit_mod;
        m2.entry = none;
        Module m3 = unit_mod;
        m3.entry = 0; // helper(x: i32)
        Module m4 = unit_mod;
        m4.result_main = true;
        Module m5 = i32_mod;
        m5.result_main = true;
        Module m6 = res_mod;
        m6.result_main = false;
        Module m7 = res_mod;
        m7.entry = 0; // s_fn() -> S
        m7.result_main = true;

        const std::string got = run_check(m1) + "|" + run_check(m2) + "|" + run_check(m3) + "|" +
                                run_check(m4) + "|" + run_check(m5) + "|" + run_check(m6) + "|" +
                                run_check(m7) + "|out=" + (out.str().empty() ? "empty" : out.str());
        table.check("entry/mir-run-reject",
                    "mir::run rejects out-of-range entry, param entry, and result_main mismatches prior to execution",
                    "V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|out=empty", got);
    }

    // 12. mir::emit_llvm rejects the same entry/result_main violations before emitting IR.
    {
        std::ostringstream ir;
        const auto emit_check = [&](Module m) {
            return entry_rule_of([&] {
                salus::mir::emit_llvm(m, "entry_test.sal", ir, false, salus::RunOptions{}, false);
            });
        };
        Module m1 = unit_mod;
        m1.entry = m1.functions.size();
        Module m2 = unit_mod;
        m2.entry = none;
        Module m3 = unit_mod;
        m3.entry = 0;
        Module m4 = unit_mod;
        m4.result_main = true;
        Module m5 = i32_mod;
        m5.result_main = true;
        Module m6 = res_mod;
        m6.result_main = false;
        Module m7 = res_mod;
        m7.entry = 0;
        m7.result_main = true;

        const std::string got = emit_check(m1) + "|" + emit_check(m2) + "|" + emit_check(m3) + "|" +
                                emit_check(m4) + "|" + emit_check(m5) + "|" + emit_check(m6) + "|" +
                                emit_check(m7) + "|ir=" + (ir.str().empty() ? "empty" : "nonempty");
        table.check("entry/emit-llvm-reject",
                    "emit_llvm rejects invalid entry index, param entry, and result_main mismatches prior to IR emission",
                    "V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|ir=empty", got);
    }

    // 13. Breakpoint condition entry validation and live Machine::test_condition rejection.
    {
        const Module cond_mod = lower(salus::parse(
            "module u_cond;\n"
            "fn pred(x: i32) -> bool { io::println(\"COND\"); x > 0 }\n"
            "fn ret_i32(x: i32) -> i32 { x }\n"
            "fn main() {}\n"));
        Module good_pred = cond_mod;
        good_pred.entry = 0;
        Module bad_oor = good_pred;
        bad_oor.entry = bad_oor.functions.size();
        Module bad_res_main = good_pred;
        bad_res_main.result_main = true;
        Module bad_non_bool = cond_mod;
        bad_non_bool.entry = 1; // ret_i32

        const auto cond_rule = [](const Module& m, std::size_t argc) -> std::string {
            const auto err = verify_condition_entry(m, argc);
            return err ? err->rule : "OK";
        };

        struct ProbeDebugger final : salus::mir::Debugger {
            const DebugPredicate& pred;
            explicit ProbeDebugger(const DebugPredicate& p) : pred(p) {}
            std::uint64_t task_started() override { return 1; }
            void task_finished(std::uint64_t) noexcept override {}
            void site(const DebugSite&, const DebugStack&, const DebugEvaluate& evaluate) override {
                (void)evaluate(pred);
            }
            void panic(const DebugSite&, const char*, bool, const DebugStack&) override {}
            void data_change(const DebugSite&, std::int32_t, std::int32_t, std::int32_t, const DebugStack&) override {}
        };

        const Module dbg_prog = lower(salus::parse(
            "module u_dbg_site;\n"
            "fn main() {\n"
            "    let x: i32 = 7;\n"
            "    io::println(x);\n"
            "}\n"), true);
        std::ostringstream dbg_out, dbg_audit;
        const auto run_pred = [&](DebugPredicate p) {
            return entry_rule_of([&] {
                ProbeDebugger dbg(p);
                (void)salus::mir::run(dbg_prog, dbg_out, dbg_audit, nullptr, {}, &dbg);
            });
        };
        const std::string got = cond_rule(good_pred, 1) + "|" + cond_rule(bad_oor, 1) + "|" +
                                cond_rule(bad_res_main, 1) + "|" + cond_rule(good_pred, 2) + "|" +
                                cond_rule(bad_non_bool, 1) + "|" +
                                run_pred(DebugPredicate{good_pred, {0, 0}}) + "|" +
                                run_pred(DebugPredicate{bad_non_bool, {0}}) + "|out=" +
                                (dbg_out.str().empty() ? "empty" : dbg_out.str());
        table.check("entry/condition-reject",
                    "verify_condition_entry and Machine::test_condition reject invalid breakpoint predicates",
                    "OK|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|out=empty", got);
    }

    // 14. emit_repl_llvm / verify_repl_entry rejects malformed REPL modules and cells.
    {
        Module empty_mod{};
        Module res_cell = i32_mod;
        res_cell.result_main = true;
        Module oor_mod = i32_mod;
        oor_mod.entry = oor_mod.functions.size();
        Module f64_entry = lower(salus::parse(
            "module u_repl_f64;\n"
            "fn f() -> f64 { 1.0 }\n"
            "fn main() {}\n"));
        f64_entry.entry = 0;

        std::ostringstream ir;
        const auto repl_check = [&](const Module& m, bool cell) {
            return entry_rule_of([&] { salus::mir::emit_repl_llvm(m, ir, false, cell); });
        };
        const std::string got = repl_check(empty_mod, true) + "|" + repl_check(res_cell, true) + "|" +
                                repl_check(oor_mod, false) + "|" + repl_check(f64_entry, false) + "|ir=" +
                                (ir.str().empty() ? "empty" : "nonempty");
        table.check("entry/repl-reject",
                    "emit_repl_llvm rejects empty cell modules, result_main cells, and bad REPL entries",
                    "V_ENTRY|V_ENTRY|V_ENTRY|V_ENTRY|ir=empty", got);
    }

    // 15. ICE formatting includes rule, function, pc, source location, and message.
    {
        const VerificationFailure f{
            VerificationError{"V1", 0, "main", 3, Position{12, 5, 0}, "Jump target out of range"},
            {"demo.sal"},
        };
        const std::string msg1 = format_verification_failure(f);
        const VerificationFailure f_no_pc{
            VerificationError{"V_ENTRY", 1, "helper", none, Position{2, 1, 0}, "entry function must not take parameters"},
            {"demo.sal"},
        };
        const std::string msg2 = format_verification_failure(f_no_pc, "override.sal");
        const std::string want =
            "salus: internal compiler error: MIR verification failed [V1] in fn 'main' (pc 3) at demo.sal:12:5: Jump target out of range|"
            "salus: internal compiler error: MIR verification failed [V_ENTRY] in fn 'helper' at override.sal:2:1: entry function must not take parameters";
        table.check("ice/format",
                    "format_verification_failure emits single-line ICE with rule, function, and location",
                    want, msg1 + "|" + msg2);
    }
}

void test_mir_breakpoints() {
    using namespace salus::mir;
    Table table("mir_breakpoints", "compiler/prototype/mir/mir_breakpoints.cpp");

    const std::string src =
        "module u_bp;\n"                                                          // line 1
        "fn helper(x: i32) -> i32 { x + 1 }\n"                                    // line 2
        "fn work(x: i32, y: f64, f: bool, d: f64[mg], s: str, p: Phi<i32>, opt: Option<i32>) -> i32 {\n" // line 3
        "    let a: i32 = x + 1;\n"                                               // line 4
        "    let inner: i32 = a + 2;\n"                                           // line 5
        "    let _s = s;\n"                                                       // line 6
        "    let _p = p;\n"                                                       // line 7
        "    let _o = opt;\n"                                                     // line 8
        "    if f && y > 0.0 && d > 0.0[mg] { inner } else { a }\n"               // line 9
        "}\n"                                                                     // line 10
        "fn main() {\n"                                                           // line 11
        "    let _ = work(3, 1.5, true, 10.0[mg], \"hi\", Phi::new(1), Some(2));\n" // line 12
        "}\n";                                                                    // line 13

    const Module mod = lower(salus::parse(src), true);
    BreakpointRules rules(mod);

    // Find a site instruction on line 5 (where x, y, f, d, s, p, opt, a are all in scope; inner is not yet in scope on line 4).
    const Instruction* line4_inst = nullptr;
    const Instruction* line5_inst = nullptr;
    for (const Function& fn : mod.functions) {
        if (fn.name != "work") continue;
        for (const Instruction& inst : fn.code) {
            if (inst.op == Op::Site && inst.pos.file == 0) {
                if (inst.pos.line == 4 && !line4_inst) line4_inst = &inst;
                if (inst.pos.line == 5 && !line5_inst) line5_inst = &inst;
            }
        }
    }

    // 1. lines() lists executable lines for file 0 and empty for unknown file.
    {
        const auto l0 = rules.lines(0);
        const auto l99 = rules.lines(99);
        const bool has4 = std::ranges::find(l0, 4) != l0.end();
        const bool has5 = std::ranges::find(l0, 5) != l0.end();
        table.check("bp/lines", "BreakpointRules::lines returns executable lines per file",
                    "true|true|true|true",
                    yes(!l0.empty()) + "|" + yes(has4) + "|" + yes(has5) + "|" + yes(l99.empty()));
    }

    // 2. line, limit, and hit parse error codes.
    {
        const std::string long_cond(1025, ' ');
        const std::string long_cond_x = std::string(1025, 'x');
        const std::string long_hit(33, '1');
        const std::string got =
            std::string(rules.set(1, 0, 1, "", "")) + "|" +
            std::string(rules.set(1, 0, 5, long_cond_x, "")) + "|" +
            std::string(rules.set(1, 0, 5, "", long_hit)) + "|" +
            std::string(rules.set(1, 0, 5, "", "==")) + "|" +
            std::string(rules.set(1, 0, 5, "", ">=")) + "|" +
            std::string(rules.set(1, 0, 5, "", "%")) + "|" +
            std::string(rules.set(1, 0, 5, "", "0")) + "|" +
            std::string(rules.set(1, 0, 5, "", "-2")) + "|" +
            std::string(rules.set(1, 0, 5, "", "abc")) + "|" +
            std::string(rules.set(1, 0, 5, "", "2147483648")) + "|" +
            std::string(rules.set(1, 0, 5, long_cond, ""));
        table.check("bp/errors-line-limit-hit",
                    "set rejects invalid line, over-limit condition/hit, and malformed hit specs",
                    "line|limit|limit|hit|hit|hit|hit|hit|hit|hit|", got);
        rules.erase(1);
    }

    // 3. syntax, unsupported, and scalar error codes.
    {
        const std::string got =
            std::string(rules.set(2, 0, 5, "x ==", "")) + "|" +
            std::string(rules.set(2, 0, 5, "helper(x) > 0", "")) + "|" +
            std::string(rules.set(2, 0, 5, "(x & 1) == 0", "")) + "|" +
            std::string(rules.set(2, 0, 5, "(x as i64) > 0", "")) + "|" +
            std::string(rules.set(2, 0, 5, "match x { 1 => { let z = 1; z > 0 }, _ => false }", "")) + "|" +
            std::string(rules.set(2, 0, 5, "match opt { Some(v) => v > 0, None => false }", "")) + "|" +
            std::string(rules.set(2, 0, 5, "s == s", "")) + "|" +
            std::string(rules.set(2, 0, 5, "p == p", "")) + "|" +
            std::string(rules.set(2, 0, 5, "opt == opt", "")) + "|" +
            std::string(rules.set(2, 0, 5, "&x == &x", ""));
        table.check("bp/errors-syntax-unsupported-scalar",
                    "set rejects syntax, unsupported ops/casts/blocks, and non-scalar/masked bindings",
                    "syntax|unsupported|unsupported|unsupported|unsupported|scalar|scalar|scalar|scalar|unsupported",
                    got);
    }

    // 4. scope, unit, and type error codes.
    {
        const std::string got =
            std::string(rules.set(3, 0, 4, "inner > 0", "")) + "|" +
            std::string(rules.set(3, 0, 5, "unknown_v > 0", "")) + "|" +
            std::string(rules.set(3, 0, 5, "d > 1.0[s]", "")) + "|" +
            std::string(rules.set(3, 0, 5, "x + 1", "")) + "|" +
            std::string(rules.set(3, 0, 5, "x == f", ""));
        table.check("bp/errors-scope-unit-type",
                    "set classifies out-of-scope variables, incompatible units, and non-bool/type errors",
                    "scope|scope|unit|type|type", got);
    }

    // 5. Valid complex conditions (arithmetic, unary, cast, quantity cast, match w/ guard & block arm, if let) + idempotent re-set.
    {
        const std::string c1 = "!(x < 0) && (-x + 10) * 2 / 2 % 3 >= 0 || f";
        const std::string c2 = "(x as f64) > y && (x as i32) >= 0 && (d as f64[g]) >= 0.0[g]";
        const std::string c3 = "match x { v if v > 1 => { v == 3 }, _ => false }";
        const std::string c4 = "if let v = x { v > 0 } else { false }";
        const std::string got =
            std::string(rules.set(10, 0, 5, c1, "==2")) + "|" +
            std::string(rules.set(10, 0, 5, "  " + c1 + "  ", " ==2 ")) + "|" +
            std::string(rules.set(11, 0, 5, c2, ">=2")) + "|" +
            std::string(rules.set(12, 0, 5, c3, "%2")) + "|" +
            std::string(rules.set(13, 0, 5, c4, "1"));
        table.check("bp/valid-conditions-and-idempotent",
                    "set accepts scalar/cast/match/if-let conditions and treats identical re-set as no-op",
                    "||||", got);
    }

    // 6. match() hit modes (Exactly, From, Multiple), non-line_entry skip, false eval skip, and single Diagnostic error report.
    {
        DebugSite site{};
        site.pos = Position{5, 5, 0};
        site.instruction = line5_inst;
        site.line_entry = false;
        const auto m_non_entry = rules.match(site, [](const DebugPredicate&) { return true; });

        site.line_entry = true;
        // Eval false -> no hits, counts stay 0.
        const auto m_false = rules.match(site, [](const DebugPredicate&) { return false; });

        // Visit 1 with true: only id 13 (Exactly 1) hits.
        const auto m1 = rules.match(site, [](const DebugPredicate&) { return true; });
        // Visit 2 with true: id 10 (==2), id 11 (>=2), id 12 (%2) hit.
        const auto m2 = rules.match(site, [](const DebugPredicate&) { return true; });
        // Visit 3 with true: only id 11 (>=2) hits.
        const auto m3 = rules.match(site, [](const DebugPredicate&) { return true; });

        // Add rule 14 whose evaluator throws Diagnostic; error reported once then suppressed.
        const auto set14 = rules.set(14, 0, 4, "x > 0", "");
        DebugSite site4{};
        site4.pos = Position{4, 5, 0};
        site4.instruction = line4_inst;
        site4.line_entry = true;
        const auto e1 = rules.match(site4, [](const DebugPredicate&) -> bool {
            throw Diagnostic{Position{4, 5, 0}, "E_RUNTIME", "div by zero"};
        });
        const auto e2 = rules.match(site4, [](const DebugPredicate&) -> bool {
            throw Diagnostic{Position{4, 5, 0}, "E_RUNTIME", "div by zero"};
        });

        // Unknown instruction pointer on line 4 is skipped cleanly.
        DebugSite bad_site = site4;
        bad_site.instruction = line5_inst;
        const auto m_miss = rules.match(bad_site, [](const DebugPredicate&) { return true; });

        auto join_ids = [](const std::vector<int>& v) {
            std::string s;
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (i) s += ',';
                s += std::to_string(v[i]);
            }
            return s;
        };
        const std::string got =
            std::string(set14) + "|" +
            yes(m_non_entry.hits.empty()) + "|" +
            yes(m_false.hits.empty()) + "|" +
            join_ids(m1.hits) + "|" +
            join_ids(m2.hits) + "|" +
            join_ids(m3.hits) + "|" +
            join_ids(e1.errors) + "|" +
            yes(e2.errors.empty()) + "|" +
            yes(m_miss.hits.empty());
        table.check("bp/match-modes-and-diagnostic-once",
                    "match evaluates hit modes accurately and reports runtime predicate Diagnostics once per rule",
                    "|true|true|13|10,11,12|11|14|true|true", got);
    }

    // 7. erase() removes individual rules and deletes empty line buckets; unknown id is a no-op.
    {
        rules.erase(999);
        rules.erase(10);
        rules.erase(11);
        rules.erase(12);
        rules.erase(13);
        rules.erase(14);
        DebugSite site{};
        site.pos = Position{5, 5, 0};
        site.instruction = line5_inst;
        site.line_entry = true;
        const auto after = rules.match(site, [](const DebugPredicate&) { return true; });
        table.check("bp/erase", "erase removes rules and clears line entries cleanly", "true",
                    yes(after.hits.empty() && after.errors.empty()));
    }
}

namespace mock_ext_pool {

struct Item {
    std::int64_t job_id = 0;
    std::int32_t priority = 0;
    void* ctx = nullptr;
    bool cancelled = false;
};

struct State {
    std::mutex mu;
    std::int32_t next_handle = 1;
    std::int32_t active_handle = 0;
    std::int64_t next_job = 1;
    std::uint64_t claim_order = 0;
    std::int32_t create_fail_rc = 0;
    std::int32_t submit_fail_after = -1; // when >= 0, fails once count reaches threshold
    std::int32_t submit_fail_rc = SALUS_RT_ERR_PANIC;
    std::int32_t submit_calls = 0;
    std::int32_t override_queued = -1;
    std::int32_t destroy_fail_once_rc = 0;
    std::int32_t cancel_job_fail_rc = 0;
    int wait_calls = 0;
    int cancel_pending_calls = 0;
    std::deque<Item> queue;
    std::vector<Item> retired_for_late_run;

    void reset() {
        std::lock_guard<std::mutex> lock(mu);
        active_handle = 0;
        next_job = 1;
        claim_order = 0;
        create_fail_rc = 0;
        submit_fail_after = -1;
        submit_fail_rc = SALUS_RT_ERR_PANIC;
        submit_calls = 0;
        override_queued = -1;
        destroy_fail_once_rc = 0;
        cancel_job_fail_rc = 0;
        wait_calls = 0;
        cancel_pending_calls = 0;
        queue.clear();
        retired_for_late_run.clear();
    }
};

State& state() {
    static State s;
    return s;
}

const char* backend_name() { return "mock-ext"; }

std::int32_t create(std::int32_t) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.create_fail_rc != 0) return s.create_fail_rc;
    s.active_handle = s.next_handle++;
    return s.active_handle;
}

std::int32_t create_ordered(std::int32_t workers, const std::int32_t*, const std::int32_t*) {
    return create(workers);
}

std::int32_t submit_with_claim(std::int32_t handle, std::int32_t priority, void* ctx, std::int64_t* out_job_id) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (handle != s.active_handle) return SALUS_RT_ERR_NOT_FOUND;
    if (s.submit_fail_after >= 0 && s.submit_calls >= s.submit_fail_after) {
        return s.submit_fail_rc;
    }
    ++s.submit_calls;
    const std::int64_t jid = s.next_job++;
    s.queue.push_back(Item{jid, priority, ctx, false});
    if (out_job_id) *out_job_id = jid;
    return SALUS_RT_OK;
}

std::int32_t cancel_job(std::int32_t handle, std::int64_t job_id) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (handle != s.active_handle) return SALUS_RT_ERR_NOT_FOUND;
    if (s.cancel_job_fail_rc != 0) return s.cancel_job_fail_rc;
    for (auto it = s.queue.begin(); it != s.queue.end(); ++it) {
        if (it->job_id == job_id) {
            s.queue.erase(it);
            return SALUS_RT_OK;
        }
    }
    return SALUS_RT_ERR_NOT_FOUND;
}

std::int32_t cancel_pending(std::int32_t handle) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (handle != s.active_handle) return SALUS_RT_ERR_NOT_FOUND;
    ++s.cancel_pending_calls;
    for (const auto& item : s.queue) s.retired_for_late_run.push_back(item);
    s.queue.clear();
    return SALUS_RT_OK;
}

std::int32_t peak_active(std::int32_t handle) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    return handle == s.active_handle ? 2 : 0;
}

std::int64_t claims(std::int32_t handle) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    return handle == s.active_handle ? static_cast<std::int64_t>(s.claim_order) : 0;
}

std::int32_t queued_count(std::int32_t handle) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (handle != s.active_handle) return 0;
    return s.override_queued >= 0 ? s.override_queued : static_cast<std::int32_t>(s.queue.size());
}

std::int32_t destroy(std::int32_t handle) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (handle != s.active_handle) return SALUS_RT_ERR_NOT_FOUND;
    if (s.destroy_fail_once_rc != 0) {
        const std::int32_t rc = s.destroy_fail_once_rc;
        s.destroy_fail_once_rc = 0;
        return rc;
    }
    s.queue.clear();
    s.active_handle = 0;
    return SALUS_RT_OK;
}

std::int32_t wait(std::int32_t handle, std::int64_t, std::int32_t* out_result) {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (handle != s.active_handle) return SALUS_RT_ERR_NOT_FOUND;
    ++s.wait_calls;
    if (out_result) *out_result = 0;
    return SALUS_RT_OK;
}

bool pump_one(std::uint32_t worker = 0) {
    Item item{};
    std::uint64_t order = 0;
    {
        auto& s = state();
        std::lock_guard<std::mutex> lock(s.mu);
        if (s.queue.empty()) return false;
        item = s.queue.front();
        s.queue.pop_front();
        order = ++s.claim_order;
    }
    (void)salus::coop::CpuJobPool::external_trampoline(item.ctx, worker, order);
    return true;
}

void pump_retired_late(std::uint32_t worker = 0) {
    std::vector<Item> late;
    {
        auto& s = state();
        std::lock_guard<std::mutex> lock(s.mu);
        late.swap(s.retired_for_late_run);
    }
    for (const auto& item : late) {
        (void)salus::coop::CpuJobPool::external_trampoline(item.ctx, worker, 999);
    }
}

const salus::coop::CpuJobPool::ExternalPoolOps kOps{
    backend_name, create, create_ordered, submit_with_claim, cancel_job,
    cancel_pending, peak_active, claims, queued_count, destroy, wait,
};

struct Guard {
    Guard() {
        state().reset();
        salus::coop::CpuJobPool::set_external_backend(&kOps);
    }
    ~Guard() {
        salus::coop::CpuJobPool::set_external_backend(nullptr);
        state().reset();
    }
};

} // namespace mock_ext_pool

void test_cpu_job_pool() {
    using salus::JobPriority;
    using salus::WorkerPriorities;
    using salus::coop::CpuJobPool;
    Table table("cpu_job_pool", "compiler/prototype/runtime/cpu_job_pool.cpp");

    auto catch_kind = [](auto&& fn) -> std::string {
        try {
            fn();
            return "ok";
        } catch (const std::invalid_argument&) {
            return "invalid_argument";
        } catch (const std::length_error&) {
            return "length_error";
        } catch (const std::out_of_range&) {
            return "out_of_range";
        } catch (const std::future_error&) {
            return "future_error";
        } catch (const std::logic_error&) {
            return "logic_error";
        } catch (const std::system_error&) {
            return "system_error";
        } catch (const std::runtime_error&) {
            return "runtime_error";
        }
    };

    // 1. Standalone constructor validation & unprioritized ring pool.
    {
        const std::string c0 = catch_kind([] { CpuJobPool p(0); });
        const std::string c65 = catch_kind([] { CpuJobPool p(65); });
        const std::string cmis = catch_kind([] { CpuJobPool p(2, {{JobPriority::High}}); });
        const std::string cemp = catch_kind([] { CpuJobPool p(1, {{}}); });
        const std::string cdup = catch_kind([] { CpuJobPool p(1, {{JobPriority::High, JobPriority::High}}); });

        CpuJobPool pool(1);
        const bool outside_worker = CpuJobPool::is_current_thread_worker();
        const bool outside_own = pool.is_current_thread_own_worker();
        const std::string null_body = catch_kind([&] { (void)pool.submit({}); });
        const std::string wrong_batch = catch_kind([&] { (void)pool.submit_prioritized(0, {}); });

        std::mutex mu;
        std::condition_variable cv;
        bool in_job = false;
        bool release = false;
        bool inside_worker = false;
        bool inside_own = false;
        bool self_shutdown = true;

        auto f1 = pool.submit([&] {
            inside_worker = CpuJobPool::is_current_thread_worker();
            inside_own = pool.is_current_thread_own_worker();
            self_shutdown = pool.try_shut_down();
            std::unique_lock<std::mutex> lk(mu);
            in_job = true;
            cv.notify_all();
            cv.wait(lk, [&] { return release; });
            return 11;
        });
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [&] { return in_job; });
        }
        auto f2 = pool.submit([] { return 22; });
        const std::size_t q1 = pool.queued_count();
        const std::string full_err = catch_kind([&] { (void)pool.submit([] { return 33; }); });
        {
            std::lock_guard<std::mutex> lk(mu);
            release = true;
        }
        cv.notify_all();
        const int r1 = f1.get();
        const int r2 = f2.get();
        const unsigned peak = pool.peak_active();

        // Throwing job propagates exception through future.
        auto f_throw = pool.submit([]() -> int { throw std::runtime_error("boom"); });
        const std::string ex_kind = catch_kind([&] { (void)f_throw.get(); });

        pool.cancel_pending();
        const std::string closed_err = catch_kind([&] { (void)pool.submit([] { return 1; }); });
        const bool shut_ok = pool.try_shut_down();

        const std::string got = c0 + "|" + c65 + "|" + cmis + "|" + cemp + "|" + cdup + "|" +
                                yes(!outside_worker && !outside_own && inside_worker && inside_own && !self_shutdown) +
                                "|" + null_body + "|" + wrong_batch + "|" + std::to_string(q1) + "|" + full_err +
                                "|" + std::to_string(r1 + r2) + "|" + yes(peak >= 1) + "|" + ex_kind + "|" +
                                closed_err + "|" + yes(shut_ok);
        table.check("pool/standalone-ring",
                    "standalone ring CpuJobPool validates args, enforces capacity, propagates errors, and shuts down",
                    "invalid_argument|invalid_argument|invalid_argument|invalid_argument|invalid_argument|true|"
                    "invalid_argument|logic_error|1|length_error|33|true|runtime_error|logic_error|true",
                    got);
    }

    // 2. Standalone prioritized pool: yield_for_awaited, cancel_queued, cancel_queued_if_pending, cancel_pending.
    {
        CpuJobPool pool(1, {{JobPriority::High, JobPriority::Normal, JobPriority::Low}}, false);
        const std::string bad_sub = catch_kind([&] { (void)pool.submit([] { return 0; }); });
        const std::string bad_yield = catch_kind([&] { pool.yield_for_awaited(5); });
        const std::string bad_job = catch_kind([&] {
            std::vector<CpuJobPool::Job> js;
            js.push_back(CpuJobPool::Job{1, JobPriority::High, {}});
            (void)pool.submit_prioritized(0, std::move(js));
        });

        std::mutex mu;
        std::condition_variable cv;
        bool step1_entered = false;
        bool allow_yield = false;
        std::vector<int> trace;
        std::uint64_t order_first = 0, order_second = 0;
        int runs = 0;

        std::vector<CpuJobPool::Job> first_batch;
        first_batch.push_back(CpuJobPool::Job{10, JobPriority::Low, [&](CpuJobPool::Claim c) {
            ++runs;
            if (runs == 1) {
                order_first = c.order;
                {
                    std::unique_lock<std::mutex> lk(mu);
                    step1_entered = true;
                    cv.notify_all();
                    cv.wait(lk, [&] { return allow_yield; });
                }
                CpuJobPool::yield_current_worker_for_awaited(c.worker);
            }
            order_second = c.order;
            trace.push_back(10);
            return 100;
        }});
        auto f_low = pool.submit_prioritized(0, std::move(first_batch));
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [&] { return step1_entered; });
        }

        // Queue awaited job 20 + cancellable jobs 30 (cancel_queued_if_pending), 40 (cancel_queued), 0 (zero-id).
        std::vector<CpuJobPool::Job> second_batch;
        second_batch.push_back(CpuJobPool::Job{20, JobPriority::High, [&](CpuJobPool::Claim) {
            trace.push_back(20);
            return 200;
        }});
        second_batch.push_back(CpuJobPool::Job{30, JobPriority::Low, [](CpuJobPool::Claim) { return 300; }});
        second_batch.push_back(CpuJobPool::Job{40, JobPriority::Low, [](CpuJobPool::Claim) { return 400; }});
        second_batch.push_back(CpuJobPool::Job{0, JobPriority::Low, [](CpuJobPool::Claim) { return 0; }});
        auto f2 = pool.submit_prioritized(20, std::move(second_batch));

        const bool cancelled_30 = pool.cancel_queued_if_pending(30);
        const bool cancelled_missing = pool.cancel_queued_if_pending(999);
        pool.cancel_queued(40);
        pool.cancel_queued(0);
        {
            std::lock_guard<std::mutex> lk(mu);
            allow_yield = true;
        }
        cv.notify_all();

        const int v_aw = f2[0].get();
        const int v_low = f_low[0].get();
        const std::string c30_ex = catch_kind([&] { (void)f2[1].get(); });
        const std::string c40_ex = catch_kind([&] { (void)f2[2].get(); });
        const std::string c0_ex = catch_kind([&] { (void)f2[3].get(); });

        pool.cancel_pending();
        const std::string after_close = catch_kind([&] { (void)pool.submit_prioritized(0, {}); });
        const bool order_preserved = (order_first > 0 && order_first == order_second);
        const bool trace_ok = (trace.size() == 2 && trace[0] == 20 && trace[1] == 10);

        const std::string got = bad_sub + "|" + bad_yield + "|" + bad_job + "|" +
                                yes(cancelled_30 && !cancelled_missing) + "|" +
                                std::to_string(v_aw + v_low) + "|" +
                                yes(order_preserved && trace_ok && pool.claims() >= 2) + "|" +
                                c30_ex + "|" + c40_ex + "|" + c0_ex + "|" + after_close;
        table.check("pool/standalone-prioritized-yield-cancel",
                    "prioritized pool yields for awaited job, preserves claim order, and cancels queued items",
                    "logic_error|out_of_range|invalid_argument|true|300|true|future_error|future_error|future_error|logic_error",
                    got);
    }

    // 3. Standalone aging pool + worker-thread pool destruction detached reaper.
    {
        CpuJobPool aging_pool(1, {{JobPriority::High, JobPriority::Normal, JobPriority::Low}}, true);
        std::mutex mu;
        std::condition_variable cv;
        bool gate_hit = false, gate_open = false;
        std::vector<CpuJobPool::Job> b0;
        b0.push_back(CpuJobPool::Job{1, JobPriority::High, [&](CpuJobPool::Claim) {
            std::unique_lock<std::mutex> lk(mu);
            gate_hit = true;
            cv.notify_all();
            cv.wait(lk, [&] { return gate_open; });
            return 1;
        }});
        auto f0 = aging_pool.submit_prioritized(0, std::move(b0));
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [&] { return gate_hit; });
        }
        std::vector<CpuJobPool::Job> b1;
        b1.push_back(CpuJobPool::Job{100, JobPriority::Low, [](CpuJobPool::Claim) { return 7; }});
        for (int i = 0; i < 10; ++i) {
            b1.push_back(CpuJobPool::Job{static_cast<std::uint64_t>(200 + i), JobPriority::High,
                                         [](CpuJobPool::Claim) { return 1; }});
        }
        auto f1 = aging_pool.submit_prioritized(0, std::move(b1));
        {
            std::lock_guard<std::mutex> lk(mu);
            gate_open = true;
        }
        cv.notify_all();
        int sum = f0[0].get();
        for (auto& f : f1) sum += f.get();

        // Worker-thread destruction triggers detached reaper safely.
        auto holder = std::make_shared<std::unique_ptr<CpuJobPool>>();
        *holder = std::make_unique<CpuJobPool>(1);
        auto freap = (*holder)->submit([holder]() mutable {
            holder->reset();
            return 55;
        });
        const int rv = freap.get();
        table.check("pool/standalone-aging-and-reaper",
                    "aging pool completes low+high workload and worker-thread destructor detaches reaper cleanly",
                    "18|55", std::to_string(sum) + "|" + std::to_string(rv));
    }

    // 4. ExternalPoolOps: create failure, unprioritized submit/errors/reap/cancel_pending/retired trampoline.
    {
        mock_ext_pool::Guard guard;
        mock_ext_pool::state().create_fail_rc = -1;
        const std::string create_err = catch_kind([] { CpuJobPool p(1); });
        mock_ext_pool::state().create_fail_rc = 0;

        CpuJobPool pool(2);
        auto f1 = pool.submit([] { return 42; });
        auto f2 = pool.submit([]() -> int { throw std::runtime_error("ext-boom"); });
        const std::string qfull = catch_kind([&] { (void)pool.submit([] { return 0; }); });
        const unsigned peak = pool.peak_active();
        const std::size_t qcnt = pool.queued_count();

        mock_ext_pool::pump_one(0);
        mock_ext_pool::pump_one(1);
        const int v1 = f1.get();
        const std::string v2_ex = catch_kind([&] { (void)f2.get(); });

        // Next submit triggers reap_external_completed() -> calls mock wait().
        mock_ext_pool::state().submit_fail_after = 2;
        mock_ext_pool::state().submit_fail_rc = SALUS_RT_ERR_FULL;
        const std::string rc_full = catch_kind([&] { (void)pool.submit([] { return 1; }); });
        mock_ext_pool::state().submit_fail_rc = SALUS_RT_ERR_CLOSED;
        const std::string rc_closed = catch_kind([&] { (void)pool.submit([] { return 1; }); });
        mock_ext_pool::state().submit_fail_rc = SALUS_RT_ERR_PANIC;
        const std::string rc_panic = catch_kind([&] { (void)pool.submit([] { return 1; }); });
        mock_ext_pool::state().submit_fail_after = -1;

        auto f3 = pool.submit([] { return 99; });
        pool.cancel_pending();
        const std::size_t retired_before = pool.external_retired_count();
        mock_ext_pool::pump_retired_late(0); // hits ext_retired_ skip path in external_trampoline
        const std::size_t retired_after = pool.external_retired_count();
        const std::string f3_ex = catch_kind([&] { (void)f3.get(); });
        const std::int32_t null_tramp = CpuJobPool::external_trampoline(nullptr, 0, 1);
        const int waits = mock_ext_pool::state().wait_calls;
        const std::uint64_t cls = pool.claims();

        const std::string got = create_err + "|" + qfull + "|" + std::to_string(peak) + "|" + std::to_string(qcnt) +
                                "|" + std::to_string(v1) + "|" + v2_ex + "|" + rc_full + "|" + rc_closed + "|" +
                                rc_panic + "|" + std::to_string(retired_before) + "|" + std::to_string(retired_after) +
                                "|" + f3_ex + "|" + std::to_string(null_tramp) + "|" + yes(waits >= 2 && cls >= 2);
        table.check("pool/ext-unprioritized-and-retired",
                    "external unprioritized pool handles submit, error codes, reaping, cancel_pending, and retired trampoline",
                    "system_error|length_error|2|2|42|runtime_error|length_error|logic_error|runtime_error|1|0|future_error|0|true",
                    got);
    }

    // 5. ExternalPoolOps: prioritized batch rollback on mid-batch failure + queue full.
    {
        mock_ext_pool::Guard guard;
        CpuJobPool pool(1, {{JobPriority::High, JobPriority::Normal, JobPriority::Low}}, false);

        mock_ext_pool::state().override_queued = 4096;
        const std::string full_batch = catch_kind([&] {
            std::vector<CpuJobPool::Job> js;
            js.push_back(CpuJobPool::Job{1, JobPriority::High, [](CpuJobPool::Claim) { return 1; }});
            (void)pool.submit_prioritized(0, std::move(js));
        });
        mock_ext_pool::state().override_queued = -1;

        // Fail on the 2nd job in a 3-job batch -> rolls back job 1 via cancel_job.
        mock_ext_pool::state().submit_fail_after = 1;
        mock_ext_pool::state().submit_fail_rc = SALUS_RT_ERR_PANIC;
        const std::string rollback_err = catch_kind([&] {
            std::vector<CpuJobPool::Job> js;
            js.push_back(CpuJobPool::Job{0, JobPriority::High, [](CpuJobPool::Claim) { return 1; }});
            js.push_back(CpuJobPool::Job{2, JobPriority::Normal, [](CpuJobPool::Claim) { return 2; }});
            js.push_back(CpuJobPool::Job{3, JobPriority::Low, [](CpuJobPool::Claim) { return 3; }});
            (void)pool.submit_prioritized(0, std::move(js));
        });
        mock_ext_pool::state().submit_fail_after = -1;
        const std::size_t ret_after_rb = pool.external_retired_count();

        table.check("pool/ext-prioritized-rollback-and-full",
                    "external prioritized pool rejects full queue and rolls back partial batch cleanly",
                    "length_error|runtime_error|0",
                    full_batch + "|" + rollback_err + "|" + std::to_string(ret_after_rb));
    }

    // 6. ExternalPoolOps: yield -> ext_deferred_, promote_deferred_awaited_locked, flush_external_deferred.
    {
        mock_ext_pool::Guard guard;
        CpuJobPool pool(1, {{JobPriority::High, JobPriority::Normal, JobPriority::Low}}, false);

        int j1_runs = 0, j2_runs = 0;
        std::vector<CpuJobPool::Job> b1;
        b1.push_back(CpuJobPool::Job{10, JobPriority::Low, [&](CpuJobPool::Claim c) {
            if (++j1_runs == 1) pool.yield_for_awaited(c.worker);
            return 10;
        }});
        b1.push_back(CpuJobPool::Job{11, JobPriority::Low, [&](CpuJobPool::Claim c) {
            if (++j2_runs == 1) pool.yield_for_awaited(c.worker);
            return 11;
        }});
        b1.push_back(CpuJobPool::Job{20, JobPriority::High, [](CpuJobPool::Claim) { return 20; }});
        auto f = pool.submit_prioritized(20, std::move(b1));

        // Pump 10 and 11 first: both yield because awaited=20 is still queued -> pushed to ext_deferred_.
        mock_ext_pool::pump_one(0);
        mock_ext_pool::pump_one(0);
        const std::size_t q_with_deferred = pool.queued_count(); // 1 in ext queue (20) + 2 deferred (10, 11) = 3

        // Submit empty batch changing awaited to 10 -> promotes 10 from ext_deferred_ to ext queue!
        (void)pool.submit_prioritized(10, {});
        // Pump 20 (still in ext queue) then 10 (promoted) -> finishing 10 flushes 11 from ext_deferred_!
        mock_ext_pool::pump_one(0);
        mock_ext_pool::pump_one(0);
        mock_ext_pool::pump_one(0);

        const int total = f[0].get() + f[1].get() + f[2].get();
        table.check("pool/ext-yield-defer-promote-flush",
                    "external yield defers non-awaited jobs, promotes new awaited job, and flushes remaining deferred jobs",
                    "3|41", std::to_string(q_with_deferred) + "|" + std::to_string(total));
    }

    // 7. ExternalPoolOps: cancel_queued / cancel_queued_if_pending on deferred & inflight + chunked cancel_pending.
    {
        mock_ext_pool::Guard guard;
        CpuJobPool pool(1, {{JobPriority::High, JobPriority::Normal, JobPriority::Low}}, false);

        std::vector<CpuJobPool::Job> b1;
        b1.push_back(CpuJobPool::Job{50, JobPriority::Low, [&](CpuJobPool::Claim c) {
            pool.yield_for_awaited(c.worker);
            return 50;
        }});
        b1.push_back(CpuJobPool::Job{51, JobPriority::Low, [&](CpuJobPool::Claim c) {
            pool.yield_for_awaited(c.worker);
            return 51;
        }});
        b1.push_back(CpuJobPool::Job{52, JobPriority::High, [](CpuJobPool::Claim) { return 52; }});
        b1.push_back(CpuJobPool::Job{53, JobPriority::Normal, [](CpuJobPool::Claim) { return 53; }});
        b1.push_back(CpuJobPool::Job{54, JobPriority::Normal, [](CpuJobPool::Claim) { return 54; }});
        auto f = pool.submit_prioritized(52, std::move(b1));

        // Pump 50 and 51 -> both go into ext_deferred_.
        mock_ext_pool::pump_one(0);
        mock_ext_pool::pump_one(0);

        // Cancel 50 (deferred) via cancel_queued_if_pending, 51 (deferred) via cancel_queued,
        // 53 (inflight) via cancel_queued_if_pending, 54 (inflight) via cancel_queued,
        // and 52 (awaited inflight) via cancel_queued_if_pending.
        const bool c50 = pool.cancel_queued_if_pending(50);
        pool.cancel_queued(51);
        const bool c53 = pool.cancel_queued_if_pending(53);
        pool.cancel_queued(54);
        const bool c52 = pool.cancel_queued_if_pending(52);
        const bool c_miss = pool.cancel_queued_if_pending(999);

        const std::string ex50 = catch_kind([&] { (void)f[0].get(); });
        const std::string ex51 = catch_kind([&] { (void)f[1].get(); });
        const std::string ex52 = catch_kind([&] { (void)f[2].get(); });
        const std::string ex53 = catch_kind([&] { (void)f[3].get(); });
        const std::string ex54 = catch_kind([&] { (void)f[4].get(); });

        // Submit 35 jobs (>32 chunk size) and cancel_pending() to cover multi-chunk drain.
        std::vector<CpuJobPool::Job> big;
        for (int i = 0; i < 35; ++i) {
            big.push_back(CpuJobPool::Job{static_cast<std::uint64_t>(i == 0 ? 0 : 100 + i),
                                          JobPriority::Normal, [](CpuJobPool::Claim) { return 1; }});
        }
        auto fbig = pool.submit_prioritized(0, std::move(big));
        pool.cancel_pending();
        const std::string ex_big = catch_kind([&] { (void)fbig[0].get(); });

        const std::string got = yes(c50 && c53 && c52 && !c_miss) + "|" + ex50 + "|" + ex51 + "|" +
                                ex52 + "|" + ex53 + "|" + ex54 + "|" + ex_big;
        table.check("pool/ext-cancel-deferred-inflight-pending",
                    "external cancel_queued/if_pending handles deferred and inflight items and chunked cancel_pending",
                    "true|future_error|future_error|future_error|future_error|future_error|future_error", got);
    }

    // 8. ExternalPoolOps: direct re-submit on yield (same awaited id), drop_yielded on resubmit fail, destroy retry.
    {
        mock_ext_pool::Guard guard;
        CpuJobPool pool(1, {{JobPriority::High, JobPriority::Normal, JobPriority::Low}}, false);

        int run_count = 0;
        std::vector<CpuJobPool::Job> b;
        // Two jobs sharing user_id=77 with awaited=77: first runs, sees awaited_workers_!=0 (because 2nd is queued)
        // AND self->user_id == pool->awaited_ -> enters direct re-submit else-branch on yield!
        b.push_back(CpuJobPool::Job{77, JobPriority::High, [&](CpuJobPool::Claim c) {
            ++run_count;
            if (run_count == 1) {
                // Re-set awaited_workers_ via empty submit_prioritized(77) since 2nd id=77 is still queued.
                (void)pool.submit_prioritized(77, {});
                pool.yield_for_awaited(c.worker);
            }
            return 77;
        }});
        b.push_back(CpuJobPool::Job{77, JobPriority::High, [&](CpuJobPool::Claim c) {
            // Make re-submit fail to cover drop_yielded path.
            (void)pool.submit_prioritized(77, {});
            mock_ext_pool::state().submit_fail_after = 0;
            mock_ext_pool::state().submit_fail_rc = SALUS_RT_ERR_FULL;
            pool.yield_for_awaited(c.worker);
            return 78;
        }});
        auto f = pool.submit_prioritized(77, std::move(b));

        // Pump job 1 (yields & directly re-submits to back of queue).
        mock_ext_pool::pump_one(0);
        // Pump job 2 (yields & re-submit fails -> drop_yielded -> broken_promise).
        mock_ext_pool::pump_one(0);
        mock_ext_pool::state().submit_fail_after = -1;
        // Pump re-submitted job 1 (completes with 77).
        mock_ext_pool::pump_one(0);

        const int v0 = f[0].get();
        const std::string v1_ex = catch_kind([&] { (void)f[1].get(); });

        // Test destroy returning error once then succeeding on retry.
        mock_ext_pool::state().destroy_fail_once_rc = SALUS_RT_ERR_INVALID;
        const bool shut1 = pool.try_shut_down();
        const bool shut2 = pool.try_shut_down();
        const bool shut3 = pool.try_shut_down(); // already shutdown_done_

        table.check("pool/ext-resubmit-drop-and-destroy-retry",
                    "external direct yield re-submit, drop_yielded failure path, and destroy failure retry work cleanly",
                    "77|future_error|false|true|true",
                    std::to_string(v0) + "|" + v1_ex + "|" + yes(shut1) + "|" + yes(shut2) + "|" + yes(shut3));
    }

    // 9. ExternalPoolOps: compact_deferred_if_half_empty, running cancel_queued, >32 deferred drain/fail.
    {
        // Standalone running cancel_queued (job yields after cancel_queued marks job->cancelled = true)
        CpuJobPool sp(1, {{JobPriority::High, JobPriority::Low}}, false);
        std::mutex smu;
        std::condition_variable scv;
        bool s_in = false, s_go = false;
        std::vector<CpuJobPool::Job> sb;
        sb.push_back(CpuJobPool::Job{300, JobPriority::Low, [&](CpuJobPool::Claim c) {
            {
                std::unique_lock<std::mutex> lk(smu);
                s_in = true;
                scv.notify_all();
                scv.wait(lk, [&] { return s_go; });
            }
            sp.yield_for_awaited(c.worker);
            return 300;
        }});
        auto sf1 = sp.submit_prioritized(0, std::move(sb));
        {
            std::unique_lock<std::mutex> lk(smu);
            scv.wait(lk, [&] { return s_in; });
        }
        std::vector<CpuJobPool::Job> sb2;
        sb2.push_back(CpuJobPool::Job{301, JobPriority::High, [](CpuJobPool::Claim) { return 301; }});
        auto sf2 = sp.submit_prioritized(301, std::move(sb2));
        sp.cancel_queued(300); // marks running job 300 cancelled; upon yield it will be discarded!
        {
            std::lock_guard<std::mutex> lk(smu);
            s_go = true;
        }
        scv.notify_all();
        const int sv2 = sf2[0].get();
        const std::string sv1_ex = catch_kind([&] { (void)sf1[0].get(); });

        // ExternalPoolOps: 36 deferred jobs -> cancel first 33 from head (triggers compact_deferred_if_half_empty_locked)
        // + cancel running external job + flush > 32 failing deferred jobs (triggers drain_external_deferred_unlocked loop).
        mock_ext_pool::Guard guard;
        CpuJobPool ep(1, {{JobPriority::High, JobPriority::Normal, JobPriority::Low}}, false);
        std::vector<CpuJobPool::Job> eb;
        for (int i = 0; i < 36; ++i) {
            const std::uint64_t jid = (i == 0) ? 0u : static_cast<std::uint64_t>(400 + i);
            eb.push_back(CpuJobPool::Job{jid, JobPriority::Low, [&](CpuJobPool::Claim c) {
                ep.yield_for_awaited(c.worker);
                return 1;
            }});
        }
        eb.push_back(CpuJobPool::Job{900, JobPriority::High, [](CpuJobPool::Claim) { return 900; }});
        auto ef = ep.submit_prioritized(900, std::move(eb));
        for (int i = 0; i < 36; ++i) mock_ext_pool::pump_one(0); // all 36 go to ext_deferred_
        // Cancel first 33 from head (idx == ext_deferred_head_ -> hits compact_deferred_if_half_empty_locked at >=32!)
        bool c0 = ep.cancel_queued_if_pending(0);
        bool c_all = c0;
        for (int i = 1; i < 33; ++i) {
            c_all = c_all && ep.cancel_queued_if_pending(static_cast<std::uint64_t>(400 + i));
        }
        // Cancel awaited 900 -> flushes remaining 3 deferred jobs (433, 434, 435).
        mock_ext_pool::state().submit_fail_after = 0;
        mock_ext_pool::state().submit_fail_rc = SALUS_RT_ERR_FULL;
        const bool c900 = ep.cancel_queued_if_pending(900);
        mock_ext_pool::state().submit_fail_after = -1;
        const std::string ef35_ex = catch_kind([&] { (void)ef[35].get(); });

        // Also test >32 deferred failing flush chunking (drain_external_deferred_unlocked multi-iteration).
        std::vector<CpuJobPool::Job> eb2;
        for (int i = 0; i < 35; ++i) {
            eb2.push_back(CpuJobPool::Job{static_cast<std::uint64_t>(500 + i), JobPriority::Low,
                                          [&](CpuJobPool::Claim c) {
                                              ep.yield_for_awaited(c.worker);
                                              return 1;
                                          }});
        }
        eb2.push_back(CpuJobPool::Job{901, JobPriority::High, [](CpuJobPool::Claim) { return 901; }});
        auto ef2 = ep.submit_prioritized(901, std::move(eb2));
        for (int i = 0; i < 35; ++i) mock_ext_pool::pump_one(0);
        mock_ext_pool::state().submit_fail_after = 0;
        mock_ext_pool::state().submit_fail_rc = SALUS_RT_ERR_FULL;
        mock_ext_pool::pump_one(0); // runs 901 -> flushes 35 deferred failing jobs across 2 chunks (32 + 3)
        mock_ext_pool::state().submit_fail_after = -1;
        const int v901 = ef2[35].get();
        const std::string ef2_0_ex = catch_kind([&] { (void)ef2[0].get(); });

        // Running external job cancelled via cancel_queued before yielding -> hits drop_yielded cancelled branch.
        std::vector<CpuJobPool::Job> eb3;
        eb3.push_back(CpuJobPool::Job{600, JobPriority::Low, [&](CpuJobPool::Claim c) {
            ep.cancel_queued(600);
            ep.yield_for_awaited(c.worker);
            return 600;
        }});
        eb3.push_back(CpuJobPool::Job{601, JobPriority::High, [](CpuJobPool::Claim) { return 601; }});
        auto ef3 = ep.submit_prioritized(601, std::move(eb3));
        mock_ext_pool::pump_one(0); // runs 600 -> cancels self -> yields -> dropped
        mock_ext_pool::pump_one(0); // runs 601
        const std::string ef3_0_ex = catch_kind([&] { (void)ef3[0].get(); });
        const int v601 = ef3[1].get();

        table.check("pool/compact-running-cancel-and-chunk-drain",
                    "standalone running cancel, deferred compaction, multi-chunk failed flush, and running ext cancel",
                    "301|future_error|true|true|future_error|901|future_error|future_error|601",
                    std::to_string(sv2) + "|" + sv1_ex + "|" + yes(c_all) + "|" + yes(c900) + "|" + ef35_ex + "|" +
                    std::to_string(v901) + "|" + ef2_0_ex + "|" + ef3_0_ex + "|" + std::to_string(v601));
    }
}

} // namespace

int main() {
    test_format_number();
    test_float_bounds();
    test_i32();
    test_scalar_text();
    run_probes("text_functions", kTextFunctions);
    test_units();
    test_schedule_path();
    run_probes("fingerprint", kFingerprints);
    test_parsers();
    test_concrete_syntax();
    test_generated_programs();
    run_probes("editor_and_hits", kEditorFunctions);
    run_probes("syntax_helpers", kSyntaxFunctions);
    test_ownership();
    test_owned_cell();
    test_shared_cell();
    test_move_closure();
    test_unsigned_scalars();
    test_block_constants();
    test_i64_widening();
    test_checked_results();
    test_mir_guards();
    test_mir_input();
    test_mir_projections();
    test_array_write();
    test_decimal_f32();
    test_derive_clone();
    test_intrusive_arc_and_iterative_array_release();
    test_test_only_and_type_aliases();
    test_stage4_features();
    test_type_expr_ast();
    test_type_id_core();
    test_struct_meta_and_spec_cache();
    test_local_int_float_inference();
    test_mir_verify();
    test_mir_breakpoints();
    test_cpu_job_pool();
    std::cout << (g_failures ? "FAILED\n" : "OK\n");
    return g_failures ? 1 : 0;
}
