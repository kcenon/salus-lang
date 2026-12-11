// 파서가 만든 Program을 정적으로 검사하고 실행한다.
//
// 설계 개요
// ---------------
// * `Checker`는 모든 정적 규칙(이름, 인수 개수, 타입, 단위, 프레임
//   및 PHI 보호)을 수행하고 `Analysis`를 만든다. 이는 함수 시그니처와
//   각 `Expr*`를 해석된 타입 및 호출/메서드/캐스트 정보에 대응시키는
//   부가 테이블로 이루어진다.
// * `Interpreter`는 그 부가 테이블만 사용해 프로그램을 평가한다. 타입을
//   다시 계산하지 않으므로 검사와 평가가 어긋날 수 없다.
// * `execute`는 실행할 바로 그 프로그램에 대해 항상 검사기를 먼저 실행하므로,
//   정적으로 잘못된 프로그램은 아무 출력도 내지 않는다.
//
// 진단에는 소스 줄, 문자열 리터럴 내용 또는 보호된 데이터의 값이 절대 포함되지 않는다.
// 타입, 단위, 프레임 및 식별자만 언급한다.

#include "analysis.hpp"
#include "arc_storage.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "modules.hpp"
#include "native_text.hpp"
#include "ownership.hpp"
#include "pattern_coverage.hpp"
#include "repl.hpp"
#include "scalar_io.hpp"
#include "scheduler.hpp"
#include "spatial.hpp"
#include "syntax.hpp"
#include "units.hpp"
#include "vector_retain.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus {
namespace {

using namespace detail;

// ---------------------------------------------------------------------------
// 작은 보조 함수
// ---------------------------------------------------------------------------

thread_local std::function<void()>* ast_panic_notifier = nullptr;

bool is_dev_module_name(std::string_view mod) {
    if (mod.empty()) return false;
    std::size_t start = 0;
    while (start <= mod.size()) {
        const std::size_t dot = mod.find('.', start);
        const std::string_view seg = dot == std::string_view::npos ? mod.substr(start) : mod.substr(start, dot - start);
        if (seg == "dev" || seg == "test" || seg == "tests" || seg == "exp") return true;
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    return false;
}

[[noreturn]] void fail(Position pos, const char* code, std::string message) {
    if (std::string_view(code) == "E_RUNTIME" && ast_panic_notifier && *ast_panic_notifier) {
        auto notifier = std::move(*ast_panic_notifier);
        *ast_panic_notifier = {};
        notifier();
    }
    throw Diagnostic{pos, code, std::move(message)};
}

bool ascii_digit(char ch) { return ch >= '0' && ch <= '9'; }

void validate_loinc(std::string_view code, Position pos) {
    if (code.size() < 3 || code[code.size() - 2] != '-' || !ascii_digit(code.back()) ||
        !std::ranges::all_of(code.substr(0, code.size() - 2), ascii_digit))
        fail(pos, "E_TYPE", "a LOINC literal needs ASCII digits, a hyphen and one check digit");
    // Regenstrief Mod 10 doubles every other body digit, starting from the right.
    int remainder = code.back() - '0';
    bool double_digit = true;
    const auto body = code.substr(0, code.size() - 2);
    for (auto it = body.rbegin(); it != body.rend(); ++it) {
        int digit = *it - '0';
        if (double_digit) {
            digit *= 2;
            if (digit > 9) digit -= 9;
        }
        remainder = (remainder + digit) % 10;
        double_digit = !double_digit;
    }
    if (remainder != 0)
        fail(pos, "E_TYPE", "a LOINC literal has an invalid Mod 10 check digit");
}

void validate_snomed(std::string_view code, Position pos) {
    if (code.size() < 6 || code.size() > 18 || !std::ranges::all_of(code, ascii_digit))
        fail(pos, "E_TYPE", "a SNOMED CT identifier needs 6 to 18 ASCII digits");
    if (code.front() == '0')
        fail(pos, "E_TYPE", "a SNOMED CT identifier cannot start with zero");
    const auto partition = code.substr(code.size() - 3, 2);
    if (partition != "00" && partition != "10")
        fail(pos, "E_TYPE", "snomed! needs a concept SCTID (partition 00 or 10)");
    // A long SCTID has an item identifier before the seven-digit namespace.
    if (partition == "10" && code.size() < 11)
        fail(pos, "E_TYPE", "an extension concept SCTID needs an item and a seven-digit namespace");

    // Verhoeff validation in SNOMED CT Release File Specification §6.4.2.
    static constexpr int multiply[10][10] = {
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9},
        {1, 2, 3, 4, 0, 6, 7, 8, 9, 5},
        {2, 3, 4, 0, 1, 7, 8, 9, 5, 6},
        {3, 4, 0, 1, 2, 8, 9, 5, 6, 7},
        {4, 0, 1, 2, 3, 9, 5, 6, 7, 8},
        {5, 9, 8, 7, 6, 0, 4, 3, 2, 1},
        {6, 5, 9, 8, 7, 1, 0, 4, 3, 2},
        {7, 6, 5, 9, 8, 2, 1, 0, 4, 3},
        {8, 7, 6, 5, 9, 3, 2, 1, 0, 4},
        {9, 8, 7, 6, 5, 4, 3, 2, 1, 0},
    };
    static constexpr auto permutations = [] {
        constexpr std::array step{1, 5, 7, 6, 2, 8, 3, 0, 9, 4};
        std::array<std::array<int, 10>, 8> rows{};
        rows[0] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
        for (std::size_t i = 1; i < rows.size(); ++i)
            for (std::size_t j = 0; j < step.size(); ++j)
                rows[i][j] = rows[i - 1][step[j]];
        return rows;
    }();
    int check = 0;
    std::size_t offset = 0;
    for (auto digit = code.rbegin(); digit != code.rend(); ++digit, ++offset)
        check = multiply[check][permutations[offset % permutations.size()][*digit - '0']];
    if (check != 0)
        fail(pos, "E_TYPE", "a SNOMED CT identifier has an invalid Verhoeff check digit");
}

std::optional<Kind> kcd_edition(std::string_view edition) {
    if (edition == "8") return Kind::Kcd8Code;
    if (edition == "9") return Kind::Kcd9Code;
    return std::nullopt;
}

void validate_kcd(std::string_view code, Position pos) {
    // Dot-separated 3- to 6-character categories in the KCD-8/9 classification.
    const auto size = code.size();
    if (size < 3 || size > 7 || code[0] < 'A' || code[0] > 'Z' ||
        !ascii_digit(code[1]) || !ascii_digit(code[2]) ||
        (size != 3 && (size < 5 || code[3] != '.' || !std::ranges::all_of(code.substr(4), ascii_digit))))
        fail(pos, "E_TYPE", "a KCD literal needs an ASCII capital letter and two digits, optionally a dot and one to three digits");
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

// 경로, 연산자 또는 타입 표기에서 의미 없는 공백을 제거한다.
// 두 단어 문자 사이의 공백은 실제 경계이므로 공백 하나로 유지하며,
// 따라서 `Point3<L ps>`가 `Point3<Lps>`로 합쳐지는 일은 없다.
// 단위 텍스트는 절대 압축하지 않으며, 그대로 parse_unit에 전달한다.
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

// "Base<A,B>rest" 또는 "Base::<A,B>rest"를 구성 요소로 나눈다.
// 표기에 제네릭 인자 목록이 없으면 false를 반환한다.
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
// 타입
// ---------------------------------------------------------------------------

constexpr int max_array_rank = 256;
constexpr const char* atomic_name = "AtomicI32";

Type struct_type(const StructInfo& structure) {
    Type t;
    t.kind = structure.decl->range_type ? Kind::RangeValue : Kind::Struct;
    t.structure = &structure;
    return t;
}

bool is_enum(const Type& type) {
    return type.kind == Kind::Struct && type.structure->decl->variants.has_value();
}

bool is_arc(const Type& type) {
    return type.kind == Kind::Struct && type.structure->arc;
}

const Type& arc_receiver_type(const Type& receiver) {
    const Type* type = &receiver;
    while (is_arc(*type)) type = &type->structure->fields.front();
    return *type;
}

const Type& leaf_type(const Type& type) {
    const Type* t = &type;
    while (t->kind == Kind::Array) t = t->element.get();
    return *t;
}

bool is_live_handle(Kind kind) {
    return kind == Kind::Bytes || kind == Kind::TcpListener || kind == Kind::TcpStream || kind == Kind::Terminal || kind == Kind::StrMap;
}

std::optional<Kind> live_handle_type(std::string_view name) {
    if (name == "Bytes") return Kind::Bytes;
    if (name == "TcpListener") return Kind::TcpListener;
    if (name == "TcpStream") return Kind::TcpStream;
    if (name == "Terminal") return Kind::Terminal;
    if (name == "StrMap") return Kind::StrMap;
    return std::nullopt;
}

bool is_owned(const Type& type) {
    const auto& leaf = leaf_type(type);
    if (leaf.kind == Kind::Phi && leaf.element) return is_owned(*leaf.element);
    return leaf.owned_text || leaf.kind == Kind::Struct || leaf.kind == Kind::Cell || leaf.kind == Kind::Closure ||
        is_live_handle(leaf.kind);
}

Type phi_type(Type inner) {
    Type t;
    t.kind = Kind::Phi;
    if (inner.kind != Kind::Text || inner.owned_text || inner.text_view)
        t.element = std::make_shared<const Type>(std::move(inner));
    return t;
}

Type phi_inner(const Type& phi) {
    if (phi.element) return *phi.element;
    Type s;
    s.kind = Kind::Text;
    return s;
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

Type owned_string_type() {
    Type type = simple_type(Kind::Text);
    type.owned_text = true;
    return type;
}

Type string_view_type() {
    Type type = simple_type(Kind::Text);
    type.text_view = true;
    return type;
}

// 분기마다 결과가 다른 소유자를 빌릴 수 있다. 뒤의 수명 검사는 가능한 출처를 모두 본다.
void merge_text_loans(std::vector<TextLoan>& into, const std::vector<TextLoan>& from) {
    for (const TextLoan& loan : from)
        if (std::ranges::find(into, loan) == into.end()) into.push_back(loan);
}

Type point_type(Frame frame) {
    Type t;
    t.kind = Kind::Point;
    t.frame = std::move(frame);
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

bool is_unsigned_integer(Kind kind) {
    return kind == Kind::UInt8 || kind == Kind::UInt16 || kind == Kind::UInt32;
}

bool ordered_scalar(Kind kind) {
    return kind == Kind::Int32 || kind == Kind::Int64 || kind == Kind::Number || kind == Kind::Float32 || is_unsigned_integer(kind);
}

bool equatable(const Type& type) {
    const Type* payload = &type;
    while (is_option(*payload)) payload = &option_payload(*payload->structure);
    return ordered_scalar(payload->kind) || payload->kind == Kind::Bool ||
        payload->kind == Kind::Text || is_terminology_code(payload->kind) || payload->kind == Kind::JobPriority || payload->kind == Kind::RangeValue;
}

bool widens_to_i64(Kind kind) {
    return kind == Kind::Int32 || kind == Kind::Int64 || is_unsigned_integer(kind);
}

bool is_i32_quantity(const Type& type) {
    return type.kind == Kind::Int32 && type.quantity;
}

bool is_i64_quantity(const Type& type) {
    return type.kind == Kind::Int64 && type.quantity;
}

const Type& duration_type() {
    static const Type type = [] {
        Type result = number_type(parse_unit("ns", Position{}), true);
        result.kind = Kind::Int64;
        return result;
    }();
    return type;
}

const Type* literal_context(const Type& t) {
    return t.kind == Kind::Array || t.kind == Kind::Int64 || t.kind == Kind::Float32 ||
        is_unsigned_integer(t.kind) || is_i32_quantity(t) ||
        (t.kind == Kind::Text && t.owned_text) || is_checked_result(t) || is_option(t) || is_arc(t) ||
        t.kind == Kind::Phi || (t.kind == Kind::Struct && t.structure->tuple) ? &t : nullptr;
}

bool same_type(const Type& a, const Type& b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case Kind::Number:
        return a.unit == b.unit;
    case Kind::Int32: case Kind::Int64: case Kind::Float32:
        return a.quantity == b.quantity && a.unit == b.unit;
    case Kind::Point:
        return a.frame == b.frame;
    case Kind::Affine:
        return a.frame == b.frame && a.target == b.target;
    case Kind::Array:
        return a.length == b.length && same_type(*a.element, *b.element);
    case Kind::Phi:
        return same_type(phi_inner(a), phi_inner(b));
    case Kind::PatientId:
        return a.shared_structure == b.shared_structure;
    case Kind::Closure:
        return a.closure == b.closure && a.shared_structure == b.shared_structure;
    case Kind::RangeValue:
        return a.structure == b.structure;
    case Kind::Struct:
        if (a.shared_structure != b.shared_structure || a.exclusive_structure != b.exclusive_structure) return false;
        if (a.structure == b.structure) return true;
        if (a.structure->tuple || b.structure->tuple) {
            return a.structure->tuple && b.structure->tuple &&
                std::ranges::equal(a.structure->fields, b.structure->fields, [](const Type& x, const Type& y) {
                    return same_type(x, y) && leaf_type(x).quantity == leaf_type(y).quantity &&
                        leaf_type(x).owned_text == leaf_type(y).owned_text;
                });
        }
        if (!(is_option(a) && is_option(b))) {
            if (a.structure->result_kind != StructInfo::ResultKind::Concrete ||
                b.structure->result_kind != StructInfo::ResultKind::Concrete) return false;
            if (!same_type(result_error_type(*a.structure), result_error_type(*b.structure))) return false;
        }
        return std::ranges::equal(a.structure->variants.front().fields, b.structure->variants.front().fields,
            [](const Type& x, const Type& y) {
                return same_type(x, y) && leaf_type(x).quantity == leaf_type(y).quantity &&
                       leaf_type(x).owned_text == leaf_type(y).owned_text;
            });
    default:
        return true;
    }
}

// 이미 같다고 알려진 두 타입을 결합하되, 어느 한쪽에서라도 양(quantity)인
// 모든 무차원 수의 quantity 플래그를 유지한다.
Type join_types(Type a, const Type& b) {
    if (a.kind != b.kind) return a; // 다른 분기는 조기에 반환할 수 있다.
    if (a.kind == Kind::Number) a.quantity = a.quantity || b.quantity;
    if (a.kind == Kind::Text) {
        a.owned_text |= b.owned_text;
        a.text_view |= b.text_view;
        merge_text_loans(a.text_loans, b.text_loans);
    }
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

std::string frame_name(const Frame& frame) {
    if (frame.marker) return frame.marker->qualified_name;
    return frame == Frame::Lps ? "Lps" : "Ras";
}

std::string frame_change(const Frame& from, const Frame& to, std::string_view instruction, std::string_view before_example) {
    std::string message(instruction);
    if (!from.marker && !to.marker)
        message += std::string(before_example) + "`Affine::<" + frame_name(from) + "," + frame_name(to) +
            ">::flip_xy() * point`";
    return message;
}

std::string payload_spelling(const Type& type);

std::string type_text(const Type& t) {
    switch (t.kind) {
    case Kind::RangeValue:
        return t.structure->module.empty() ? t.structure->decl->name :
            t.structure->module + "::" + t.structure->decl->name;
    case Kind::Void:
        return "void";
    case Kind::Never:
        return "never"; // 자신의 함수에서 반환하는 식의 내부 타입이다.
    case Kind::Number:
        if (!t.quantity && t.unit.symbols.empty()) {
            return "f64";
        }
        return "f64[" + unit_text(t.unit) + "]";
    case Kind::Float32:
        return t.quantity ? "f32[" + unit_text(t.unit) + "]" : "f32";
    case Kind::Int32:
        return t.quantity ? "i32[" + unit_text(t.unit) + "]" : "i32";
    case Kind::Int64: return t.quantity ? "i64[" + unit_text(t.unit) + "]" : "i64";
    case Kind::UInt8: return "u8";
    case Kind::UInt16: return "u16";
    case Kind::UInt32: return "u32";
    case Kind::Cell: return "Cell<i32>";
    case Kind::CellRef: return "&Cell<i32>";
    case Kind::Closure: return t.closure && t.closure->body.local ? "closure" : "move closure";
    case Kind::Bytes: return "Bytes";
    case Kind::TcpListener: return "TcpListener";
    case Kind::TcpStream: return "TcpStream";
    case Kind::Terminal: return "Terminal";
    case Kind::StrMap: return "StrMap";
    case Kind::Range:
        return "Range<i32>";
    case Kind::JobPriority:
        return "task::Priority";
    case Kind::Bool:
        return "bool";
    case Kind::Text:
        return "str";
    case Kind::LoincCode:
        return "Code<Loinc>";
    case Kind::SnomedCode:
        return "Code<Snomed>";
    case Kind::Kcd8Code:
        return "Code<Kcd<8>>";
    case Kind::Kcd9Code:
        return "Code<Kcd<9>>";
    case Kind::Point:
        return "Point3<" + frame_name(t.frame) + ">";
    case Kind::Affine:
        return "Affine<" + frame_name(t.frame) + "," + frame_name(t.target) + ">";
    case Kind::Phi:
        return "Phi<" + (t.element ? type_text(*t.element) : std::string("str")) + ">";
    case Kind::PatientId:
        return t.shared_structure ? "&PatientId" : "PatientId";
    case Kind::Array:
        return "[" + type_text(*t.element) + "; " + std::to_string(t.length) + "]";
    case Kind::Struct: {
        const std::string prefix = t.exclusive_structure ? "&mut " : t.shared_structure ? "&" : "";
        if (t.structure->coordinate_marker && t.structure->coordinate_marker->local)
            return prefix + t.structure->coordinate_marker->qualified_name;
        // 가져온 모듈의 타입은 정의 모듈의 전체 이름을 붙인다. 이름이 같은 다른 선언과 진단에서 구별된다.
        const auto& structure = *t.structure;
        std::string spelling = prefix + (structure.module.empty() ? structure.decl->name
                                       : structure.module + "::" + structure.decl->name);
        if (structure.type_argument) spelling += "<" + payload_spelling(*structure.type_argument) + ">";
        return spelling;
    }
    case Kind::Channel:
        return "Channel<i32>";
    case Kind::TaskScope:
        return "task scope";
    case Kind::Atomic:
        return atomic_name;
    }
    return "?";
}

std::string payload_spelling(const Type& type) {
    if (type.kind == Kind::Array)
        return "[" + payload_spelling(*type.element) + "; " + std::to_string(type.length) + "]";
    return type.owned_text ? "String" : type_text(type);
}

// 구조체·열거형 표기(`Name` 또는 `한정자::Name`)를 표기가 있는 위치에서 해석한다. 사용자 타입이 아니면
// nullptr을 돌려주어 내장 타입 표기로 넘긴다. 다른 모듈의 비공개 타입처럼 잘못 쓴 이름은 직접 진단한다.
enum class TypeLookup { Ordinary, CoordinateFrame };
using NamedType = std::function<const StructInfo*(const std::string&, Position, TypeLookup)>;

// 먼저 선언을 해석한다. 이름만 Lps/Ras인 사용자 타입은 내장 좌표계가 되지 않으며,
// 표준 모듈의 선언만 이전의 내장 표기와 같은 좌표계로 합친다.
Frame parse_frame(const std::string& name, Position pos, const NamedType& named) {
    if (const auto* declaration = named(name, pos, TypeLookup::CoordinateFrame)) {
        if (declaration->standard_frame) return *declaration->standard_frame;
        if (!declaration->coordinate_marker)
            fail(pos, "E_TYPE", "`" + name + "` is not a coordinate marker; declare it as `struct " +
                 declaration->decl->name + ";`");
        return Frame(declaration->coordinate_marker);
    }
    if (name == "Lps") {
        return Frame::Lps;
    }
    if (name == "Ras") {
        return Frame::Ras;
    }
    fail(pos, "E_TYPE",
         "unknown coordinate frame `" + name + "`; use Lps, Ras or a declared marker struct");
}

void require_builtin_affine(const Frame& from, const Frame& to, Position pos) {
    if (from.marker || to.marker)
        fail(pos, "E_SPACE", "affine transforms are currently supported only between the built-in Lps and Ras frames");
}

// 함수·구조체 표의 키다. 시작 소스(0번)는 단일 파일 프로그램과 같은 이름을 쓴다. 가져온 모듈의 선언은
// 소스 번호를 앞에 붙여, 같은 이름이 여러 모듈에 있어도 섞이지 않고 소스에서 직접 쓸 수도 없게 한다.
std::string scoped_name(std::uint32_t file, std::string_view name) {
    return file == 0 ? std::string(name) : std::to_string(file) + ":" + std::string(name);
}

// 타입 표기를 파싱한다. `void`는 Kind::Void로 반환하며, 호출자가 자기 위치에서
// void를 허용할지 결정한다. 구조체 이름은 표기가 있는 소스(pos.file)를 기준으로 named가 찾는다.
Type parse_type(std::string_view raw, Position pos, const NamedType& named,
                const MethodTypeBinding* binding = nullptr, int rank = 0) {
    if (raw.starts_with('[')) {
        if (rank >= max_array_rank) fail(pos, "E_TYPE", "array type is nested too deeply");
        // 파서는 배열을 [T;N]으로 표기한다. T가 다른 배열이거나 단위 식을 포함하더라도
        // 바깥 구분자는 항상 마지막에 있다.
        const auto semi = raw.rfind(';');
        if (semi == std::string_view::npos || !raw.ends_with(']')) {
            fail(pos, "E_TYPE", "malformed array type; write `[T;N]`, e.g. `[f64[mg];3]`");
        }
        Type element = parse_type(raw.substr(1, semi - 1), pos, named, binding, rank + 1);
        if (element.kind == Kind::Void) {
            fail(pos, "E_TYPE", "array elements cannot have type void; use a value type such as f64");
        }
        const auto length = parse_i32_literal(raw.substr(semi + 1, raw.size() - semi - 2), false, pos);
        return array_type(std::move(element), length, pos);
    }

    // 수량 타입(f64/i32/i64): 대괄호 내용은 변경 없이 parse_unit에 전달하므로, 두 원자를 구분하는
    // 공백(예: `m L`)은 합쳐지지 않고 진단된다.
    const std::size_t open = raw.find('[');
    const std::size_t close = raw.rfind(']');
    const auto quantity_kind = compact(raw.substr(0, open));
    if (close != std::string_view::npos && open < close && (quantity_kind == "f64" || quantity_kind == "f32" || quantity_kind == "i32" || quantity_kind == "i64") &&
        is_blank(raw.substr(close + 1))) {
        const std::string_view inner = raw.substr(open + 1, close - open - 1);
        if (is_blank(inner)) {
            fail_empty_unit(pos);
        }
        Type type = number_type(parse_unit(inner, pos), true);
        if (quantity_kind == "i32") type.kind = Kind::Int32;
        else if (quantity_kind == "i64") type.kind = Kind::Int64;
        else if (quantity_kind == "f32") type.kind = Kind::Float32;
        return type;
    }

    if (raw.starts_with("*const ") || raw.starts_with("*mut ")) {
        const std::size_t prefix = raw.starts_with("*const ") ? 7 : 5;
        (void)parse_type(raw.substr(prefix), pos, named, binding, rank);
        return simple_type(Kind::Int64);
    }

    if (is_shared_cell_reference(raw))
        fail(pos, "E_TYPE", "&Cell<i32> is only allowed as a local let binding or synchronous parameter");
    if (is_live_handle_borrow(raw))
        fail(pos, "E_TYPE", "a resource borrow is only allowed as a synchronous parameter");
    if (is_shared_structure_parameter(raw))
        fail(pos, "E_TYPE", "a shared structure reference is only allowed as a function or method parameter");
    const std::string s = compact(raw);
    if (binding && s == binding->parameter) return binding->argument;
    const std::string name = raw.find('<') != raw.npos || raw.starts_with('(') ? std::string(raw) : s;
    if (const StructInfo* info = named(name, pos, TypeLookup::Ordinary)) {
        if (info->decl->type_parameter && !info->type_argument)
            fail(pos, "E_TYPE", "generic struct `" + name + "` requires one type argument");
        return struct_type(*info);
    }
    if (s.empty() || s == "void") {
        return void_type();
    }
    if (s == "f64") {
        return number_type(Unit{}, false);
    }
    if (s == "i32") {
        return simple_type(Kind::Int32);
    }
    if (s == "f32") return simple_type(Kind::Float32);
    if (s == "i64") return simple_type(Kind::Int64);
    if (s == "Duration") return duration_type();
    if (s == "Code<Loinc>") return simple_type(Kind::LoincCode);
    if (s == "Code<Snomed>") return simple_type(Kind::SnomedCode);
    constexpr std::string_view kcd_prefix = "Code<Kcd<";
    if (s.starts_with(kcd_prefix) && s.ends_with(">>")) {
        if (const auto kind = kcd_edition(std::string_view(s).substr(kcd_prefix.size(), s.size() - kcd_prefix.size() - 2)))
            return simple_type(*kind);
        fail(pos, "E_TYPE", "a KCD code type requires edition 8 or 9");
    }
    if (s == "Code" || s.starts_with("Code<"))
        fail(pos, "E_TYPE", "the built-in Code type supports only Code<Loinc>, Code<Snomed>, Code<Kcd<8>> and Code<Kcd<9>>");
    if (s == "u8") return simple_type(Kind::UInt8);
    if (s == "u16") return simple_type(Kind::UInt16);
    if (s == "u32") return simple_type(Kind::UInt32);
    if (s.starts_with("Cell<")) {
        if (s != "Cell<i32>") fail(pos, "E_TYPE", "only Cell<i32> is supported");
        return simple_type(Kind::Cell);
    }
    if (const auto kind = live_handle_type(s)) return simple_type(*kind);
    if (s == "task::Priority") return simple_type(Kind::JobPriority);
    if (s == "Range<i32>") return simple_type(Kind::Range);
    if (s == "Range" || s.starts_with("Range<"))
        fail(pos, "E_TYPE", "unsupported range type `" + s + "`; write Range<i32>");
    if (s == "bool") {
        return simple_type(Kind::Bool);
    }
    if (s == "String") return owned_string_type();
    if (s == "&str") return string_view_type();
    if (s == "str") {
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
            return point_type(parse_frame(params[0], pos, named));
        }
        if (base == "Phi" && params.size() == 1) {
            if (params[0] == "str" || params[0] == "&str" || params[0] == "String") {
                return simple_type(Kind::Phi);
            }
            Type inner = parse_type(params[0], pos, named, binding, rank);
            if (inner.kind == Kind::Void) fail(pos, "E_TYPE", "Phi<T> cannot wrap void");
            if (inner.kind == Kind::Phi) fail(pos, "E_TYPE", "nested Phi<Phi<...>> is not allowed");
            return phi_type(std::move(inner));
        }
        if (base == "Affine" && params.size() == 2) {
            const Frame from = parse_frame(params[0], pos, named);
            const Frame to = parse_frame(params[1], pos, named);
            require_builtin_affine(from, to, pos);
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
         "`; supported types are f64, f64[unit], i32, i32[unit], i64, u8, u16, u32, bool, str, &str, String, void, "
             "Point3<Frame>, Affine<From,To>, Phi<str>, PatientId, Channel<i32>, AtomicI32, arrays [T;N] and declared structs or enums");
}

// 진법 정수의 모든 자릿수를 한 번에 반올림한다. 2진수도 정확한 16진
// 철자로 옮긴 뒤 지수 0을 붙이며, 로캘에 의존하는 소수점은 쓰지 않는다.
template<class Float>
Float parse_host_float(const char* spelling, char** end) {
    if constexpr (std::is_same_v<Float, float>) return std::strtof(spelling, end);
    else return std::strtod(spelling, end);
}

template<class Float>
Float parse_radix_number(std::string_view digits, int base) {
    std::string spelling = "0x";
    if (base == 16) {
        for (char c : digits) if (c != '_') spelling += c;
    } else {
        std::size_t bits = std::ranges::count_if(digits, [](char c) { return c != '_'; });
        unsigned nibble = 0;
        for (char c : digits) {
            if (c == '_') continue;
            nibble = (nibble << 1) | static_cast<unsigned>(c - '0');
            if (--bits % 4 == 0) {
                spelling += "0123456789abcdef"[nibble];
                nibble = 0;
            }
        }
    }
    spelling += "p0";
    return parse_host_float<Float>(spelling.c_str(), nullptr);
}

// 숫자 리터럴 표기를 대상 부동소수점 폭으로 직접 파싱한다. 잘못된 표기에는 std::nullopt를 반환한다.
// 범위를 벗어난 리터럴은 무한대가 되며, 이는 리터럴을 평가할 때
// 런타임 오류로 보고된다.
template<class Float = double>
std::optional<Float> parse_number(std::string_view spelling) {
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
    // strtod는 C 로캘의 소수점 구분자를 따르므로, 결과가 호스트 로캘에
    // 의존하지 않도록 그에 맞춰 조정한다.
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
static bool compare_numbers(std::string_view op, T left, T right) {
    if (op == "==") return left == right;
    if (op == "!=") return left != right;
    if (op == "<") return left < right;
    if (op == "<=") return left <= right;
    if (op == ">") return left > right;
    return left >= right;
}

// ---------------------------------------------------------------------------
// 검사기와 인터프리터가 공유하는 분석 결과
// ---------------------------------------------------------------------------

// 태그가 없고 숫자로만 된 숫자 리터럴이다.
bool is_bare_integer(const Expr& e) {
    return e.kind == Expr::Kind::Number && e.unit.empty() && is_integer_literal(e.text);
}

// 리터럴 결과는 상대 피연산자의 정수 문맥에서 다시 검사할 수 있다.
// 이름, 호출 또는 캐스트는 자기 타입을 스스로 확정한다.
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
// 검사기
// ---------------------------------------------------------------------------

enum class ModuleCheck { Program, Library, DocLibrary, Editor };

class Checker {
public:
    Checker(const Program& program, Analysis& analysis, const MarkerIdentities* markers = nullptr,
            const Analysis* compiled_cell = nullptr)
        : program_(program), analysis_(analysis), marker_identities_(markers), compiled_cell_(compiled_cell) {}

    void collect_declarations() {
        if (program_.module_name == standard_geometry_module)
            fail(program_.module_pos, "E_MODULE_NAME", "`med.geometry` is reserved for the Salus standard library");
        mm_ = parse_unit("mm", Position{});
        collect_structures();
        collect_signatures();
        collect_constants();
        for (const Function& fn : program_.functions)
            if (!fn.type_parameter) check_parameter_defaults(fn);
    }

    void prepare_cell_signatures() {
        collect_declarations();
        for (const Function& fn : program_.functions)
            if (analysis_.inferred_results.contains(&fn)) infer_result(fn, fn.result.pos);
        // 셀은 모듈의 서명 표를 기준으로 컴파일한다. 셀의 식 제한과 로워링은
        // 이미 로드한 함수 본문에는 적용하지 않는다.
        std::erase_if(analysis_.exprs, [](const auto& entry) { return !entry.second.parameter_default; });
    }

    void check_module(ModuleCheck mode, Callers* callers = nullptr,
                      std::vector<Diagnostic>* diagnostics = nullptr, std::size_t limit = 1, Effects* effects = nullptr) {
        doc_omissions_ = mode == ModuleCheck::DocLibrary;
        if (!doc_omissions_) {
            for (const Function& fn : program_.functions)
                if (fn.omitted_body)
                    fail(*fn.omitted_body, "E_SYNTAX", "an omitted function body is only allowed during documentation checks");
            for (const Structure& structure : program_.structures)
                if (structure.omitted_body)
                    fail(*structure.omitted_body, "E_SYNTAX", "an omitted struct body is only allowed during documentation checks");
        }
        if (mode != ModuleCheck::Editor && (program_.modules.empty() || program_.standard_geometry_only)) {
            for (const auto& imported : program_.imports) {
                if (imported.name == standard_geometry_module && program_.standard_geometry) continue;
                if (!imported.reexports.empty())
                    fail(imported.pos, "E_MODULE_UNSUPPORTED", "this command does not load local module re-exports");
                if (imported.selective())
                    fail(imported.pos, "E_MODULE_UNSUPPORTED", "this command does not resolve selected imports");
            }
        }
        collect_declarations();
        const auto independent = [&](auto inspect) {
            prefix_diagnostics_.clear();
            // 뒤의 오류 하나를 보고할 자리를 남긴다. 분석·실행 경로에서는 즉시 중단한다.
            local_body_recovery_limit_ = diagnostics && diagnostics->size() < limit ? limit - diagnostics->size() - 1 : 0;
            sort_body_diagnostics_ = false;
            diagnostic_origin_ = nullptr;
            try { inspect(); }
            catch (const Diagnostic& diagnostic) {
                if (diagnostics) {
                    prefix_diagnostics_.push_back(diagnostic);
                } else if (mode != ModuleCheck::Editor) {
                    if (!prefix_diagnostics_.empty()) throw prefix_diagnostics_.front();
                    throw;
                }
            }
            if (!diagnostics) return;
            if (sort_body_diagnostics_) {
                // 지역 본문, 바인딩 사용 검사, 이동 검사는 서로 다른 시점에 진단한다.
                const auto location = [](const Diagnostic& diagnostic) {
                    const auto& p = diagnostic.pos;
                    return std::tuple{p.file, p.line, p.column};
                };
                std::ranges::stable_sort(prefix_diagnostics_, {}, location);
            }
            for (auto& diagnostic : prefix_diagnostics_) {
                if (diagnostics->size() == limit) break;
                diagnostics->push_back(std::move(diagnostic));
            }
        };
        const auto full = [&] { return diagnostics && diagnostics->size() >= limit; };
        if (mode == ModuleCheck::Program ||
            ((mode == ModuleCheck::Library || mode == ModuleCheck::DocLibrary) && analysis_.functions.contains("main")))
            independent([&] { check_main(); });
        for (const Function& fn : program_.functions) {
            if (full()) return;
            if (fn.type_parameter) continue;
            independent([&] {
                if (!analysis_.inferred_results.contains(&fn)) check_function_body(fn);
                else if (!inference_.contains(&fn)) infer_result(fn, fn.result.pos);
            });
        }
        for (const Structure& structure : program_.structures) {
            if (full()) return;
            if (structure.destructor) independent([&] { check_body(*structure.destructor); });
        }
        // 모든 본문을 검사한 뒤에야 어떤 제네릭 메서드가 한 번도 특수화되지 않았는지 안다.
        if (mode != ModuleCheck::Editor) {
            for (const Function& fn : program_.functions) {
                if (full()) return;
                if (unspecialized_generic_method(fn)) independent([&] { check_generic_definition(fn); });
            }
        }
        if (!analysis_.live_io && !live_io_effects_.empty()) {
            const auto reached = reaching_callers(callers_, live_io_effects_);
            analysis_.live_io = std::ranges::any_of(reached, [](const Function* fn) { return !fn->parameter_default; });
        }
        // 함수 간 효과를 분석하려면 검사된 본문 전체 집합이 필요하다.
        const bool check_module_effects = mode != ModuleCheck::Editor && (!diagnostics || diagnostics->empty());
        if (check_module_effects || effects) {
            auto checked = module_effects();
            if (check_module_effects) {
                check_effects(&checked);
                for (const auto* category : {&checked.output, &checked.input, &checked.tasks, &checked.live_io, &checked.cell_writes})
                    for (const Function* fn : *category)
                        if (!fn->local && !fn->parameter_default)
                            analysis_.effectful_functions.emplace(fn->pos.file, fn->name);
            }
            if (effects) {
                *effects = std::move(checked);
                effects->predicate_targets = restricted_targets();
                add_callees(effects->callees);
            }
        }
        if (callers) *callers = std::move(callers_);
    }

    FunctionSet restricted_targets() const {
        FunctionSet targets;
        for (const auto& call : restricted_calls_)
            if (std::string_view(call.context) != "REPL call") targets.insert(call.callee);
        return targets;
    }

    FunctionSet required_pure(const Effects& loaded) const {
        if (!uses_frozen_defaults_) return reaching_callers(loaded.callees, restricted_targets());
        Callers callees = loaded.callees;
        add_callees(callees);
        return reaching_callers(callees, restricted_targets());
    }

    Type check_cell(const Statement& st, Bindings<BindingType>& scope, const Function& console,
                    const Effects* loaded_effects = nullptr) {
        local_declarations_.clear();
        binding_uses_.clear();
        checked_vars_.clear();
        current_function_ = &console;
        in_cell_ = true;
        in_contract_ = false;
        immediate_ = nullptr;
        discarded_call_ = nullptr;
        scope_depth_ = 0;
        restricted_calls_.clear();
        if (st.kind == Statement::Kind::Return) fail(st.pos, "E_TYPE", "return requires a function");
        const Type result = st.kind == Statement::Kind::Let ? check_let(st, scope) :
                            st.kind == Statement::Kind::LetElse ? check_pattern_let(st, scope) :
                            st.kind == Statement::Kind::Expression ? check_effect_statement(single_value(st), scope) :
                            check_expr(single_value(st), scope);
        check_effects(loaded_effects);
        return st.kind == Statement::Kind::Let ? scope.locals.at(st.name) : result;
    }

    MoveQueries move_queries() const {
        MoveQueries queries{
            [this](const Expr& expr) { return move_facts(expr); },
            [this](const Pattern& pattern) { return analysis_.pattern_variant(pattern) != nullptr; },
            [this](const Expr& update) {
                const auto& base = analysis_.exprs.at(&update.args.back()).type;
                std::vector<MoveQueries::UpdateField> fields;
                if (base.kind == Kind::Struct) {
                    for (const auto index : analysis_.exprs.at(&update).inherited_fields)
                        fields.push_back({base.structure->decl->fields.at(index).name,
                                          is_owned(base.structure->fields.at(index))});
                }
                return fields;
            },
        };
        queries.checked_binding = [this](const Statement& st) {
            const auto found = checked_vars_.find(&st);
            return found == checked_vars_.end() ? MoveQueries::CheckedValue::None : found->second;
        };
        return queries;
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
        const bool writes_vector = info.method == Method::VecPush || info.method == Method::VecRemove ||
                                   info.method == Method::VecRetain;
        return MoveFacts{is_owned(t), t.kind == Kind::Struct && t.structure->decl->destructor.has_value(),
                         t.kind == Kind::Never, info.pattern_exhaustive, &info.borrowed_args,
                         expr.kind == Expr::Kind::MoveClosure || expr.kind == Expr::Kind::AsyncMove
                             ? &info.closure->captures : nullptr,
                         info.builtin == Builtin::Assert, t.kind == Kind::CellRef,
                         writes_vector || (info.method == Method::CellSet &&
                             analysis_.exprs.at(&expr.args.front()).type.kind == Kind::Cell),
                         iterations, expr.kind == Expr::Kind::Method && info.callee != nullptr, &t.text_loans,
                         info.builtin == Builtin::StringFrom || info.builtin == Builtin::TextField ||
                         info.builtin == Builtin::TextFieldCount || info.builtin == Builtin::TextByteLen ||
                         info.builtin == Builtin::TextContainsOnly ||
                         info.builtin == Builtin::TextTrim || info.builtin == Builtin::TextContains ||
                         info.builtin == Builtin::TextStartsWith || info.builtin == Builtin::TextEndsWith ||
                         info.builtin == Builtin::TextReplace ||
                         info.builtin == Builtin::TextParseI32Ok || info.builtin == Builtin::TextParseI32 ||
                         info.builtin == Builtin::TextParseI64Ok || info.builtin == Builtin::TextParseI64 ||
                         info.builtin == Builtin::BoundedRangeFromStr ||
                         info.builtin == Builtin::Println ||
                         info.builtin == Builtin::LogInfo || info.builtin == Builtin::TraceAudit, t.shared_structure,
                         info.callee && info.callee->borrowed_receiver(), writes_vector,
                         info.callee && info.callee->mutable_receiver(),
                         info.callee && info.callee->is_async && !info.callee->mutable_receiver(),
                         info.variant != nullptr, info.propagation_result != nullptr,
                         expr.kind == Expr::Kind::Binary && is_comparison(expr.text) &&
                             is_option(analysis_.exprs.at(&expr.args.front()).type), info.constant != nullptr,
                         expr.kind == Expr::Kind::Call && info.closure ? info.closure->access : CaptureAccess::Read};
    }

private:
    using Scope = Bindings<BindingType>;
    using LocalTypes = Bindings<const StructInfo*>;
    using LocalFunctions = Bindings<const Function*>;
    enum class BindingUse { Unread, Read, Reported };

    struct ClosureCaptureContext {
        ClosureInfo& closure;
        const Scope& outer;
        Scope& locals;
        bool moving;
        const Function* future_parent = nullptr;
        ClosureCaptureContext* enclosing = nullptr;
    };

    struct VectorLoan {
        const BindingType* root;
        std::vector<std::string> fields;
        const VectorLoan* outer;
    };

    const VectorLoan* vector_loan_ = nullptr;

    VectorLoan vector_place(const Expr& e, const Scope& scope) const {
        VectorLoan place{nullptr, {}, vector_loan_};
        const Expr* root = &e;
        while (root->kind == Expr::Kind::Field) {
            place.fields.push_back(field_key(root->text));
            root = &root->args.front();
        }
        if (root->kind == Expr::Kind::Name) place.root = scope.find(root->text);
        return place;
    }

    // 값 바인딩과 별도로, 블록에서 선언한 타입과 함수의 이름을 부모 이름 표 위에 쌓는다.
    // 이름은 안쪽부터 찾으며, 검사가 오류로 끝나도 블록을 벗어나면 부모 표를 복원한다.
    template<class Names>
    struct LocalDeclarations {
        const Names*& active;
        Names names;

        explicit LocalDeclarations(const Names*& scope) : active(scope), names{scope, {}} { active = &names; }
        ~LocalDeclarations() { active = names.parent; }
    };

    // 현재 반복문을 대상으로 하는 break의 요약이다. `loop`만 `break 값`을 받고, 그 값들의 타입이 `loop` 식의 타입이 된다.
    struct LoopBreaks {
        bool any = false;                 // 이 반복문을 끝내는 break가 있다.
        bool takes_value = false;         // `loop`이다.
        bool want_i32 = false;            // 값 문맥이 정수다.
        const Type* expect = nullptr;     // `loop` 식이 놓인 자리의 기대 타입이다.
        std::size_t level = 0;            // 본문 블록의 스코프 깊이다. 값이 본문 지역을 빌리면 안 된다.
        std::optional<Type> value{};      // 값 있는 break가 정한 타입이다.
        std::optional<Position> bare{};   // 처음 만난 값 없는 break의 위치다.
        std::optional<Position> valued{}; // 처음 만난 값 있는 break의 위치다.
    };

    // 바깥 문맥의 루프·술어를 검사하는 중이어도 새 함수는 독립된 제어 흐름과 효과 검사 상태에서 시작한다.
    // 지역 함수는 선언 위치의 타입과 함수 이름을 보며, 값 바인딩은 check_body가 새 스코프에서 검사한다.
    struct FunctionBodyContext {
        Checker& checker;
        const Function* function;
        const Expr* immediate;
        const Expr* discarded_call;
        const Scope* predicate;
        const LocalTypes* local_types;
        const LocalFunctions* local_functions;
        const MethodTypeBinding* type_binding;
        ClosureCaptureContext* captures;
        LoopBreaks* loop;
        int depth;
        bool contract;
        bool owns;
        bool closure;
        bool cell;
        FunctionBodyContext(Checker& c, const Function& fn, bool is_closure = false, bool local_default = false)
            : checker(c), function(std::exchange(c.current_function_, &fn)),
              immediate(std::exchange(c.immediate_, nullptr)), discarded_call(std::exchange(c.discarded_call_, nullptr)),
              predicate(std::exchange(c.predicate_outer_, nullptr)),
              local_types(c.local_types_), local_functions(c.local_functions_),
              type_binding(std::exchange(c.type_binding_, c.body_type_binding(fn, is_closure || local_default))),
              captures(std::exchange(c.closure_captures_, nullptr)),
              loop(std::exchange(c.loop_break_, nullptr)), depth(std::exchange(c.scope_depth_, 0)),
              contract(std::exchange(c.in_contract_, false)), owns(std::exchange(c.uses_owned_, false)),
              closure(std::exchange(c.in_closure_, is_closure)), cell(std::exchange(c.in_cell_, false)) {
            if (!is_closure && (!fn.local || fn.type_parameter) && !local_default) {
                c.local_types_ = nullptr;
                c.local_functions_ = nullptr;
            }
        }
        ~FunctionBodyContext() {
            checker.current_function_ = function;
            checker.immediate_ = immediate;
            checker.discarded_call_ = discarded_call;
            checker.predicate_outer_ = predicate;
            checker.local_types_ = local_types;
            checker.local_functions_ = local_functions;
            checker.type_binding_ = type_binding;
            checker.closure_captures_ = captures;
            checker.loop_break_ = loop;
            checker.scope_depth_ = depth;
            checker.in_contract_ = contract;
            checker.uses_owned_ = owns;
            checker.in_closure_ = closure;
            checker.in_cell_ = cell;
        }
    };

    // 태스크 본문이나 술어는 새로운 제어 흐름 경계를 시작한다. 그 안의 루프는
    // 여전히 자신의 점프를 스스로 처리할 수 있다.
    struct LoopTarget {
        LoopBreaks*& target;
        LoopBreaks* previous;
        LoopTarget(LoopBreaks*& current, LoopBreaks* next) : target(current), previous(std::exchange(current, next)) {}
        ~LoopTarget() { target = previous; }
    };

    // -- 선언 -------------------------------------------------------

    const MethodTypeBinding* body_type_binding(const Function& fn, bool nested) const {
        const auto found = analysis_.method_bindings.find(&fn);
        if (found != analysis_.method_bindings.end()) return found->second;
        return nested || fn.local ? type_binding_ : nullptr;
    }

    Type scoped_type(std::string_view name, Position pos) const {
        const auto* binding = type_binding_;
        if (binding && local_types_ && local_types_->find(binding->parameter)) binding = nullptr;
        return parse_type(name, pos, named_type(), binding);
    }

    Type resolve_type(const TypeRef& ref) const {
        return scoped_type(ref.name, ref.pos);
    }

    struct StructureFieldContext {
        const Checker& checker;
        const LocalTypes* previous_locals;
        const MethodTypeBinding* previous_binding;

        StructureFieldContext(const Checker& c, const MethodTypeBinding& binding)
            : checker(c), previous_locals(std::exchange(c.local_types_, nullptr)),
              previous_binding(std::exchange(c.type_binding_, &binding)) {}
        ~StructureFieldContext() {
            checker.type_binding_ = previous_binding;
            checker.local_types_ = previous_locals;
        }
    };

    NamedType named_type() const {
        return [this](const std::string& path, Position pos, TypeLookup lookup) { return nominal(path, pos, lookup); };
    }

    // -- 모듈 사이의 이름 ---------------------------------------------
    //
    // 한정하지 않은 구조체·열거형 이름은 그 표기가 있는 소스의 선언만 가리킨다. `한정자::Name`은 그 소스가 직접
    // 가져온 모듈의 `export struct`·`export enum`이다. 타입의 식별은 선언 하나(StructInfo)이므로, 다른 모듈을
    // 거쳐 받은 값도 정의 모듈의 타입을 유지하고, 다이아몬드로 두 번 보이는 모듈도 같은 선언을 가리킨다.

    std::optional<std::uint32_t> linked_import(const std::string& qualifier, Position pos) const {
        if (program_.modules.empty()) return std::nullopt;
        const auto& imports = program_.modules.at(pos.file).imports;
        const auto target = imports.find(qualifier);
        return target == imports.end() ? std::nullopt : std::optional{target->second};
    }

    const Import* unloaded_import(const std::string& qualifier) const {
        if (!program_.modules.empty() && !program_.standard_geometry_only) return nullptr;
        for (const Import& imported : program_.imports) {
            if (imported.reexports.empty() && !imported.selective() && !is_library_import(imported.name) &&
                imported.qualifier() == qualifier)
                return &imported;
        }
        return nullptr;
    }

    // 한정자가 file이 직접 가져온 로컬 모듈이면 그 모듈 번호다. 다른 소스가 가져온 모듈은 보이지 않는다.
    // 로더를 거치지 않은 소스(REPL, 영향 분석, 편집기 탐색)에서 로컬 import의 한정자를 쓰면 다른 이름으로
    // 해석하지 않고 거부한다.
    std::optional<std::uint32_t> imported_module(const std::string& qualifier, const std::string& path,
                                                 Position pos) const {
        if (const auto target = linked_import(qualifier, pos)) return target;
        if (const auto* imported = unloaded_import(qualifier))
            fail(pos, "E_MODULE_UNSUPPORTED",
                 "`" + path + "` uses local module `" + imported->name +
                     "`, which this command does not load; check, run, build or test the source file by its path");
        return std::nullopt;
    }

    std::string direct_import_hint(const std::string& qualifier, Position pos) const {
        const std::string suffix = "." + qualifier;
        std::string aliases;
        const auto mention = [&](std::string_view module, std::string_view binding) {
            if (binding == qualifier || (module != qualifier && !module.ends_with(suffix))) return;
            if (!aliases.empty()) aliases += ", ";
            aliases += "`";
            aliases += binding;
            aliases += "`";
        };
        if (program_.modules.empty() || program_.standard_geometry_only) {
            for (const Import& imported : program_.imports)
                if (imported.reexports.empty() && !imported.selective() && !is_library_import(imported.name)) mention(imported.name, imported.qualifier());
        }
        if (!program_.modules.empty()) {
            for (const auto& [binding, target] : program_.modules.at(pos.file).imports)
                mention(program_.modules.at(target).name, binding);
        }
        if (aliases.empty()) return "a direct import whose last name component is `" + qualifier + "`";
        return "a direct import with qualifier `" + qualifier + "`; this file uses " + aliases +
               " for imports with that last name component";
    }

    std::string member_key(std::uint32_t target, const std::string& name, LinkedExport::Kind kind) const {
        const auto [file, member] = modules::member_origin(program_.modules, target, name, kind);
        return scoped_name(file, member);
    }

    // `한정자::name`이 가리키는 다른 모듈의 공개 구조체·열거형이다. 한정자가 이 소스의 로컬 import가 아니면 nullptr.
    const StructInfo* foreign_type(const std::string& qualifier, const std::string& name, const std::string& path,
                                   Position pos) const {
        const auto module = imported_module(qualifier, path, pos);
        if (!module) return nullptr;
        const std::string& owner = program_.modules.at(*module).name;
        const auto it = analysis_.structures.find(member_key(*module, name, LinkedExport::Kind::Type));
        if (it == analysis_.structures.end())
            fail(pos, "E_NAME", "module `" + owner + "` has no struct or enum `" + name + "`");
        const Structure& decl = *it->second.decl;
        if (!decl.exported) {
            fail(pos, "E_MODULE_PRIVATE",
                 "`" + name + "` is private to module `" + owner + "`; declare it `export " +
                     (decl.range_type ? "type " : decl.variants ? "enum " : "struct ") + name + "` to use it from another module");
        }
        return &it->second;
    }

    const StructInfo* selected_type(const std::string& name, Position pos) const {
        const auto* selected = modules::selected_member(program_.modules, pos.file, name);
        if (selected && selected->kind == LinkedExport::Kind::Type)
            return &analysis_.structures.at(scoped_name(selected->owner, selected->member));
        return nullptr;
    }

    const Constant* named_constant(const Expr& e) const {
        const auto sep = e.text.find("::");
        std::string key;
        if (sep == std::string::npos) {
            const auto* selected = modules::selected_member(program_.modules, e.pos.file, e.text);
            key = selected && selected->kind == LinkedExport::Kind::Constant
                ? scoped_name(selected->owner, selected->member) : scoped_name(e.pos.file, e.text);
        } else {
            if (e.text.find("::", sep + 2) != std::string::npos) return nullptr;
            const auto target = imported_module(e.text.substr(0, sep), e.text, e.pos);
            if (!target) return nullptr;
            key = member_key(*target, e.text.substr(sep + 2), LinkedExport::Kind::Constant);
        }
        const auto found = constants_.find(key);
        if (found == constants_.end()) return nullptr;
        const Constant& constant = *found->second;
        if (!constant.exported && constant.pos.file != e.pos.file)
            fail(e.pos, "E_MODULE_PRIVATE", "`" + constant.name + "` is private to module `" +
                 program_.modules.at(constant.pos.file).name + "`; declare it `export const` to use it from another module");
        return &constant;
    }

    void collect_constants() {
        for (const Constant& constant : program_.constants) {
            const auto key = scoped_name(constant.pos.file, constant.name);
            if (constant.name == "assert" || analysis_.functions.contains(key) || analysis_.structures.contains(key) ||
                !constants_.emplace(key, &constant).second)
                fail(constant.pos, "E_NAME", "constant `" + constant.name + "` conflicts with another declaration in this module");
        }
        for (const Constant& constant : program_.constants) evaluate_constant(constant, constant.pos);
    }

    ExprInfo evaluate_constant(const Constant& constant, Position use) {
        if (const auto it = constant_values_.find(&constant); it != constant_values_.end()) return it->second;
        if (!pending_constants_.insert(&constant).second)
            fail(use, "E_TYPE", "cyclic initializer for constant `" + constant.name + "`");
        const Type type = resolve_type(constant.type);
        ExprInfo value;
        if (!constant.initializer) {
            if (!doc_omissions_)
                fail(constant.pos, "E_SYNTAX", "an omitted constant value is only allowed in a documentation module");
            if (!storable_option_payload(type))
                fail(constant.type.pos, "E_TYPE", "a documentation constant requires a storable value type");
        } else {
            const Expr& expr = *constant.initializer;
            if (is_unsigned_integer(type.kind)) {
                check_const_unsigned(expr, type, true);
                value = analysis_.exprs.at(&expr);
            } else {
                if (type.kind != Kind::Int32 && type.kind != Kind::Int64 && type.kind != Kind::Number &&
                    type.kind != Kind::Bool && type.kind != Kind::Float32 && type.kind != Kind::RangeValue &&
                    !is_terminology_code(type.kind) &&
                    (type.kind != Kind::Text || type.owned_text || type.text_view))
                    fail(constant.type.pos, "E_TYPE", "a module const requires a supported scalar value type");
                require_constant_expression(expr);
                const Type actual = check_constant_value(expr, Scope{}, type);
                require_signature_type(type, actual, expr.pos, "constant `" + constant.name + "`");
                if (actual.kind == Kind::Number && actual.quantity && !type.quantity)
                    fail(expr.pos, "E_UNIT", "a constant cannot erase a dimensionless unit; declare f64[1]");
                value = fold_constant(expr);
            }
        }
        value.type = type;
        value.constant = &constant;
        pending_constants_.erase(&constant);
        return constant_values_.emplace(&constant, std::move(value)).first->second;
    }

    std::optional<Kind> builtin_nonfinite(const Expr& e) const {
        if ((e.text == "f64::NAN" || e.text == "f64::INFINITY") && !imported_module("f64", e.text, e.pos))
            return Kind::Number;
        if (e.text == "f32::NAN" && !imported_module("f32", e.text, e.pos)) return Kind::Float32;
        return std::nullopt;
    }

    std::optional<double> explicit_f64_nonfinite(const Expr& expression) const {
        const Expr* value = &expression;
        bool negative = false;
        while (value->kind == Expr::Kind::Unary && value->text == "-") {
            negative = !negative;
            value = &value->args.front();
        }
        if (value->kind != Expr::Kind::Name || builtin_nonfinite(*value) != Kind::Number)
            return std::nullopt;
        const double bits = value->text == "f64::INFINITY" ? std::numeric_limits<double>::infinity() : quiet_nan;
        return negative ? -bits : bits;
    }

    bool builtin_duration_constructor(const Expr& e) const {
        return e.kind == Expr::Kind::Call && !e.closure_invocation && e.text == "Duration::from_secs_f64" &&
               !imported_module("Duration", e.text, e.pos) && !nominal("Duration", e.pos);
    }

    static bool constexpr_arithmetic(std::string_view op) {
        return op == "+" || op == "-" || op == "*" || op == "/" || op == "%";
    }

    bool constexpr_cast(const Expr& e) const {
        return e.kind == Expr::Kind::Cast &&
            (e.text.starts_with("i32[") || e.text.starts_with("i64[") || e.text == "Duration" ||
             e.text == "f32" || e.text.starts_with("f32[") || e.text == "f64" ||
             (e.text.starts_with("f64[") && explicit_f64_nonfinite(e.args.front())));
    }

    void require_constant_expression(const Expr& e, const Scope* locals = nullptr) const {
        using K = Expr::Kind;
        if (e.kind == K::Name) {
            if (const auto* local = locals ? locals->find(e.text) : nullptr) {
                if (local->constant_i32 || local->constant_unsigned || local->constant_i64 || local->constant_f32) return;
                fail(e.pos, "E_TYPE", "const initializer requires a compile-time scalar expression");
            }
            if (builtin_nonfinite(e)) return;
            const auto* constant = named_constant(e);
            if (!constant) fail(e.pos, "E_NAME", "unknown constant `" + e.text + "`");
            if (!constant->initializer) fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
            return;
        }
        if (e.kind == K::Number || e.kind == K::Boolean || e.kind == K::String || e.kind == K::CodeLiteral) return;
        const bool unary = e.kind == K::Unary && (e.text == "+" || e.text == "-" || e.text == "!");
        const bool binary = e.kind == K::Binary && (constexpr_arithmetic(e.text) || is_short_circuit(e.text));
        const bool call = e.kind == K::Call && !e.closure_invocation;
        if (builtin_duration_constructor(e))
            fail(e.pos, "E_TYPE", "a constant expression can only call a constexpr fn");
        if (!unary && !binary && !constexpr_cast(e) && !call)
            fail(e.pos, "E_TYPE", "const initializer requires a compile-time scalar expression");
        for (const Expr& arg : e.args) require_constant_expression(arg, locals);
    }

    static bool constexpr_scalar(const Type& type) {
        return type.kind == Kind::Int32 || type.kind == Kind::Int64 || is_unsigned_integer(type.kind) ||
               type.kind == Kind::Bool || type.kind == Kind::Number || type.kind == Kind::Float32 ||
               type.kind == Kind::RangeValue || is_terminology_code(type.kind) ||
               (type.kind == Kind::Text && !type.owned_text && !type.text_view);
    }

    void require_constexpr_statements(const std::vector<Statement>& body) const {
        for (const Statement& statement : body) {
            using S = Statement::Kind;
            if ((statement.kind == S::Let && !statement.is_mutable && !statement.is_const) ||
                statement.kind == S::Return || statement.kind == S::Tail || statement.kind == S::Expression) {
                for (const auto& value : statement.values) require_constexpr_expression(value);
            } else {
                fail(statement.pos, "E_TYPE", "constexpr fn supports immutable let bindings, return and pure expressions");
            }
        }
    }

    void require_constexpr_expression(const Expr& e) const {
        using K = Expr::Kind;
        switch (e.kind) {
        case K::Name: case K::Number: case K::Boolean: case K::String: case K::CodeLiteral: case K::Unit:
        case K::If: case K::Return:
            break;
        case K::Block:
            if (e.omitted_block) fail(*e.omitted_block, "E_TYPE", "an omitted block has no constexpr value");
            require_constexpr_statements(e.body);
            break;
        case K::Call:
            if (!e.closure_invocation) break;
            fail(e.pos, "E_TYPE", "constexpr fn can only call a named constexpr function");
        case K::Unary:
            if (e.text == "+" || e.text == "-" || e.text == "!") break;
            fail(e.pos, "E_TYPE", "unsupported unary operator in constexpr fn");
        case K::Binary:
            if (constexpr_arithmetic(e.text) || is_comparison(e.text) || is_short_circuit(e.text)) break;
            fail(e.pos, "E_TYPE", "unsupported binary operator in constexpr fn");
        case K::Cast:
            if (constexpr_cast(e)) break;
            fail(e.pos, "E_TYPE", "constexpr fn supports only integer unit casts and supported floating-point casts");
        default:
            fail(e.pos, "E_TYPE", "constexpr fn requires a pure scalar expression");
        }
        for (const auto& arg : e.args) require_constexpr_expression(arg);
    }

    void check_constant_call(const Function& fn, Position at) {
        constexpr std::size_t max_depth = 64;
        if (!fn.is_constexpr)
            fail(at, "E_TYPE", "a constant expression can only call a constexpr fn");
        if (fn.omitted_body)
            fail(at, "E_TYPE", "an omitted constexpr function body has no compile-time value");
        if (std::ranges::find(constexpr_active_, &fn, &ConstexprBody::function) != constexpr_active_.end())
            fail(at, "E_TYPE", "cyclic constexpr call to `" + fn.name + "`");
        if (constexpr_active_.size() == max_depth)
            fail(at, "E_TYPE", "constexpr call depth exceeds 64 functions");
        auto depth = constexpr_depth_.find(&fn);
        if (depth == constexpr_depth_.end()) {
            constexpr_active_.push_back({&fn, 1});
            try {
                require_constexpr_statements(fn.body);
                check_body(fn);
            } catch (const Diagnostic&) {
                constexpr_active_.pop_back();
                remember_diagnostic_origin(fn);
                throw;
            }
            const auto checked_depth = constexpr_active_.back().depth;
            constexpr_active_.pop_back();
            depth = constexpr_depth_.emplace(&fn, checked_depth).first;
        }
        if (constexpr_active_.size() + depth->second > max_depth)
            fail(at, "E_TYPE", "constexpr call depth exceeds 64 functions");
        if (!constexpr_active_.empty()) {
            auto& caller = constexpr_active_.back();
            caller.depth = std::max(caller.depth, 1 + depth->second);
        }
    }

    Type check_constant_value(const Expr& expr, const Scope& scope, const Type& expected) {
        const bool previous = std::exchange(checking_constant_value_, true);
        try {
            const auto actual = check_expected(expr, scope, expected);
            checking_constant_value_ = previous;
            return actual;
        } catch (...) {
            checking_constant_value_ = previous;
            throw;
        }
    }

    bool i32_constant_tree(const Expr& e) const {
        const auto& info = analysis_.exprs.at(&e);
        if (info.type.kind != Kind::Int32) return false;
        if (info.i32_literal) return true;
        return (e.kind == Expr::Kind::Unary || e.kind == Expr::Kind::Binary) &&
            std::ranges::all_of(e.args, [&](const Expr& arg) { return i32_constant_tree(arg); });
    }

    struct ConstantScope {
        const ConstantScope* parent = nullptr;
        std::map<std::string, ExprInfo> locals;

        const ExprInfo* find(const std::string& name) const {
            if (const auto local = locals.find(name); local != locals.end()) return &local->second;
            return parent ? parent->find(name) : nullptr;
        }
    };

    struct ConstantReturn {
        ExprInfo value;
    };

    ExprInfo fold_constant(const Expr& e) const {
        std::size_t remaining = 100'000;
        return fold_constant(e, ConstantScope{}, remaining);
    }

    ExprInfo fold_constant_call(const Expr& e, const ExprInfo& info,
                                const ConstantScope& scope, std::size_t& remaining) const {
        const auto& fn = *info.callee;
        ConstantScope parameters;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const auto slot = info.argument_slot(i);
            parameters.locals.emplace(fn.params[slot].name, fold_constant(e.args[i], scope, remaining));
        }
        ExprInfo value;
        try {
            value = fold_constant_body(fn.body, parameters, remaining);
        } catch (ConstantReturn& returned) {
            value = std::move(returned.value);
        }
        ExprInfo folded = info;
        folded.i32_literal = value.i32_literal;
        folded.i64_literal = value.i64_literal;
        folded.f32_literal = value.f32_literal;
        folded.unsigned_literal = value.unsigned_literal;
        folded.constant_scalar = std::move(value.constant_scalar);
        folded.explicit_nonfinite = value.explicit_nonfinite;
        return folded;
    }

    ExprInfo fold_constant_body(const std::vector<Statement>& body, ConstantScope& scope,
                                std::size_t& remaining) const {
        for (const auto& statement : body) {
            using S = Statement::Kind;
            auto value = statement.values.empty() ? ExprInfo{} : fold_constant(statement.values.front(), scope, remaining);
            if (statement.kind == S::Return) throw ConstantReturn{std::move(value)};
            if (statement.kind == S::Tail) return value;
            if (statement.kind == S::Let) scope.locals.emplace(statement.name, std::move(value));
        }
        return {};
    }

    static bool constant_compare(std::string_view op, const ExprInfo& left, const ExprInfo& right) {
        if (left.i32_literal) return compare_numbers(op, *left.i32_literal, *right.i32_literal);
        if (left.i64_literal) return compare_numbers(op, *left.i64_literal, *right.i64_literal);
        if (left.f32_literal) return compare_numbers(op, *left.f32_literal, *right.f32_literal);
        if (left.unsigned_literal) return compare_numbers(op, *left.unsigned_literal, *right.unsigned_literal);
        if (const auto* number = std::get_if<float>(&left.constant_scalar))
            return compare_numbers(op, *number, std::get<float>(right.constant_scalar));
        if (const auto* number = std::get_if<double>(&left.constant_scalar))
            return compare_numbers(op, *number, std::get<double>(right.constant_scalar));
        return (left.constant_scalar == right.constant_scalar) == (op == "==");
    }

    ExprInfo fold_constant(const Expr& e, const ConstantScope& scope, std::size_t& remaining) const {
        using K = Expr::Kind;
        if (remaining == 0) fail(e.pos, "E_TYPE", "constexpr evaluation exceeds 100000 expressions");
        --remaining;
        ExprInfo info = analysis_.exprs.at(&e);
        if (info.constant) {
            if (!info.constant->initializer)
                fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
            return info;
        }
        if (info.i32_literal || info.i64_literal || info.unsigned_literal || info.f32_literal || info.explicit_nonfinite) return info;
        if (e.kind == K::String) info.constant_scalar = e.text;
        else if (e.kind == K::CodeLiteral) info.constant_scalar = e.args.front().text;
        else if (e.kind == K::Boolean) info.constant_scalar = e.text == "true";
        else if (e.kind == K::Number) {
            if (info.type.kind == Kind::Float32) info.constant_scalar = info.number32;
            else info.constant_scalar = info.number;
        }
        else if (e.kind == K::Name) {
            if (const auto* value = scope.find(e.text)) return *value;
            fail(e.pos, "E_NAME", "unknown name in constant expression `" + e.text + "`");
        } else if (e.kind == K::Unit) {
            return info;
        } else if (e.kind == K::Call && info.callee) {
            return fold_constant_call(e, info, scope, remaining);
        } else if (e.kind == K::Block) {
            ConstantScope block{&scope, {}};
            return fold_constant_body(e.body, block, remaining);
        } else if (e.kind == K::If) {
            const auto condition = fold_constant(e.args.front(), scope, remaining);
            const std::size_t branch = std::get<bool>(condition.constant_scalar) ? 1 : 2;
            return branch < e.args.size() ? fold_constant(e.args[branch], scope, remaining) : info;
        } else if (e.kind == K::Return) {
            throw ConstantReturn{e.args.empty() ? ExprInfo{} : fold_constant(e.args.front(), scope, remaining)};
        } else if (constexpr_cast(e)) {
            const auto input = fold_constant(e.args.front(), scope, remaining);
            if (info.type.kind == Kind::Float32) {
                info.constant_scalar = input.unsigned_literal ? static_cast<float>(*input.unsigned_literal) :
                                                               std::get<float>(input.constant_scalar);
                info.explicit_nonfinite = input.explicit_nonfinite;
                return info;
            }
            if (info.type.kind == Kind::Number) {
                if (input.unsigned_literal) info.constant_scalar = static_cast<double>(*input.unsigned_literal);
                else if (input.i32_literal) info.constant_scalar = static_cast<double>(*input.i32_literal);
                else if (input.type.kind == Kind::Float32)
                    info.constant_scalar = static_cast<double>(std::get<float>(input.constant_scalar));
                else
                    info.constant_scalar = convert_unit_value(std::get<double>(input.constant_scalar),
                                                              info.number, info.offset);
            } else {
                try {
                    if (info.type.kind == Kind::Int64)
                        info.i64_literal = eval_i64_scale(*input.i64_literal, info.i64_scale, e.pos);
                    else
                        info.i32_literal = eval_i32_scale(*input.i32_literal, info.i32_scale, e.pos);
                } catch (const Diagnostic& diagnostic) {
                    fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in constant expression");
                }
            }
        } else if (e.kind == K::Unary || e.kind == K::Binary) {
            const auto left = fold_constant(e.args.front(), scope, remaining);
            const char op = e.text.front();
            const bool unary = e.kind == K::Unary;
            const auto eval_right = [&] { return fold_constant(e.args[1], scope, remaining); };
            if (!unary && is_comparison(e.text)) {
                info.constant_scalar = constant_compare(e.text, left, eval_right());
            } else if (info.type.kind == Kind::Bool) {
                const bool lhs = std::get<bool>(left.constant_scalar);
                if (unary) info.constant_scalar = !lhs;
                else if ((op == '&' && !lhs) || (op == '|' && lhs)) info.constant_scalar = lhs;
                else info.constant_scalar = std::get<bool>(eval_right().constant_scalar);
            } else if (info.type.kind == Kind::Int32) {
                try {
                    const auto lhs = *left.i32_literal;
                    if (!unary) info.i32_literal = eval_i32(op, lhs, *eval_right().i32_literal, e.pos);
                    else info.i32_literal = op == '-' ? eval_i32('-', 0, lhs, e.pos) : lhs;
                } catch (const Diagnostic& diagnostic) {
                    if (diagnostic.code != "E_RUNTIME") throw;
                    fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in const initializer");
                }
            } else if (info.type.kind == Kind::Int64) {
                try {
                    const auto lhs = *left.i64_literal;
                    if (!unary) info.i64_literal = eval_i64(op, lhs, *eval_right().i64_literal, e.pos);
                    else info.i64_literal = op == '-' ? eval_i64('-', 0, lhs, e.pos) : lhs;
                } catch (const Diagnostic& diagnostic) {
                    if (diagnostic.code != "E_RUNTIME") throw;
                    fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in const initializer");
                }
            } else if (info.type.kind == Kind::Float32) {
                const auto lhs = std::get<float>(left.constant_scalar);
                if (unary) info.constant_scalar = op == '-' ? -lhs : lhs;
                else {
                    const auto rhs = std::get<float>(eval_right().constant_scalar);
                    if (op == '/' && rhs == 0)
                        fail(e.pos, "E_TYPE", "division by zero in const initializer");
                    info.constant_scalar = float32_arithmetic(op, lhs, rhs);
                }
            } else {
                const auto lhs = std::get<double>(left.constant_scalar);
                if (unary) info.constant_scalar = op == '-' ? -lhs : lhs;
                else {
                    const auto rhs = std::get<double>(eval_right().constant_scalar);
                    if (op == '/' && rhs == 0)
                        fail(e.pos, "E_TYPE", "division by zero in const initializer");
                    info.constant_scalar = op == '+' ? lhs + rhs : op == '-' ? lhs - rhs :
                                           op == '*' ? lhs * rhs : lhs / rhs;
                }
            }
        } else {
            fail(e.pos, "E_TYPE", "const initializer requires a compile-time scalar expression");
        }
        if (const auto* number = std::get_if<double>(&info.constant_scalar); number && !std::isfinite(*number))
            fail(e.pos, "E_TYPE", "non-finite value in const initializer");
        if (const auto* number = std::get_if<float>(&info.constant_scalar); number && !std::isfinite(*number))
            fail(e.pos, "E_TYPE", "non-finite f32 value in const initializer");
        return info;
    }

    static GenericEnumKey generic_enum_key(const Type& payload, const StructInfo* error = nullptr) {
        const auto& leaf = leaf_type(payload);
        // 셀마다 위치가 다시 시작한다. 지역 명목 타입이나 좌표 표지는 같은 철자와
        // 행·열이더라도 선언의 식별자를 공유하지 않는다. 중첩 Result는 이미 intern한 타입을 참조한다.
        return {type_identity(payload), leaf.structure, leaf.frame.marker.get(), leaf.target.marker.get(), error};
    }

    static std::vector<GenericEnumKey> tuple_key(const std::vector<Type>& fields) {
        std::vector<GenericEnumKey> key;
        key.reserve(fields.size());
        for (const Type& field : fields) key.push_back(generic_enum_key(field));
        return key;
    }

    const StructInfo& tuple_type(std::vector<Type> fields, Position pos) const {
        const auto [entry, added] = analysis_.tuples.try_emplace(tuple_key(fields));
        auto& tuple = entry->second;
        if (!added) return tuple.info;
        tuple.declaration.pos = pos;
        tuple.declaration.name = "(";
        tuple.declaration.exported = true;
        tuple.info.decl = &tuple.declaration;
        tuple.info.tuple = true;
        tuple.info.fields = std::move(fields);
        bool ready = true;
        for (std::size_t i = 0; i < tuple.info.fields.size(); ++i) {
            const Type& field = tuple.info.fields[i];
            const std::string name = std::to_string(i);
            if (i) tuple.declaration.name += ", ";
            tuple.declaration.name += payload_spelling(field);
            tuple.declaration.fields.push_back({pos, name, {pos, payload_spelling(field)}, true});
            tuple.info.field_indices.emplace(name, i);
            const auto* structure = leaf_type(field).structure;
            ready &= !structure || structure->state == StructInfo::State::Ready;
        }
        tuple.declaration.name += tuple.info.fields.size() == 1 ? ",)" : ")";
        if (ready) {
            try { resolve_layout(tuple.info, 0); }
            catch (...) { analysis_.tuples.erase(entry); throw; }
        }
        return tuple.info;
    }

    static std::size_t type_comma(std::string_view args) {
        int depth = 0;
        for (std::size_t i = 0; i < args.size(); ++i) {
            const char ch = args[i];
            if (ch == ',' && depth == 0) return i;
            if (ch == '<' || ch == '[' || ch == '(') ++depth;
            if (ch == '>' || ch == ']' || ch == ')') --depth;
        }
        return args.npos;
    }

    const StructInfo* explicit_tuple(std::string_view args, Position pos) const {
        std::vector<Type> fields;
        while (!args.empty()) {
            const auto comma = type_comma(args);
            const Type field = scoped_type(args.substr(0, comma), pos);
            if (!storable_option_payload(field))
                fail(pos, "E_TYPE", "a tuple element must be a storable value type");
            fields.push_back(field);
            if (comma == args.npos) break;
            args.remove_prefix(comma + 1);
        }
        return &tuple_type(std::move(fields), pos);
    }

    // Result의 바깥 구분자만 찾는다. 안쪽 타입 인자와 단위의 표기를 보존한다.
    const StructInfo* explicit_result(std::string_view args, Position pos) const {
        const auto comma = type_comma(args);
        const Type success = scoped_type(args.substr(0, comma), pos);
        const Type error = comma == args.npos ? checked_error_type() :
            scoped_type(args.substr(comma + 1), pos);
        return explicit_result(success, error, pos);
    }

    const StructInfo* explicit_result(const Type& success, const Type& error, Position pos) const {
        if (error.kind != Kind::Struct || is_checked_result(error) || is_option(error) || is_arc(error) || error.structure->vector_element ||
            error.structure->tuple)
            fail(pos, "E_TYPE", "a Result error type must be a named struct or enum");
        const auto& leaf = leaf_type(success);
        if (leaf.text_view || leaf.kind == Kind::CellRef || leaf.kind == Kind::Closure || leaf.kind == Kind::TaskScope)
            fail(pos, "E_TYPE", "a Result success type must be a storable value or void");
        const bool builtin = error.structure == checked_error_type().structure;
        if (builtin && (success.kind == Kind::Void || success.kind == Kind::UInt8))
            return checked_result_type(success.kind == Kind::UInt8).structure;

        // 양쪽 페이로드 타입이 완성돼야 깊이·보호·소멸자 정보를 확정할 수 있다.
        const auto key = generic_enum_key(success, error.structure);
        if (const auto existing = analysis_.explicit_results.find(key); existing != analysis_.explicit_results.end())
            return &existing->second.info;
        const std::string shown = (success.owned_text ? "String" : type_text(success));
        const std::string name = "Result<" + shown + (builtin ? "" : ", " + type_text(error)) + ">";
        std::vector<std::pair<std::string, std::vector<Type>>> variants{
            {"Ok", success.kind == Kind::Void ? std::vector<Type>{} : std::vector<Type>{success}}, {"Err", {error}}};
        auto entry = analysis_.explicit_results.try_emplace(key, name, std::move(variants),
                                                             StructInfo::ResultKind::Concrete).first;
        auto& result = entry->second;
        result.decl.pos = pos;
        result.info.state = StructInfo::State::New;
        for (auto& variant : *result.decl.variants)
            for (Parameter& field : variant.fields) field.pos = pos;
        if ((!leaf.structure || leaf.structure->state == StructInfo::State::Ready) &&
            error.structure->state == StructInfo::State::Ready) {
            try {
                resolve_layout(result.info, 0);
            } catch (...) {
                analysis_.explicit_results.erase(entry);
                throw;
            }
        }
        return &result.info;
    }

    static bool storable_option_payload(const Type& payload) {
        const Type& leaf = leaf_type(payload);
        return leaf.kind != Kind::Void && leaf.kind != Kind::Never && leaf.kind != Kind::CellRef &&
            leaf.kind != Kind::Closure && leaf.kind != Kind::TaskScope && !leaf.text_view &&
            !leaf.shared_structure && !leaf.exclusive_structure && !unresolved_result(leaf);
    }

    const StructInfo& option_type(const Type& payload, Position pos) const {
        if (!storable_option_payload(payload))
            fail(pos, "E_TYPE", "an Option payload must be a storable value type");
        const Type& leaf = leaf_type(payload);
        const auto key = generic_enum_key(payload);
        if (const auto existing = analysis_.options.find(key); existing != analysis_.options.end())
            return existing->second.info;
        std::vector<std::pair<std::string, std::vector<Type>>> variants{{"Some", {payload}}, {"None", {}}};
        auto entry = analysis_.options.try_emplace(key, "Option<" + payload_spelling(payload) + ">", std::move(variants)).first;
        auto& option = entry->second;
        option.decl.pos = pos;
        option.decl.variants->front().fields.front().pos = pos;
        option.info.optional = true;
        option.info.state = StructInfo::State::New;
        if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) {
            try { resolve_layout(option.info, 0); }
            catch (...) {
                analysis_.options.erase(entry);
                throw;
            }
        }
        return option.info;
    }

    const StructInfo* vector_type(std::string_view spelling, Position pos) const {
        const Type element = scoped_type(spelling, pos);
        const bool scalar = element.kind == Kind::Number || element.kind == Kind::Bool ||
            widens_to_i64(element.kind) || (element.kind == Kind::Text && !element.text_view);
        const bool nominal_element = element.kind == Kind::Struct && !is_arc(element) &&
            !element.structure->vector_element && !element.structure->tuple &&
            !is_checked_result(element) && !is_option(element) && element.structure != checked_error_type().structure &&
            !(element.structure->coordinate_marker && element.structure->coordinate_marker->local);
        if (!scalar && !nominal_element)
            fail(pos, "E_TYPE", "Vec requires a scalar or a module-declared struct or enum element type");
        // 같은 타입을 가리키는 모듈 경로·별칭은 하나의 Vec를 공유한다. 원소가
        // 같은 철자의 다른 명목 선언이면 서로 다른 컨테이너가 된다.
        auto [entry, added] = analysis_.vectors.try_emplace(generic_enum_key(element));
        auto& vector = entry->second;
        if (added) {
            vector.declaration.pos = pos;
            vector.declaration.name = "Vec<" + (element.owned_text ? std::string("String") : type_text(element)) + ">";
            vector.declaration.exported = true;
            vector.info.decl = &vector.declaration;
            vector.info.vector_element = element;
        }
        if (!element.structure || element.structure->state == StructInfo::State::Ready) {
            try { resolve_layout(vector.info, 0); }
            catch (...) {
                if (added) analysis_.vectors.erase(entry);
                throw;
            }
        }
        return &vector.info;
    }

    const StructInfo& arc_type(const Type& payload, Position pos) const {
        if (!storable_option_payload(payload) || payload.shared_structure || payload.exclusive_structure)
            fail(pos, "E_TYPE", "an Arc payload must be a storable value type");
        const auto [entry, added] = analysis_.arcs.try_emplace(generic_enum_key(payload));
        auto& arc = entry->second;
        if (added) {
            arc.declaration.pos = pos;
            arc.declaration.name = "Arc<" + payload_spelling(payload) + ">";
            arc.declaration.exported = true;
            arc.declaration.fields.push_back({pos, "", {pos, payload_spelling(payload)}});
            arc.info.decl = &arc.declaration;
            arc.info.arc = true;
            arc.info.fields.push_back(payload);
        }
        const Type& leaf = leaf_type(payload);
        if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) resolve_layout(arc.info, 0);
        return arc.info;
    }

    const StructInfo& structure_instance(const StructInfo& origin, Type argument, Position pos) const {
        if (!storable_option_payload(argument))
            fail(pos, "E_TYPE", "a struct type argument must be a storable value type");
        const Structure& decl = *origin.decl;
        auto& instances = analysis_.structure_instances[&decl];
        auto key = generic_enum_key(argument);
        if (auto found = instances.find(key); found != instances.end()) {
            if (structures_collected_ && active_structure_instances_.empty()) resolve_layout(found->second, 0);
            return found->second;
        }
        if (active_structure_instances_.contains(&decl))
            fail(pos, "E_TYPE", "recursive generic struct fields in `" + decl.name + "`");
        if (active_structure_instances_.size() >= max_array_rank)
            fail(pos, "E_TYPE", "struct fields are nested too deeply");
        StructInfo info;
        info.decl = &decl;
        info.module = origin.module;
        info.type_argument = argument;
        active_structure_instances_.insert(&decl);
        try {
            const MethodTypeBinding binding{decl.type_parameter->name, std::move(argument)};
            const StructureFieldContext fields(*this, binding);
            collect_fields(info, decl.fields, decl.name);
        } catch (...) {
            active_structure_instances_.erase(&decl);
            throw;
        }
        active_structure_instances_.erase(&decl);
        auto& instance = instances.emplace(std::move(key), std::move(info)).first->second;
        if (structures_collected_ && active_structure_instances_.empty()) resolve_layout(instance, 0);
        return instance;
    }

    // 타입 표기 `Name` 또는 `한정자::Name`을 path가 있는 위치(pos.file)에서 해석한다. 사용자 타입이 아니면 nullptr.
    const StructInfo* nominal(const std::string& path, Position pos, TypeLookup lookup = TypeLookup::Ordinary) const {
        if (path.starts_with('(') && path.ends_with(')'))
            return explicit_tuple(std::string_view(path).substr(1, path.size() - 2), pos);
        if (path.starts_with("Result<") && path.ends_with('>'))
            return explicit_result(std::string_view(path).substr(7, path.size() - 8), pos);
        if (path.starts_with("Option<") && path.ends_with('>'))
            return &option_type(scoped_type(std::string_view(path).substr(7, path.size() - 8), pos), pos);
        if (path.starts_with("Vec<") && path.ends_with('>'))
            return vector_type(std::string_view(path).substr(4, path.size() - 5), pos);
        if (path.starts_with("Arc<") && path.ends_with('>'))
            return &arc_type(scoped_type(std::string_view(path).substr(4, path.size() - 5), pos), pos);
        if (const auto open = path.find('<'); open != path.npos && path.ends_with('>')) {
            auto base = path.substr(0, open);
            if (base.ends_with("::")) base.resize(base.size() - 2);
            if (base == "Point3" || base == "Affine" || base == "Phi" || base == "Channel" ||
                base == "Range" || base == "Cell") return nullptr;
            const auto* origin = nominal(base, pos, lookup);
            if (!origin) return nullptr;
            if (!origin->decl->type_parameter)
                fail(pos, "E_TYPE", "type `" + base + "` does not take a type argument");
            return &structure_instance(*origin, scoped_type(std::string_view(path).substr(open + 1, path.size() - open - 2), pos), pos);
        }
        const auto sep = path.find("::");
        if (sep == std::string::npos) {
            if (local_types_)
                if (const auto* local = local_types_->find(path)) return *local;
            const auto it = analysis_.structures.find(scoped_name(pos.file, path));
            if (it != analysis_.structures.end()) return &it->second;
            if (const auto* selected = selected_type(path, pos)) return selected;
            if (path == "Error") return checked_error_type().structure;
            if (path == "ParseError") return parse_error_type().structure;
            if (lookup == TypeLookup::CoordinateFrame && (path == "Lps" || path == "Ras")) return nullptr;
            // 내장 타입 이름이 아닌데 직접 가져온 모듈이 같은 이름을 공개하면 한정한 표기를 알려 준다.
            static const std::unordered_set<std::string_view> builtin = {
                "void", "f64", "f32", "i32", "Duration", "bool", "str", "String", "PatientId", "Range", "Channel", "Code", atomic_name};
            if (is_identifier(path) && !builtin.contains(path) && !is_live_handle_name(path)) {
                if (const std::string hint = imported_type_hint(pos.file, path); !hint.empty())
                    fail(pos, "E_NAME", "unknown type `" + path + "` in this file" + hint);
            }
            return nullptr;
        }
        const std::string qualifier = path.substr(0, sep), name = path.substr(sep + 2);
        if (!is_identifier(qualifier) || !is_identifier(name)) return nullptr;
        if (const StructInfo* info = foreign_type(qualifier, name, path, pos)) return info;
        if (is_builtin_namespace(qualifier)) return nullptr; // task::Priority 같은 내장 표기다.
        fail(pos, "E_NAME",
             "unknown type `" + path + "`; `" + qualifier + "` is not the qualifier of a module imported by this "
             "file; a type of another module needs " + direct_import_hint(qualifier, pos));
    }

    // 직접 가져온 모듈이 name이라는 공개 구조체·열거형을 내보내면 한정한 표기를 알려 준다. 비공개 타입과
    // 간접으로 연결된 모듈의 이름은 드러내지 않는다.
    std::string imported_type_hint(std::uint32_t file, const std::string& name) const {
        if (program_.modules.empty()) return {};
        std::string hint;
        for (const auto& [qualifier, target] : program_.modules.at(file).imports) {
            const auto it = analysis_.structures.find(member_key(target, name, LinkedExport::Kind::Type));
            if (it != analysis_.structures.end() && it->second.decl->exported)
                hint += (hint.empty() ? "; an imported module exports it as `" : "` or `") + qualifier + "::" + name;
        }
        return hint.empty() ? hint : hint + "`";
    }

    static bool is_identifier(std::string_view text) {
        return !text.empty() && std::ranges::all_of(text, is_word_char);
    }

    // 진단에서 file의 작성자가 이 타입을 쓰는 표기다. 직접 가져온 모듈의 타입은 한정자를 붙이고, 이 파일에서
    // 이름을 쓸 수 없는 타입은 정의 모듈의 전체 이름으로 쓴다.
    std::string spelled(const StructInfo& info, std::uint32_t file) const {
        const std::uint32_t owner = info.decl->pos.file;
        if (owner == file) return info.decl->name;
        if (!program_.modules.empty()) {
            for (const auto& [name, item] : program_.modules.at(file).selections)
                if (item.kind == LinkedExport::Kind::Type && item.owner == owner && item.member == info.decl->name)
                    return name;
            for (const auto& [qualifier, target] : program_.modules.at(file).imports)
                if (target == owner) return qualifier + "::" + info.decl->name;
            for (const auto& [qualifier, target] : program_.modules.at(file).imports)
                for (const auto& [name, item] : program_.modules.at(target).reexports)
                    if (item.kind == LinkedExport::Kind::Type && item.owner == owner && item.member == info.decl->name)
                        return qualifier + "::" + name;
        }
        return type_text(struct_type(info));
    }

    std::string module_of(const StructInfo& info) const {
        if (!info.module.empty()) return "module `" + info.module + "`";
        return program_.module_name.empty() ? std::string("the entry source") : "module `" + program_.module_name + "`";
    }

    // 다른 모듈의 비공개 구조체·열거형 값이 그 모듈 밖의 식에 나타나지 않게 한다. 배열은 원소 타입까지 본다.
    // 공개 구조체 안의 비공개 필드 타입은 그 구조체를 통째로 넘기는 일을 막지 않는다. 값이 그 타입으로
    // 드러나는 지점(다른 모듈의 함수 서명, 필드 읽기, 변형의 생성과 분해)에서만 부른다.
    void require_visible(const Type& type, Position at, const std::string& what) const {
        const Type& leaf = leaf_type(type);
        if (is_checked_result(leaf)) {
            require_visible(result_success_type(*leaf.structure), at, what);
            require_visible(result_error_type(*leaf.structure), at, what);
            return;
        }
        if (is_option(leaf)) {
            require_visible(option_payload(*leaf.structure), at, what);
            return;
        }
        const auto* structure = leaf.kind == Kind::Struct || leaf.kind == Kind::RangeValue ? leaf.structure : nullptr;
        if (structure && structure->tuple) {
            for (const Type& field : structure->fields) require_visible(field, at, what);
            return;
        }
        if (structure && structure->vector_element) {
            require_visible(*structure->vector_element, at, what);
            return;
        }
        if (structure && structure->arc) {
            require_visible(structure->fields.front(), at, what);
            return;
        }
        if (structure && structure->type_argument) require_visible(*structure->type_argument, at, what);
        if (leaf.kind == Kind::Point && leaf.frame.marker) {
            const CoordinateMarker& marker = *leaf.frame.marker;
            if (marker.local) {
                if (marker.file != at.file)
                    fail(at, "E_MODULE_PRIVATE", what + " exposes the block-local coordinate marker `" + marker.name + "`");
                return;
            }
            structure = &analysis_.structures.at(scoped_name(marker.file, marker.name));
        }
        if (!structure) return;
        const Structure& decl = *structure->decl;
        if (decl.exported || decl.pos.file == at.file) return;
        const std::string category = decl.range_type ? "type" : decl.variants ? "enum" : "struct";
        fail(at, "E_MODULE_PRIVATE",
             what + " exposes `" + type_text(type) + "`, whose " + category +
                 " is private to its module; the module must declare `export " + category + " " +
                 decl.name + "` or keep such values inside the module");
    }

    // 소멸자 호출 가능성을 셀 때는 배열의 원소 타입까지 내려간다. 길이가 0인 배열에는 실제로 해제할 원소가 없다.
    const std::vector<const Function*>* destructors_of(const Type& type) const {
        const Type* t = &type;
        while (t->kind == Kind::Array) {
            if (t->length == 0) return nullptr;
            t = t->element.get();
        }
        return t->kind == Kind::Struct ? &t->structure->destructors : nullptr;
    }

    void resolve_layout(StructInfo& info, int nesting) const {
        if (info.state == StructInfo::State::Ready) return;
        if (info.state == StructInfo::State::Resolving) {
            fail(info.decl->pos, "E_TYPE", "recursive by-value field in struct `" + info.decl->name + "`");
        }
        if (nesting >= max_array_rank) fail(info.decl->pos, "E_TYPE", "struct fields are nested too deeply");
        info.state = StructInfo::State::Resolving;
        struct LayoutAttempt {
            StructInfo& info;
            ~LayoutAttempt() {
                if (info.state == StructInfo::State::Ready) return;
                info.state = StructInfo::State::New;
                info.depth = 0;
                info.destructors.clear();
                info.protected_fields = false;
            }
        } attempt{info};
        info.depth = 1;
        std::unordered_set<const Function*> seen;
        if (info.decl->destructor) info.destructors.push_back(&*info.decl->destructor);
        const auto include = [&](const Type& field) {
            const Type& leaf = leaf_type(field);
            // Result의 변형 페이로드 경계도 추론한 Result와 같이 깊이에 포함한다.
            int levels = field.rank + 1 + (info.result_kind == StructInfo::ResultKind::Concrete || info.optional);
            if (leaf.kind == Kind::Struct) {
                const StructInfo& child = *leaf.structure;
                if (child.state != StructInfo::State::Ready) {
                    if (child.tuple) {
                        resolve_layout(analysis_.tuples.at(tuple_key(child.fields)).info, nesting + 1);
                    } else if (child.arc) {
                        resolve_layout(analysis_.arcs.at(generic_enum_key(child.fields.front())).info, nesting + 1);
                    } else if (child.vector_element) {
                        resolve_layout(analysis_.vectors.at(generic_enum_key(*child.vector_element)).info, nesting + 1);
                    } else if (is_checked_result(leaf)) {
                        const auto key = generic_enum_key(result_success_type(child), result_error_type(child).structure);
                        resolve_layout(analysis_.explicit_results.at(key).info, nesting + 1);
                    } else if (is_option(leaf)) {
                        resolve_layout(analysis_.options.at(generic_enum_key(option_payload(child))).info, nesting + 1);
                    } else if (child.type_argument) {
                        resolve_layout(analysis_.structure_instances.at(child.decl).at(generic_enum_key(*child.type_argument)), nesting + 1);
                    } else {
                        const Structure& decl = *child.decl;
                        resolve_layout(analysis_.structures.at(scoped_name(decl.pos.file, decl.name)), nesting + 1);
                    }
                }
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
        if (info.vector_element) include(*info.vector_element);
        for (const VariantInfo& variant : info.variants)
            for (const Type& field : variant.fields) include(field);
        info.state = StructInfo::State::Ready;
    }

    void collect_fields(FieldLayout& layout, const std::vector<Parameter>& fields, const std::string& name) const {
        for (const Parameter& field : fields) {
            if (!field.name.empty() && !layout.field_indices.emplace(field.name, layout.fields.size()).second)
                fail(field.pos, "E_NAME", "duplicate field `" + field.name + "` in `" + name + "`");
            Type type = resolve_type(field.type);
            if (type.kind == Kind::Void) fail(field.pos, "E_TYPE", "a field cannot have type void");
            layout.fields.push_back(std::move(type));
        }
    }

    static void require_user_structure_name(const std::string& name, Position pos) {
        static const std::unordered_set<std::string> builtin_names = {
            "void", "f64", "f32", "i32", "i64", "u8", "u16", "u32", "bool", "str", "String", "PatientId", "Point3", "Affine", "Phi",
            atomic_name, "Bytes", "TcpListener", "TcpStream", "Terminal", "StrMap"
        };
        if (builtin_names.contains(name))
            fail(pos, "E_NAME", "type `" + name + "` conflicts with a built-in type");
    }

    template<class Scalar>
    static RangeBounds<Scalar> checked_bounds(Scalar lower, Scalar upper, const Expr& interval) {
        const bool inclusive = is_inclusive_range(interval.text);
        if (lower > upper || (lower == upper && !inclusive))
            fail(interval.pos, "E_TYPE", "a range type must contain at least one value");
        return {lower, upper, inclusive};
    }

    static float parse_float32_bound(const Expr& e, const Type& base) {
        const bool signed_literal = e.kind == Expr::Kind::Unary && (e.text == "-" || e.text == "+");
        const Expr& literal = signed_literal ? e.args.front() : e;
        if (literal.kind != Expr::Kind::Number)
            fail(e.pos, "E_TYPE", "f32 range bounds must be finite numeric literals");
        if (!literal.unit.empty() && (!base.quantity || parse_unit(literal.unit, literal.pos) != base.unit))
            fail(literal.pos, "E_UNIT", "a range bound must use the base unit of " + type_text(base));
        const auto magnitude = parse_number<float>(literal.text);
        if (!magnitude || !std::isfinite(*magnitude))
            fail(e.pos, "E_TYPE", "f32 range bounds must be finite numeric literals");
        return signed_literal && e.text == "-" ? -*magnitude : *magnitude;
    }

    BoundedRange resolve_bounded_range(const RangeTypeDeclaration& declaration) const {
        const auto type = resolve_type(declaration.base);
        const auto& interval = declaration.interval;
        if (type.kind == Kind::Float32) {
            const auto lower = parse_float32_bound(interval.args[0], type);
            const auto upper = parse_float32_bound(interval.args[1], type);
            return {type, checked_bounds(lower, upper, interval)};
        }
        if (type.quantity || (type.kind != Kind::Int32 && type.kind != Kind::Int64 && !is_unsigned_integer(type.kind)))
            fail(declaration.base.pos, "E_TYPE", "a range type requires f32 or a bare i32, i64, u8, u16 or u32 base");
        const auto maximum = type.kind == Kind::Int32 ? std::numeric_limits<std::int32_t>::max() :
            is_unsigned_integer(type.kind) ? static_cast<std::int64_t>(unsigned_max(type.kind)) :
            std::numeric_limits<std::int64_t>::max();
        const auto bound = [&](const Expr& e) -> std::int64_t {
            const bool signed_literal = e.kind == Expr::Kind::Unary && (e.text == "-" || e.text == "+");
            const Expr& literal = signed_literal ? e.args.front() : e;
            const bool negative = signed_literal && e.text == "-";
            if (!is_bare_integer(literal))
                fail(e.pos, "E_TYPE", "range bounds must be integer literals");
            const auto magnitude = parse_integer_magnitude(literal.text);
            if (!magnitude || *magnitude > static_cast<std::uint64_t>(maximum) + negative ||
                (negative && is_unsigned_integer(type.kind) && *magnitude))
                fail(e.pos, "E_TYPE", "range bound is out of range for " + type_text(type));
            if (*magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                return std::numeric_limits<std::int64_t>::min();
            const auto value = static_cast<std::int64_t>(*magnitude);
            return negative ? -value : value;
        };
        const auto lower = bound(interval.args[0]);
        const auto upper = bound(interval.args[1]);
        return {type, checked_bounds(lower, upper, interval)};
    }

    void collect_structures() {
        for (const Structure& decl : program_.structures) {
            const bool document_listener = doc_omissions_ && decl.name == "TcpListener" && !decl.variants &&
                !decl.type_parameter && !program_.modules.empty() && program_.modules.at(decl.pos.file).document_fixture &&
                program_.modules.at(decl.pos.file).name == "std.net";
            if (!document_listener) require_user_structure_name(decl.name, decl.pos);
            if (decl.type_parameter) {
                static const std::unordered_set<std::string_view> generic_builtins = {
                    "Cell", "Channel", "Range", "Result", "Option", "Arc", "Vec"};
                if (generic_builtins.contains(decl.name))
                    fail(decl.pos, "E_NAME", "generic struct `" + decl.name + "` conflicts with a built-in type");
            }
            // 선언마다 표의 항목 하나가 타입 하나다. 다른 모듈은 `한정자::이름`으로 공개 타입만 가리킨다.
            auto [entry, inserted] = analysis_.structures.try_emplace(scoped_name(decl.pos.file, decl.name));
            if (!inserted) fail(decl.pos, "E_NAME", "type `" + decl.name + "` is declared twice");
            entry->second.decl = &decl;
            if (decl.pos.file != 0 && decl.pos.file < program_.modules.size())
                entry->second.module = program_.modules[decl.pos.file].name;
            if (program_.standard_geometry == decl.pos.file && (decl.name == "Lps" || decl.name == "Ras")) {
                entry->second.standard_frame = decl.name == "Lps" ? Frame::Lps : Frame::Ras;
            } else if (decl.marker && !decl.type_parameter) {
                const auto& owner = decl.pos.file == 0 ? program_.module_name : entry->second.module;
                entry->second.coordinate_marker = std::make_shared<CoordinateMarker>(
                    CoordinateMarker{owner + "::" + decl.name, decl.name, decl.pos.file});
            }
        }
        for (const Structure& decl : program_.structures) {
            StructInfo& info = analysis_.structures.at(scoped_name(decl.pos.file, decl.name));
            if (decl.type_parameter) {
                require_user_structure_name(decl.type_parameter->name, decl.type_parameter->pos);
                static const std::unordered_set<std::string_view> reserved = {
                    "_", "Cell", "Channel", "Range", "Result", "Option", "Arc", "Vec", "Error"};
                if (reserved.contains(decl.type_parameter->name))
                    fail(decl.type_parameter->pos, "E_NAME", "choose a struct type parameter distinct from built-in types");
                continue;
            }
            if (decl.range_type) info.bounded_range = resolve_bounded_range(*decl.range_type);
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
        structures_collected_ = true;
        for (auto& entry : analysis_.structures) {
            auto& info = entry.second;
            if (info.decl->type_parameter) continue;
            resolve_layout(info, 0);
            if (info.decl->destructor) {
                analysis_.signatures.emplace(&*info.decl->destructor,
                                             Signature{{struct_type(info)}, void_type()});
            }
        }
    }

    // 같은 AST 선언을 다시 검사해도 같은 명목 타입이 되어야 한다. 재검사에서는 이미 만든
    // 선언을 현재 이름 표에 넣고, 다른 선언의 같은 철자와는 합치지 않는다.
    void declare_local_structure(const Statement& statement, LocalTypes& scope) {
        const bool is_marker = !statement.omitted_structure_body && !statement.range_type;
        if (statement.omitted_structure_body && !doc_omissions_)
            fail(*statement.omitted_structure_body, "E_SYNTAX", "an omitted struct body is only allowed during documentation checks");
        require_user_structure_name(statement.name, statement.pos);
        if (scope.locals.contains(statement.name))
            fail(statement.pos, "E_NAME", std::string(is_marker ? "marker" : "struct") +
                 " `" + statement.name + "` is declared twice in this block");
        const auto range = statement.range_type ?
            std::optional{resolve_bounded_range(*statement.range_type)} : std::nullopt;
        const auto [definition, added] = local_declarations_.try_emplace(&statement, nullptr);
        if (!added) {
            scope.locals.emplace(statement.name, definition->second);
            return;
        }
        auto& marker = *analysis_.local_structures.emplace_back(std::make_unique<SyntheticStructure>());
        marker.declaration.pos = statement.pos;
        marker.declaration.name = statement.name;
        marker.declaration.marker = is_marker;
        marker.declaration.omitted_body = statement.omitted_structure_body;
        marker.declaration.range_type = statement.range_type;
        marker.info.bounded_range = range;
        const std::string& module = statement.pos.file == 0 ? program_.module_name :
                                    program_.modules.at(statement.pos.file).name;
        marker.info.decl = &marker.declaration;
        marker.info.module = module;
        marker.info.state = StructInfo::State::Ready;
        marker.info.depth = 1;
        if (is_marker) {
            const std::string identity = module + "::" + statement.name + "@" + position_text(statement.pos);
            if (marker_identities_ && !in_cell_) {
                const auto previous = marker_identities_->find(identity);
                if (previous != marker_identities_->end()) marker.info.coordinate_marker = previous->second;
            }
            if (!marker.info.coordinate_marker)
                marker.info.coordinate_marker = std::make_shared<CoordinateMarker>(CoordinateMarker{
                    identity, statement.name, statement.pos.file, true});
        }
        definition->second = &marker.info;
        scope.locals.emplace(statement.name, &marker.info);
    }

    void collect_signatures() {
        for (const Structure& decl : program_.structures) {
            for (const FieldName& derive : decl.derives) {
                if (derive.name != "Clone")
                    fail(derive.pos, "E_TYPE",
                         "unsupported derive `" + derive.name + "`; currently supported derive is `Clone`");
            }
        }

        for (const ConceptDecl& concept_decl : program_.concepts) {
            const std::string key = scoped_name(concept_decl.pos.file, concept_decl.name);
            if (!analysis_.concepts.emplace(key, &concept_decl).second)
                fail(concept_decl.pos, "E_NAME", "duplicate concept `" + concept_decl.name + "`");
        }

        for (const Function& fn : program_.functions) {
            if (fn.name == "assert") fail(fn.pos, "E_NAME", "`assert` is a built-in function; choose another name");
            // 가져온 모듈도 async fn을 선언하고 태스크 연산을 쓸 수 있다. 이름은 모듈마다 따로 있다(scoped_name).
            const auto existing = analysis_.functions.find(scoped_name(fn.pos.file, fn.name));
            if (existing != analysis_.functions.end()) {
                fail(fn.pos, "E_NAME",
                     "function `" + fn.name + "` is defined more than once (first definition at " +
                         position_text(existing->second->pos) + "); rename or remove one of them");
            }

            if (!fn.type_parameter) {
                collect_signature(fn);
            } else {
                static const std::unordered_set<std::string_view> reserved = {
                    "_", "void", "i32", "i64", "u8", "u16", "u32", "f64", "bool", "str", "String",
                    "PatientId", "Phi", "Range", "Cell", "Channel", "AtomicI32", "Point3", "Affine",
                    "Vec", "Arc", "Result", "Option", "Error"};
                if (reserved.contains(fn.type_parameter->name) || is_live_handle_name(fn.type_parameter->name))
                    fail(fn.type_parameter->pos, "E_NAME", "choose a method type parameter distinct from built-in types");
                if (fn.associated_type.empty()) {
                    const bool is_quantity = fn.type_bound && fn.type_bound->name == "Quantity";
                    const bool is_concept = fn.type_bound &&
                        analysis_.concepts.contains(scoped_name(fn.pos.file, fn.type_bound->name));
                    if (!fn.type_bound || (!is_quantity && !is_concept))
                        fail(fn.type_bound ? fn.type_bound->pos : fn.type_parameter->pos, "E_TYPE",
                             "free generic functions require a `Quantity` or declared concept bound");
                    const std::string& tp = fn.type_parameter->name;
                    if (std::ranges::none_of(fn.params, [&](const Parameter& parameter) {
                            return parameter.type.name == tp || parameter.type.name == "&" + tp;
                        }))
                        fail(fn.type_parameter->pos, "E_TYPE",
                             "a generic function requires at least one parameter of type `" + tp + "` or `&" + tp + "`");
                } else if (fn.type_bound) {
                    if (fn.type_bound->name != "Fn")
                        fail(fn.type_bound->pos, "E_TYPE", "only the reusable Fn callback bound is supported");
                    if (std::ranges::count_if(fn.params, [&](const Parameter& parameter) {
                            return parameter.type.name == fn.type_parameter->name;
                        }) != 1)
                        fail(fn.type_bound->pos, "E_TYPE", "a Fn method requires exactly one callback parameter of type `" +
                             fn.type_parameter->name + "`");
                    for (std::size_t i = 0; i < fn.defaults.size(); ++i)
                        if (fn.defaults[i] && fn.params[i].type.name == fn.type_parameter->name)
                            fail(fn.defaults[i]->pos, "E_TYPE", "a Fn callback parameter cannot have a default argument");
                }
            }
            analysis_.functions.emplace(scoped_name(fn.pos.file, fn.name), &fn);
        }

        for (const ImplDecl& impl_decl : program_.impls) {
            const auto concept_it = analysis_.concepts.find(scoped_name(impl_decl.pos.file, impl_decl.concept_name));
            if (concept_it == analysis_.concepts.end())
                fail(impl_decl.concept_pos, "E_NAME", "unknown concept `" + impl_decl.concept_name + "`");
            const auto target_it = analysis_.structures.find(scoped_name(impl_decl.pos.file, impl_decl.target_type));
            if (target_it == analysis_.structures.end())
                fail(impl_decl.target_pos, "E_NAME", "unknown type `" + impl_decl.target_type + "` in impl");
            const ConceptDecl& concept_decl = *concept_it->second;
            const StructInfo& target_info = target_it->second;
            for (const ConceptMethod& req : concept_decl.methods) {
                const auto fn_it = analysis_.functions.find(
                    scoped_name(impl_decl.pos.file, impl_decl.target_type + "::" + req.name));
                const bool declared_in_impl = std::ranges::find(impl_decl.method_names, req.name) !=
                    impl_decl.method_names.end();
                if (!declared_in_impl || fn_it == analysis_.functions.end()) {
                    fail(impl_decl.pos, "E_TYPE",
                         "impl `" + impl_decl.concept_name + "` for `" + impl_decl.target_type +
                             "` is missing required method `" + req.name + "`");
                }
                const Function& impl_fn = *fn_it->second;
                const Signature& impl_sig = analysis_.signatures.at(&impl_fn);
                const std::string actual_receiver = !impl_fn.has_receiver() ? "" :
                    impl_fn.mutable_receiver() ? "&mut self" :
                    impl_fn.borrowed_receiver() ? "&self" : "self";
                if (actual_receiver != req.receiver) {
                    fail(impl_fn.pos, "E_TYPE",
                         "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                             impl_decl.target_type + "` expects receiver `" + req.receiver + "` but got `" +
                             actual_receiver + "`");
                }
                const std::size_t expected_total = req.params.size() + (req.receiver.empty() ? 0 : 1);
                if (impl_sig.params.size() != expected_total) {
                    fail(impl_fn.pos, "E_TYPE",
                         "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                             impl_decl.target_type + "` expects " + std::to_string(expected_total) +
                             " parameter(s) but got " + std::to_string(impl_sig.params.size()));
                }
                const std::size_t offset = req.receiver.empty() ? 0 : 1;
                for (std::size_t i = 0; i < req.params.size(); ++i) {
                    const Type expected_param = resolve_type(req.params[i].type);
                    if (!same_type(expected_param, impl_sig.params[offset + i])) {
                        fail(impl_fn.params[offset + i].type.pos, "E_TYPE",
                             "parameter `" + impl_fn.params[offset + i].name + "` of method `" + req.name +
                                 "` in `impl " + impl_decl.concept_name + " for " + impl_decl.target_type +
                                 "` expects " + type_text(expected_param) + " but got " +
                                 type_text(impl_sig.params[offset + i]));
                    }
                }
                const Type expected_result = resolve_type(req.result);
                if (!same_type(expected_result, impl_sig.result)) {
                    fail(impl_fn.result.pos, "E_TYPE",
                         "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                             impl_decl.target_type + "` expects return type " + type_text(expected_result) +
                             " but got " + type_text(impl_sig.result));
                }
            }
            const auto key = std::pair{scoped_name(impl_decl.pos.file, impl_decl.concept_name), &target_info};
            if (!analysis_.concept_impls.emplace(key, &impl_decl).second)
                fail(impl_decl.pos, "E_TYPE",
                     "duplicate impl of `" + impl_decl.concept_name + "` for `" + impl_decl.target_type + "`");
        }
        for (const ExternFunction& ext : program_.extern_functions) {
            Signature sig;
            for (const Parameter& p : ext.params) sig.params.push_back(resolve_type(p.type));
            sig.result = resolve_type(ext.result);
            if (!extern_functions_.emplace(ext.name, sig).second)
                fail(ext.pos, "E_NAME", "duplicate extern \"C\" function `" + ext.name + "`");
            analysis_.extern_functions.emplace(ext.name, std::move(sig));
        }
    }

    // 서명은 호출 이름이 아니라 선언 주소에 연결한다. 블록마다 이름이 같거나 모듈 함수를
    // 가리는 함수도 각 선언 위치에서 해석한 매개변수 타입과 Result 추론 상태를 유지한다.
    void collect_signature(const Function& fn) {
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
            TypeRef type = param.type;
            const bool receiver = param.name == "self" && fn.borrowed_receiver();
            Type t;
            if (!receiver && is_live_handle_borrow(type.name)) {
                if (fn.is_async) fail(type.pos, "E_TYPE", "a resource borrow requires a synchronous function");
                t = simple_type(*live_handle_type(std::string_view(type.name).substr(5)));
            } else if (is_shared_cell_reference(type.name)) {
                if (fn.is_async) fail(type.pos, "E_TYPE", "a shared Cell parameter requires a synchronous function");
                t = cell_reference_type(type);
            } else if (receiver || is_shared_structure_parameter(type.name)) {
                const bool exclusive = receiver && fn.mutable_receiver();
                // 비동기 함수의 공유 구조체 매개변수는 호출한 자리에서 곧바로 기다리는 퓨처만 품을 수 있다(8.5의 1차).
                // 저장·반환·태스크 전달은 호출 지점에서 거부한다. 배타 수신자는 아직 동기 함수에만 허용한다.
                if (fn.is_async && exclusive)
                    fail(type.pos, "E_BORROW", "a mutable method receiver requires a synchronous function");
                type.name.erase(0, exclusive ? 5 : 1);
                t = resolve_type(type);
                if (!(t.kind == Kind::PatientId && !receiver) && (t.kind != Kind::Struct || is_enum(t))) {
                    fail(type.pos, "E_TYPE", "a shared structure parameter needs a named struct type");
                }
                t.shared_structure = true;
                t.exclusive_structure = exclusive;
            } else {
                t = resolve_type(type);
            }
            if (leaf_type(t).kind == Kind::Closure) {
                if (!fn.type_bound || type.name != fn.type_parameter->name || t.kind != Kind::Closure)
                    fail(type.pos, "E_TYPE", "a Fn callback may only be a direct parameter of a bounded method");
                t.shared_structure = true;
            }
            if (t.kind == Kind::Void) {
                fail(param.type.pos, "E_TYPE",
                     "parameter `" + param.name + "` of `" + fn.name +
                         "` cannot have type void; use a value type such as f64 or str");
            }
            sig.params.push_back(std::move(t));
        }
        if (compact(fn.result.name) == "Result<_>") {
            std::vector<std::pair<std::string, std::vector<Type>>> variants{{"Ok", {}}, {"Err", {checked_error_type()}}};
            auto result = analysis_.inferred_results.try_emplace(&fn, "Result<_>", std::move(variants),
                                                                StructInfo::ResultKind::Inferred).first;
            sig.result = struct_type(result->second.info);
        } else {
            sig.result = resolve_type(fn.result);
            if (leaf_type(sig.result).kind == Kind::Closure)
                fail(fn.result.pos, "E_TYPE", "a Fn callback cannot be returned from a method");
        }
        if (fn.is_constexpr) {
            if (!fn.contracts.empty() || !fn.defaults.empty())
                fail(fn.pos, "E_TYPE", "constexpr fn does not support contracts or default arguments");
            if (!fn.omitted_body && !constexpr_scalar(sig.result))
                fail(fn.result.pos, "E_TYPE", "constexpr fn requires a scalar result");
            for (std::size_t i = 0; i < sig.params.size(); ++i)
                if (!constexpr_scalar(sig.params[i]))
                    fail(fn.params[i].type.pos, "E_TYPE", "constexpr fn requires scalar parameters");
        }
        if (fn.is_test && (!sig.params.empty() || is_i32_quantity(sig.result) ||
                           (sig.result.kind != Kind::Void && sig.result.kind != Kind::Int32)))
            fail(fn.pos, "E_TYPE", "#[test] functions must take no parameters and return void or i32");
        analysis_.signatures.emplace(&fn, std::move(sig));
    }

    // 본문과 기본식을 검사하기 전에 이름을 넣어 자기 재귀를 허용한다. 뒤따르는 선언은
    // 아직 이름 표에 없으며, 호출되지 않는 지역 함수도 선언에 도달하면 검사한다.
    void declare_local_function(const Function& fn, LocalFunctions& names) try {
        if (current_function_->parameter_default || in_cell_)
            fail(fn.pos, "E_TYPE", "a local function declaration needs a function body");
        if (fn.omitted_body && !doc_omissions_)
            fail(*fn.omitted_body, "E_SYNTAX", "an omitted function body is only allowed during documentation checks");
        if (fn.name == "assert") fail(fn.pos, "E_NAME", "`assert` is a built-in function; choose another name");
        if (!names.locals.emplace(fn.name, &fn).second)
            fail(fn.pos, "E_NAME", "function `" + fn.name + "` is declared twice in this block");
        if (analysis_.signatures.contains(&fn)) return;
        collect_signature(fn);
        analysis_.local_functions.push_back(&fn);
        check_parameter_defaults(fn);
        if (analysis_.inferred_results.contains(&fn)) {
            infer_result(fn, fn.result.pos);
            return;
        }
        try { check_function_body(fn); }
        catch (const Diagnostic& diagnostic) {
            // 확인한 서명만 남기고 다음 문장을 검사한다. 인자 기본식·추론 실패나 다른 파일의
            // 오류로는 여기서 복구하지 않는다.
            if (prefix_diagnostics_.size() >= local_body_recovery_limit_ ||
                diagnostic_origin_ != &fn || diagnostic.pos.file != fn.pos.file) throw;
            prefix_diagnostics_.push_back(diagnostic);
            sort_body_diagnostics_ = true;
            diagnostic_origin_ = nullptr;
        }
    } catch (const Diagnostic&) {
        remember_diagnostic_origin(fn);
        throw;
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
        if (is_i32_quantity(sig.result) ||
            (sig.result.kind != Kind::Void && sig.result.kind != Kind::Int32 && !is_main_result(sig.result))) {
            fail(fn.result.pos, "E_TYPE",
                 "`main` must return void, i32 or Result<void> with the built-in Error type, got " + type_text(sig.result));
        }
        analysis_.main = &fn;
    }

    void check_parameter_defaults(const Function& fn) {
        if (fn.defaults.empty()) return;
        for (std::size_t i = 0; i < fn.defaults.size(); ++i) {
            if (!fn.defaults[i]) continue;
            check_default(*fn.defaults[i], fn, i, fn.defaults[i]->pos);
        }
    }

    // 기본식은 선언의 이름 공간에서 인자 없는 합성 함수로 검사한다. 슬롯 타입을 먼저
    // 고정하고 검사 중인 식을 별도로 표시해 생략 호출 사이의 순환을 이미 검사한 값과 구별한다.
    void check_default(const Function& value, const Function& owner, std::size_t slot, Position at) try {
        if (checking_defaults_.contains(&value))
            fail(at, "E_TYPE", "cyclic evaluation of " + value.name + "; supply an explicit argument in the default expression");
        if (analysis_.signatures.contains(&value)) return;
        const Type expected = analysis_.signatures.at(&owner).params[slot];
        if (expected.kind == Kind::CellRef || expected.shared_structure || is_live_handle_borrow(owner.params[slot].type.name))
            fail(value.pos, "E_TYPE", "a borrowed parameter cannot have a default argument");
        analysis_.signatures.emplace(&value, Signature{{}, expected});
        checking_defaults_.insert(&value);
        const FunctionBodyContext boundary(*this, value, false, owner.local);
        const Expr& expression = value.default_expression();
        const Type actual = check_expected(expression, Scope{}, expected);
        require_signature_type(expected, actual, expression.pos, value.name);
        if (actual.kind == Kind::Number) {
            using K = Expr::Kind;
            const Expr& magnitude = expression.kind == K::Unary && expression.text == "-" ? expression.args.front() : expression;
            if (magnitude.kind == K::Number && !std::isfinite(analysis_.exprs.at(&magnitude).number))
                fail(expression.pos, "E_TYPE", value.name + " must be a finite f64");
        }
        if (uses_owned_ || !analysis_.structures.empty())
            check_moves(value, move_queries());
        checking_defaults_.erase(&value);
    } catch (const Diagnostic&) {
        remember_diagnostic_origin(value);
        throw;
    }

    // -- 본문 -------------------------------------------------------------

    static const Expr& single_value(const Statement& st) {
        if (st.values.size() != 1) {
            fail(st.pos, "E_TYPE", "malformed statement: exactly one expression was expected");
        }
        return st.values.front();
    }

    // 문자열을 반환하는 피호출자는 그 결과의 대여 출처가 필요할 때 먼저 검사할 수 있다.
    // 검사 도중의 재귀 호출이나 문서에서 생략한 본문은 출처 미확인 상태로 남긴다.
    void check_function_body(const Function& fn) {
        if (fn.is_constexpr && !fn.omitted_body) {
            check_constant_call(fn, fn.pos);
            return;
        }
        if (analysis_.signatures.at(&fn).result.kind != Kind::Text) {
            check_body(fn);
            return;
        }
        if (!text_bodies_.try_emplace(&fn, false).second) return;
        check_body(fn);
        text_bodies_.at(&fn) = !fn.omitted_body;
    }

    void check_body(const Function& fn) try {
        const FunctionBodyContext boundary(*this, fn);
        const Signature& sig = analysis_.signatures.at(&fn);
        uses_owned_ = std::ranges::any_of(sig.params, [](const Type& type) {
            return is_owned(type) || type.shared_structure;
        });
        Scope scope;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            Type parameter = sig.params[i];
            if (fn.params[i].type.name == "&str")
                parameter.text_loans.push_back({TextLoan::Origin::Parameter, i, fn.params[i].pos, fn.params[i].name});
            scope.locals.emplace(fn.params[i].name, BindingType(std::move(parameter), false, fn.params[i].pos));
            if (!fn.name.starts_with('~') && !sig.params[i].shared_structure)
                note_drops(sig.params[i], fn.params[i].pos);
        }
        const bool inferred = analysis_.inferred_results.contains(&fn);
        const auto predicate = [&](const Contract& clause, const Scope& parameters) {
            Scope predicate_scope{&parameters, {}};
            if (!clause.binding.empty()) predicate_scope.locals.emplace(clause.binding, sig.result);
            check_predicate(clause.predicate, predicate_scope);
        };
        for (const Contract& clause : fn.contracts)
            if (!inferred || clause.kind == Contract::Kind::Pre) predicate(clause, scope);
        if (fn.omitted_body) {
            if (inferred)
                fail(fn.result.pos, "E_TYPE", "an omitted function body requires an explicit result type");
        } else {
            std::optional<Scope> post_scope;
            if (inferred && !fn.contracts.empty()) post_scope = scope;
            std::size_t checked_prefix = 0;
            Type result;
            const bool probing = &fn == probe_body_;
            if (probing) probe_phase_ = ProbePhase::Statements;
            try {
                result = check_statements(fn.body, scope, sig.result.kind == Kind::Int32, true,
                                          &sig.result, &checked_prefix);
            } catch (const Diagnostic&) {
                if (probing) probe_statement_ = checked_prefix;
                // 뒤 문장의 오류도 보존한다. 완전히 검사된 앞 문장에는 기존 이동 규칙을 적용한다.
                if (checked_prefix && (uses_owned_ || !analysis_.structures.empty())) {
                    try { check_moves(fn, move_queries(), checked_prefix); }
                    catch (const Diagnostic& earlier) { prefix_diagnostics_.insert(prefix_diagnostics_.begin(), earlier); }
                }
                throw;
            }
            if (probing) probe_phase_ = ProbePhase::AfterStatements;
            if (inferred && result.kind == Kind::Void && unresolved_result(sig.result)) finish_result(void_type(), fn.result.pos);
            if (unresolved_result(sig.result))
                fail(fn.result.pos, "E_TYPE", "cannot infer the success type of `Result<_>`; return an Ok value or write an explicit result type");
            if (result.kind == Kind::Void && sig.result.kind != Kind::Void &&
                !is_unit_result(sig.result)) {
                fail(fn.pos, "E_TYPE",
                     "`" + fn.name + "` must return " + type_text(sig.result) +
                         " but can reach the end without a value; add `return value;` or a final expression");
            }
            if (post_scope) for (const Contract& clause : fn.contracts)
                if (clause.kind == Contract::Kind::Post) predicate(clause, *post_scope);
        }
        if (&fn == probe_body_) probe_phase_ = ProbePhase::Moves;
        if (uses_owned_ || !analysis_.structures.empty()) {
            check_moves(fn, move_queries());
        }
    } catch (const Diagnostic&) {
        remember_diagnostic_origin(fn);
        throw;
    }

    void remember_diagnostic_origin(const Function& fn) {
        if (!diagnostic_origin_) diagnostic_origin_ = &fn;
    }

    static bool unresolved_result(const Type& type) {
        return is_checked_result(type) && type.structure->result_kind == StructInfo::ResultKind::Inferred;
    }

    static bool bare_result_variant(std::string_view name) { return name == "Ok" || name == "Err"; }

    struct ResultShadowing {
        bool ok;
        bool err;
        bool qualified_module;
        bool qualified_ok;
        bool qualified_err;

        void bind(std::string_view name) {
            if (name == "Ok") ok = true;
            if (name == "Err") err = true;
        }
        void bind(const Pattern& pattern) {
            if (pattern.kind == Pattern::Kind::Binding) bind(pattern.path);
            for (const PatternField& field : pattern.fields) bind(field.pattern);
        }
        bool hides(std::string_view name) const { return name == "Ok" ? ok : err; }
        bool hides_qualified(std::string_view name) const {
            return qualified_module || (name == "Result::Ok" ? qualified_ok : qualified_err);
        }
    };

    ResultShadowing result_shadowing(const Scope& scope, Position at) const {
        const auto visible = [&](const std::string& name) {
            const auto* selected = modules::selected_member(program_.modules, at.file, name);
            return scope.find(name) || (local_functions_ && local_functions_->find(name)) ||
                (selected && selected->kind == LinkedExport::Kind::Function) ||
                analysis_.functions.contains(scoped_name(at.file, name));
        };
        const bool qualified_module = linked_import("Result", at).has_value() || unloaded_import("Result");
        const StructInfo* owner = nullptr;
        if (!local_types_ || !local_types_->find("Result")) {
            const auto local = analysis_.structures.find(scoped_name(at.file, "Result"));
            owner = local == analysis_.structures.end() ? selected_type("Result", at) : &local->second;
        }
        const auto qualified = [&](const std::string& name) {
            return owner && (owner->decl->variants ||
                analysis_.functions.contains(scoped_name(owner->decl->pos.file, owner->decl->name + "::" + name)));
        };
        return {visible("Ok"), visible("Err"), qualified_module, qualified("Ok"), qualified("Err")};
    }

    // 다른 갈래의 구체 Result를 먼저 읽어야 생성자 페이로드에 타입을 줄 수 있다.
    // 분기 안에서 같은 이름을 선언하면 일반 호출을 생성자로 분류하지 않는다.
    static bool needs_result_context(const Expr& expression, ResultShadowing shadowing) {
        using K = Expr::Kind;
        if (expression.kind == K::Call) {
            if (expression.closure_invocation) return false;
            const std::string name = compact(expression.text);
            return ((name == "Result::Ok" || name == "Result::Err") && !shadowing.hides_qualified(name)) ||
                (bare_result_variant(name) && !shadowing.hides(name));
        }
        if (expression.kind == K::Block) {
            if (expression.body.empty() || expression.body.back().kind != Statement::Kind::Tail) return false;
            for (const Statement& statement : expression.body) {
                if (statement.kind == Statement::Kind::Let) shadowing.bind(statement.name);
                if (statement.kind == Statement::Kind::LocalFunction) shadowing.bind(statement.function->name);
                if (statement.kind == Statement::Kind::LetElse) shadowing.bind(statement.patterns.front());
                if (statement.kind == Statement::Kind::LocalStructure && statement.name == "Result")
                    shadowing.qualified_ok = shadowing.qualified_err = false;
            }
            return needs_result_context(single_value(expression.body.back()), shadowing);
        }
        if (expression.kind == K::If)
            return expression.args.size() == 3 && needs_result_context(expression.args[1], shadowing) &&
                needs_result_context(expression.args[2], shadowing);
        if (expression.kind == K::Match || expression.kind == K::IfLet)
            return !expression.implicit_else && !expression.arms.empty() &&
                std::ranges::all_of(expression.arms, [&](const MatchArm& arm) {
                    ResultShadowing inside = shadowing;
                    inside.bind(arm.patterns.front());
                    return needs_result_context(expression.args[arm.value], inside);
                });
        return false;
    }

    void infer_result_from(const Type& expected, const Type& actual, Position at) {
        if (!unresolved_result(expected) || !is_checked_result(actual) || unresolved_result(actual)) return;
        require_signature_type(result_error_type(*expected.structure), result_error_type(*actual.structure), at,
                               "inferred Result error type");
        finish_result(result_success_type(*actual.structure), at);
    }

    // 서명과 먼저 확인한 식이 같은 임시 Result를 가리킨다. 그 레이아웃을 제자리에서
    // 확정해야 이전 Err의 타입과 새 Ok 페이로드·소멸자 정보가 함께 유지된다.
    void finish_result(const Type& success, Position pos) {
        auto& result = analysis_.inferred_results.at(current_function_);
        const auto& leaf = leaf_type(success);
        if (success.kind == Kind::CellRef || success.kind == Kind::Closure || success.kind == Kind::TaskScope)
            fail(pos, "E_TYPE", "cannot return " + type_text(success) + " as a Result success value");
        if (success.kind != Kind::Void) {
            const int depth = success.rank + 2 + (leaf.kind == Kind::Struct ? leaf.structure->depth : 0);
            if (depth > max_array_rank) fail(pos, "E_TYPE", "Result success value is nested too deeply");
            result.info.depth = std::max(result.info.depth, depth);
            result.info.protected_fields |= is_protected(success);
            if (const auto* drops = destructors_of(success))
                result.info.destructors.insert(result.info.destructors.end(), drops->begin(), drops->end());
            auto& ok = result.decl.variants->front();
            ok.form = VariantForm::Tuple;
            ok.fields.resize(1);
            ok.fields.front().pos = pos;
            result.info.variants.front().fields.push_back(success);
        }
        const Type& error = result.info.variants.back().fields.front();
        result.decl.name = "Result<" + type_text(success) +
            (error.structure == checked_error_type().structure ? "" : ", " + type_text(error)) + ">";
        result.info.result_kind = StructInfo::ResultKind::Concrete;
    }

    enum class Inference { Checking, Complete, Failed };

    void infer_result(const Function& fn, Position at) try {
        auto [phase, added] = inference_.try_emplace(&fn, Inference::Checking);
        if (!added) {
            if (phase->second == Inference::Failed) fail(at, "E_TYPE", "cannot use the invalid inferred result of `" + fn.name + "`");
            if (phase->second == Inference::Checking && unresolved_result(analysis_.signatures.at(&fn).result))
                fail(at, "E_TYPE", "recursive result inference for `" + fn.name + "` requires an explicit result type");
            return;
        }
        try { check_body(fn); }
        catch (const Diagnostic&) { inference_.at(&fn) = Inference::Failed; throw; }
        inference_.at(&fn) = Inference::Complete;
    } catch (const Diagnostic&) {
        remember_diagnostic_origin(fn);
        throw;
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

    void note_call(const Function& callee, Position at, std::string display_name = {}) {
        if (in_cell_) restricted_calls_.push_back({at, &callee, "REPL call", display_name});
        // 콘솔 셀에는 호출자가 없다. 검사된 모듈의 효과 그래프를 셀 간에 유지한다.
        if (!in_cell_ && current_function_) callers_[&callee].push_back(current_function_);
        if (in_contract_) restricted_calls_.push_back({at, &callee, "contract predicate", std::move(display_name)});
    }

    void note_drops(const Type& type, Position at) {
        if (const auto* targets = destructors_of(type)) {
            for (const Function* dtor : *targets) note_call(*dtor, at);
        }
    }

    // 관찰 가능한 연산에서 거꾸로 추적한다. 이렇게 하면 상호 재귀 보조 함수와 전방 선언된
    // 보조 함수, 암묵적 소멸자의 간접 효과도 찾는다.
    void add_callees(Callers& callees) const {
        for (const auto& [callee, sources] : callers_)
            for (const auto* caller : sources) callees[caller].push_back(callee);
    }

    Effects module_effects(const Effects* loaded = nullptr) const {
        const auto with_loaded = [&](const FunctionSet& direct, FunctionSet Effects::*category) {
            if (!loaded) return reaching_callers(callers_, direct);
            FunctionSet known = loaded->*category;
            known.insert(direct.begin(), direct.end());
            return reaching_callers(callers_, known);
        };
        return {with_loaded(writes_output_, &Effects::output), with_loaded(reads_input_, &Effects::input),
                with_loaded(task_effects_, &Effects::tasks), with_loaded(live_io_effects_, &Effects::live_io),
                with_loaded(cell_writes_, &Effects::cell_writes), {}, {}};
    }

    void check_effects(const Effects* loaded_effects) {
        if (restricted_calls_.empty()) return;
        const bool reuse = loaded_effects && !uses_frozen_defaults_;
        const auto checked = reuse ? Effects{} : module_effects(loaded_effects);
        const auto& effects = reuse ? *loaded_effects : checked;
        // 문서에서 생략한 본문은 서명으로 호출을 검사할 수 있지만, 순수하다는 근거는 없다.
        // 호출 그래프로 미확인 효과를 전파해 술어와 CPU 작업에서 간접 호출도 검사한다.
        FunctionSet omitted_bodies;
        if (doc_omissions_) {
            for (const Function& fn : program_.functions)
                if (fn.omitted_body) omitted_bodies.insert(&fn);
            for (const Function* fn : analysis_.local_functions)
                if (fn->omitted_body) omitted_bodies.insert(fn);
        }
        const auto unknown_effects = reaching_callers(callers_, omitted_bodies);
        for (const auto& [pos, callee, context, name] : restricted_calls_) {
            const std::string target = std::string(context) + " calls `" + (name.empty() ? callee->name : name) + "`";
            const std::string who = target + ", which can ";
            if (effects.live_io.contains(callee)) fail(pos, "E_TYPE", who + "perform binary I/O");
            if (std::string_view(context) == "REPL call") continue;
            if (effects.output.contains(callee)) {
                fail(pos, "E_TYPE", who + "write output");
            }
            if (effects.input.contains(callee)) {
                fail(pos, "E_TYPE", who + "read input");
            }
            if (effects.cell_writes.contains(callee)) fail(pos, "E_TYPE", who + "modify a Cell");
            if (effects.tasks.contains(callee)) {
                fail(pos, "E_TYPE", who + "run tasks, create channels, access atomics or read the clock");
            }
            if (unknown_effects.contains(callee))
                fail(pos, "E_TYPE", target + ", whose effects cannot be verified because a function body is omitted");
        }
    }

    void check_return(Position pos, const std::vector<Expr>& values, const Scope& scope) {
        const Function& fn = *current_function_;
        const Signature& sig = analysis_.signatures.at(&fn);
        if (fn.parameter_default) fail(pos, "E_TYPE", "return cannot leave a parameter default expression");
        if (in_cell_) fail(pos, "E_TYPE", "return requires a function");
        if (in_closure_ && !fn.owned_future_body && !fn.annotated_move_closure) fail(pos, "E_TYPE", fn.local
            ? "use a tail expression to return a closure result"
            : "use a tail expression to return a move closure result");
        if (in_contract_) fail(pos, "E_TYPE", "a contract predicate cannot return from its enclosing function");
        if (scope_depth_ > 0) {
            fail(pos, "E_TYPE",
                 "`return` inside a `task::scope` or `task::timeout_at` body is not supported; "
                 "let the body finish and return after the awaited scope");
        }
        if (values.empty()) {
            if (fn.owned_future_body && sig.result.kind == Kind::Never) {
                analysis_.signatures.at(&fn).result = void_type();
            } else if (sig.result.kind != Kind::Void) {
                fail(pos, "E_TYPE", "bare `return;` in `" + fn.name + "`, which must return " +
                     type_text(sig.result) + "; return a value of that type");
            }
        } else if (fn.owned_future_body) {
            check_future_return(values.front(), scope, false);
        } else {
            const Expr& expr = values.front();
            const Type returned = check_expected(expr, scope, sig.result);
            require_function_result(fn, sig, returned, expr.pos);
        }
    }

    Type check_statements(const std::vector<Statement>& statements, Scope& scope,
                          bool want_i32, bool function_body = false,
                          const Type* expect = nullptr, std::size_t* checked_prefix = nullptr) {
        LocalDeclarations type_scope(local_types_);
        LocalDeclarations function_scope(local_functions_);
        const Function& fn = *current_function_;
        const Signature& sig = analysis_.signatures.at(&fn);
        bool exits = false;
        Type tail = void_type();
        for (const Statement& st : statements) {
            if (st.plaintext_allow) {
                const auto& allow = *st.plaintext_allow;
                const auto trimmed_non_empty = [](std::string_view s) {
                    return s.find_first_not_of(" \t\r\n") != std::string_view::npos;
                };
                if (!allow.has_risk || !trimmed_non_empty(allow.risk))
                    fail(allow.pos, "E_TYPE", "#[allow(plaintext)] requires a non-empty risk = \"...\" control ID");
                if (!allow.has_phi || (allow.phi != "plaintext-accepted" && allow.phi != "no-phi"))
                    fail(allow.pos, "E_PHI", "#[allow(plaintext)] requires phi = \"plaintext-accepted\" or \"no-phi\"");
            }
            Type value;
            switch (st.kind) {
            case Statement::Kind::LocalStructure:
                declare_local_structure(st, type_scope.names);
                break;
            case Statement::Kind::LocalFunction:
                declare_local_function(*st.function, function_scope.names);
                break;
            case Statement::Kind::Let:
                value = check_let(st, scope);
                track_binding_use(st, scope, st.name);
                break;
            case Statement::Kind::LetElse:
                value = check_pattern_let(st, scope);
                if (const auto* name = whole_binding_pattern(st, value))
                    track_binding_use(st, scope, name->path);
                break;
            case Statement::Kind::Expression:
                value = check_effect_statement(single_value(st), scope);
                break;
            case Statement::Kind::Return:
                check_return(st.pos, st.values, scope);
                value = simple_type(Kind::Never);
                break;
            case Statement::Kind::Tail: {
                const Expr& expr = single_value(st);
                if (function_body && fn.owned_future_body) {
                    tail = check_future_return(expr, scope, true);
                    break;
                }
                tail = check_expr(expr, scope, want_i32, expect);
                if (function_body && !(tail.kind == Kind::Void && (is_unit_result(sig.result) || unresolved_result(sig.result))))
                    require_function_result(fn, sig, tail, expr.pos);
                break;
            }
            }
            if (value.kind == Kind::Never) exits = true;
            if (checked_prefix) ++*checked_prefix;
        }
        for (const Statement& st : statements) check_binding_use(st, scope);
        return exits ? simple_type(Kind::Never) : tail;
    }

    static bool is_owned_future(const Type& type) {
        return type.kind == Kind::Struct && type.structure->owned_future;
    }

    static const Pattern* whole_binding_pattern(const Statement& st, const Type& type) {
        if ((!is_checked_result(type) && !is_owned_future(type)) ||
            !std::ranges::all_of(st.patterns, [](const Pattern& pattern) {
            return pattern.kind == Pattern::Kind::Binding;
        })) return nullptr;
        return &st.patterns.front();
    }

    static bool explicit_discard(const Statement& st) {
        return !st.is_mutable && st.annotation.name.empty() && st.values.size() == 1 &&
               st.patterns.size() == 1 && st.patterns.front().kind == Pattern::Kind::Wildcard;
    }

    void track_binding_use(const Statement& st, Scope& scope, const std::string& name) {
        auto& binding = scope.locals.at(name);
        if (!is_checked_result(binding) && !is_owned_future(binding)) return;
        // 문맥에 따라 블록을 다시 검사할 때도 같은 선언의 읽기 기록을 사용한다.
        binding.checked_use = &st;
        binding_uses_.try_emplace(&st, BindingUse::Unread);
        // 재대입 검사는 흐름을 따르는 이동 검사가 맡는다. 여기서는 대상 선언만 알린다.
        if (st.kind == Statement::Kind::Let && st.is_mutable)
            checked_vars_[&st] = is_checked_result(binding) ? MoveQueries::CheckedValue::Result
                                                            : MoveQueries::CheckedValue::Future;
    }

    void read_binding(const BindingType& binding) {
        if (binding.checked_use) binding_uses_.at(binding.checked_use) = BindingUse::Read;
    }

    void check_binding_use(const Statement& st, const Scope& scope) {
        const auto use = binding_uses_.find(&st);
        if (use == binding_uses_.end() || use->second != BindingUse::Unread) return;
        const bool patterned = st.kind == Statement::Kind::LetElse;
        const auto& name = patterned ? st.patterns.front().path : st.name;
        const auto pos = patterned ? st.patterns.front().pos : st.name_pos;
        const bool result = is_checked_result(scope.locals.at(name));
        const Diagnostic diagnostic{pos, "E_TYPE",
            std::string(result ? "unused Result" : "unused owned future") + " bound to `" + name +
            (result ? "`; handle it" : "`; await it") + " or bind it with `let _ =`", true};
        if (prefix_diagnostics_.size() >= local_body_recovery_limit_) throw diagnostic;
        prefix_diagnostics_.push_back(diagnostic);
        sort_body_diagnostics_ = true;
        use->second = BindingUse::Reported;
    }

    Type check_effect_statement(const Expr& e, const Scope& scope) {
        const Type value = check_expr(e, scope);
        if (is_checked_result(value))
            fail(e.pos, "E_TYPE", "unused Result; handle it or bind it with `let _ =`");
        if (is_owned_future(value))
            fail(e.pos, "E_TYPE", "unused owned future; await it or bind it with `let _ =`");
        return value;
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
            const bool discard_call = explicit_discard(st) &&
                                      (value.kind == Expr::Kind::Call || value.kind == Expr::Kind::Method);
            const Expr* previous = std::exchange(discarded_call_, discard_call ? &value : nullptr);
            Type type;
            try { type = check_expr(value, scope, want_i32); }
            catch (...) { discarded_call_ = previous; throw; }
            discarded_call_ = previous;
            if (type.kind == Kind::Void && !analysis_.exprs.at(&value).discarded_async_call)
                fail(value.pos, "E_TYPE", "`" + label + "` cannot bind a void value; the expression produces no result");
            return type;
        }
        Type bound = resolve_type(st.annotation);
        if (bound.kind == Kind::Void)
            fail(st.annotation.pos, "E_TYPE", "`" + label + "` cannot be annotated as void; use a value type");
        const Type actual = check_expected(value, scope, bound);
        require_assignable(bound, actual, value.pos, label);
        return bound.kind == Kind::Array || bound.kind == Kind::Text || st.is_mutable ? join_types(bound, actual) : bound;
    }

    static Type cell_reference_type(const TypeRef& ref) {
        if (ref.name != "&Cell<i32>") fail(ref.pos, "E_TYPE", "only &Cell<i32> is supported");
        return simple_type(Kind::CellRef);
    }

    static bool cell_address(const Expr& e) {
        return e.kind == Expr::Kind::Unary && e.text == "&";
    }

    static bool cell_alias(const Expr& e, const Scope& scope) {
        if (e.kind != Expr::Kind::Name) return false;
        const auto* binding = scope.find(e.text);
        return binding && binding->kind == Kind::CellRef && !binding->captured_cell;
    }

    bool cell_address(const Expr& e, const Scope& scope) {
        if (!cell_address(e)) return false;
        const Expr& owner = e.args.front();
        if (owner.kind == Expr::Kind::Name) capture_contextual_none(owner, scope);
        const auto* binding = owner.kind == Expr::Kind::Name ? scope.find(owner.text) : nullptr;
        return binding && (binding->kind == Kind::Cell || binding->captured_cell);
    }

    static std::size_t scope_level(const Scope& scope) {
        std::size_t depth = 0;
        for (const Scope* parent = scope.parent; parent; parent = parent->parent) ++depth;
        return depth;
    }

    // minimum_level은 지금 벗어나는 스코프의 깊이다. 블록 결과는 바깥에 살아 있는
    // 소유자를 계속 빌릴 수 있고, 함수 반환은 깊이 0부터 모든 지역 소유자를 확인한다.
    static void reject_local_text_escape(const Type& type, std::size_t minimum_level, Position pos) {
        for (const auto& loan : type.text_loans) {
            if (loan.origin == TextLoan::Origin::Local && loan.index >= minimum_level)
                fail(pos, "E_LIFETIME", "borrow of `" + loan.owner +
                     "` outlives its local String owner. Return an owned String or keep the borrow within its owner's scope");
        }
    }

    // 필드·원소·캡처 등에 넣으면 개별 대여 출처를 저장한 값의 수명에 맞춰 추적하지 않는다.
    // 대여한 값은 소유 복사가 필요하다. 리터럴이나 정적 문자열 뷰처럼 대여 출처가 없는 값은 허용한다.
    static void require_storable_text(const Type& type, Position pos) {
        if (!type.text_loans.empty())
            fail(pos, "E_BORROW", "a borrowed string cannot be stored here. Use String::from to make an owned copy");
    }

    static void borrow_vector_element(Type& type, const FieldName& binding, std::size_t level) {
        const Kind leaf = leaf_type(type).kind;
        if (leaf == Kind::Channel || leaf == Kind::Atomic)
            fail(binding.pos, "E_BORROW", "a shared Vec element cannot expose a mutable shared handle");
        if (type.owned_text) {
            type.owned_text = false;
            type.text_view = true;
            type.text_loans.push_back({TextLoan::Origin::Local, level, binding.pos, binding.name});
        } else if (is_owned(type)) {
            type.shared_structure = true;
        }
    }

    // String과 &str은 둘 다 Kind::Text다. 일반 대입 가능성만 확인하면 명시적인
    // 대여나 소유 복사가 필요한 변환까지 통과하므로 텍스트 표현도 대조한다.
    static void require_text_representation(const Type& expected, const Type& actual, Position pos) {
        const Type& want = leaf_type(expected);
        const Type& have = leaf_type(actual);
        if (want.text_view && have.owned_text)
            fail(pos, "E_TYPE", "an owned String needs an explicit borrow to use it as &str. Use &owner or keep the String type");
        if (want.owned_text && !have.text_loans.empty())
            fail(pos, "E_BORROW", "a borrowed string needs String::from to make an owned copy");
    }

    Type check_cell_reference(const Expr& e, const Scope& scope) {
        if (in_cell_) fail(e.pos, "E_TYPE", "shared Cell references are not supported at the prompt");
        if (cell_alias(e, scope)) return check_name(e, scope);
        if (!cell_address(e)) fail(e.pos, "E_TYPE", "expected &owner or the name of a shared Cell reference");
        const Expr& owner = e.args.front();
        if (owner.kind == Expr::Kind::Name) capture_contextual_none(owner, scope);
        const auto* binding = owner.kind == Expr::Kind::Name ? scope.find(owner.text) : nullptr;
        if (!binding || (binding->kind != Kind::Cell && !binding->captured_cell))
            fail(owner.pos, "E_TYPE", "a shared Cell reference needs a named Cell<i32> owner");
        check_name(owner, scope);
        return record(e, simple_type(Kind::CellRef));
    }

    Type check_shared_structure_argument(const Expr& e, const Scope& scope) {
        if (e.kind == Expr::Kind::Name) {
            Type type = check_name(e, scope, true);
            type.exclusive_structure = false;
            return type;
        }
        if (!cell_address(e))
            fail(e.pos, "E_BORROW", "a shared structure argument needs &owner or a shared parameter name");
        const auto& owner = e.args.front();
        const Expr& root = field_root(owner);
        if (root.kind != Expr::Kind::Name)
            fail(e.pos, "E_BORROW", "a shared structure argument needs &owner, a field of &owner or a shared parameter name");
        Type type = owner.kind == Expr::Kind::Name ? check_name(owner, scope, true) : check_expr(owner, scope);
        if (type.shared_structure && !type.exclusive_structure)
            fail(e.pos, "E_BORROW", "pass an already shared structure parameter by name");
        if (type.kind != Kind::PatientId && (type.kind != Kind::Struct || is_enum(type)))
            fail(owner.pos, "E_TYPE", "a shared structure reference needs a named struct owner");
        type.shared_structure = true;
        type.exclusive_structure = false;
        return record(e, type);
    }

    static const Expr& field_root(const Expr& e) {
        const Expr* root = &e;
        while (root->kind == Expr::Kind::Field) root = &root->args.front();
        return *root;
    }

    static const BindingType* place_binding(const Expr& e, const Scope& scope) {
        const Expr* root = &e;
        while (root->kind == Expr::Kind::Field || root->kind == Expr::Kind::Index)
            root = &root->args.front();
        return root->kind == Expr::Kind::Name ? scope.find(root->text) : nullptr;
    }

    static bool shared_structure_place(const Expr& e, const Scope& scope) {
        const auto* binding = place_binding(e, scope);
        return binding && binding->shared_structure;
    }

    const Function* receiver_method(const Type& type, const std::string& name) const {
        if (type.kind != Kind::Struct || is_enum(type)) return nullptr;
        const auto& decl = *type.structure->decl;
        const auto member = analysis_.functions.find(scoped_name(decl.pos.file, decl.name + "::" + name));
        if (member == analysis_.functions.end() || !member->second->has_receiver()) return nullptr;
        if (member->second->type_parameter) {
            const auto owner = analysis_.structures.find(scoped_name(decl.pos.file, decl.name));
            if (owner == analysis_.structures.end()) return nullptr;
            if (member->second->uses_receiver_type_parameter) {
                if (!type.structure->type_argument || owner->second.decl != type.structure->decl) return nullptr;
            } else if (&owner->second != type.structure) return nullptr;
        } else if (analysis_.signatures.at(member->second).params.front().structure != type.structure) return nullptr;
        return member->second;
    }

    // 인스턴스마다 표현식·지역 함수·기본식의 주소가 달라야 서로 다른 타입 검사가 겹치지 않는다.
    void bind_method_tree(Function& function, const MethodTypeBinding& binding) {
        analysis_.method_bindings.emplace(&function, &binding);
        for (auto& parameter_default : function.defaults) {
            if (!parameter_default) continue;
            auto clone = std::make_shared<Function>(*parameter_default);
            bind_method_tree(*clone, binding);
            parameter_default = std::move(clone);
        }
        for (auto& clause : function.contracts) bind_method_expr(clause.predicate, binding);
        bind_method_statements(function.body, binding);
    }

    void bind_method_expr(Expr& expr, const MethodTypeBinding& binding) {
        for (auto& child : expr.args) bind_method_expr(child, binding);
        bind_method_statements(expr.body, binding);
    }

    void bind_method_statements(std::vector<Statement>& statements, const MethodTypeBinding& binding) {
        for (auto& statement : statements) {
            if (statement.function) {
                auto clone = std::make_shared<Function>(*statement.function);
                bind_method_tree(*clone, binding);
                statement.function = std::move(clone);
            }
            for (auto& value : statement.values) bind_method_expr(value, binding);
        }
    }

    const Function& specialize_method(const Function& declaration, Type argument, Position call,
                                      bool definition_probe = false) {
        const auto key = generic_enum_key(argument);
        const MethodInstance* same = nullptr;
        for (const auto& existing : analysis_.method_instances) {
            if (existing->origin != &declaration) continue;
            if (existing->key == key) same = existing.get();
            else if (existing->checking) {
                // 시험 대상이 다른 타입 인자로 자기 자신을 다시 특수화하려 했다. 명시 타입 인자 없이 수신자의
                // 구체 타입으로도 일어나므로(`Node::<i32> { … }.count()`), 문장의 낱말로는 가를 수 없다.
                // 시험 타입에 따라 갈리는 실패라 남의 실패처럼 판정하지 않는다.
                if (probe_root_ && &declaration == probe_root_) probe_foreign_failure_ = true;
                fail(call, "E_TYPE", "recursive method specialization must reuse the same type argument");
            }
        }
        if (same) {
            if (same->failed) fail(call, "E_TYPE", "invalid specialization of `" + declaration.name + "`");
            return same->body;
        }
        auto& instance = *analysis_.method_instances.emplace_back(std::make_unique<MethodInstance>(
            MethodInstance{&declaration, key, {declaration.type_parameter->name, argument}, declaration}));
        auto& fn = instance.body;
        // 정의 지점 검사의 시험 특수화는 진단에 시험 타입 대신 선언의 타입 매개변수 이름을 쓴다.
        fn.name += "::<" + (definition_probe ? declaration.type_parameter->name : type_identity(argument)) + ">";
        fn.local = true; // 특수화는 MIR 호출자의 소스 판에 함께 고정한다.
        bind_method_tree(fn, instance.binding);
        if (definition_probe) probe_body_ = &fn;
        analysis_.local_functions.push_back(&fn);
        try {
            {
                FunctionBodyContext context(*this, fn);
                collect_signature(fn);
                check_parameter_defaults(fn);
            }
            if (analysis_.inferred_results.contains(&fn)) infer_result(fn, call);
            else check_function_body(fn);
        } catch (const Diagnostic&) {
            instance.checking = false;
            instance.failed = true;
            if (probe_root_ && &declaration != probe_root_) probe_foreign_failure_ = true;
            throw;
        }
        instance.checking = false;
        return fn;
    }

    const Function& specialize_explicit_method(const Function& declaration, const TypeRef& syntax, Position call) {
        Type argument = resolve_type(syntax); // 호출 모듈에서 해석한 타입으로 특수화한다.
        if (argument.kind != Kind::Void && !storable_option_payload(argument))
            fail(syntax.pos, "E_TYPE", "a method type argument must be a storable value type or void");
        return specialize_method(declaration, std::move(argument), call);
    }

    // 02 §2.7은 제네릭 본문을 정의하는 지점에서 검사한다. 시제품의 타입 매개변수에는 컨셉 제약이 없어서
    // `T`에 닿는 연산의 허용 여부는 정의만으로 정할 수 없다. 그래서 한 번도 특수화하지 않은 메서드만 시험
    // 타입으로 특수화해 보고, 실패한 곳이 타입 매개변수에 닿지 않는 최상위 문장일 때만 그 진단을 보고한다.
    // 그 진단이 어떤 `T`로 특수화해도 같은 자리에서 난다는 것은 두 전제에 기댄다. 검사기는 문장을 앞에서부터
    // 한 번 검사하고, 문장이 `T`에 기대는 길은 낱말·명시 타입 인자·결과 자리(추론 결과 포함)와 시험 대상 자신의
    // 재특수화(아래 specialize_method에서 따로 막는다)뿐이다. 코드 읽기와 대조로 확인했고 증명하지는 않았다.
    // 특수화한 메서드는 특수화 검사가 이미 본문을 보았으므로 다시 보지 않는다(같은 진단을 두 번 내지 않는다).
    bool unspecialized_generic_method(const Function& fn) const {
        if (!fn.type_parameter || fn.type_bound) return false; // Fn 콜백은 클로저 타입이 있어야 특수화한다.
        return std::ranges::none_of(analysis_.method_instances,
                                    [&](const auto& instance) { return instance->origin == &fn; });
    }

    // 문장이 적은 식별자 낱말을 모두 모은다. 타입 표기·경로·필드·패턴·지역 함수와 클로저 안까지 본다.
    // 더 많이 모으면 덜 보고할 뿐이므로 문자열 리터럴의 낱말도 그대로 넣는다.
    struct Mentions {
        std::unordered_set<std::string> names;
        bool returns = false;       // return·`?`·`?.`·꼬리 식처럼 함수 결과 타입을 쓰는 자리가 있다.
        bool type_argument = false; // 명시 타입 인자로 제네릭 메서드를 부른다(자기 자신의 재특수화도 여기다).
    };

    static void mention_text(std::string_view text, Mentions& m) {
        const auto word = [&](std::size_t at) {
            return at < text.size() && (std::isalnum(static_cast<unsigned char>(text[at])) || text[at] == '_');
        };
        for (std::size_t i = 0; i < text.size();) {
            if (!word(i)) {
                ++i;
                continue;
            }
            std::size_t end = i;
            while (word(end)) ++end;
            m.names.emplace(text.substr(i, end - i));
            i = end;
        }
    }

    static void mention_pattern(const Pattern& pattern, Mentions& m) {
        mention_text(pattern.path, m);
        for (const auto& field : pattern.fields) {
            mention_text(field.field.name, m);
            mention_pattern(field.pattern, m);
        }
    }

    static void mention_expr(const Expr& e, Mentions& m) {
        using K = Expr::Kind;
        if (e.kind == K::Return || e.kind == K::Propagate || e.kind == K::OptionalChain) m.returns = true;
        if (e.method_type_argument) {
            m.type_argument = true;
            mention_text(e.method_type_argument->name, m);
        }
        mention_text(e.text, m);
        mention_text(e.unit, m);
        mention_text(e.closure_result.name, m);
        for (const auto& field : e.fields) mention_text(field.name, m);
        for (const auto& label : e.argument_labels) mention_text(label.name, m);
        for (const auto& parameter : e.params) {
            mention_text(parameter.name, m);
            mention_text(parameter.type.name, m);
        }
        for (const auto& arm : e.arms)
            for (const auto& pattern : arm.patterns) mention_pattern(pattern, m);
        for (const auto& argument : e.args) mention_expr(argument, m);
        for (const auto& statement : e.body) mention_statement(statement, m);
    }

    static void mention_function(const Function& fn, Mentions& m) {
        mention_text(fn.name, m);
        for (const auto& parameter : fn.params) {
            mention_text(parameter.name, m);
            mention_text(parameter.type.name, m);
        }
        mention_text(fn.result.name, m);
        for (const auto& statement : fn.body) mention_statement(statement, m);
        for (const auto& clause : fn.contracts) {
            mention_text(clause.binding, m);
            mention_expr(clause.predicate, m);
        }
        for (const auto& parameter_default : fn.defaults)
            if (parameter_default) mention_function(*parameter_default, m);
    }

    static void mention_statement(const Statement& st, Mentions& m) {
        if (st.kind == Statement::Kind::Return || st.kind == Statement::Kind::Tail) m.returns = true;
        mention_text(st.name, m);
        mention_text(st.annotation.name, m);
        for (const auto& value : st.values) mention_expr(value, m);
        for (const auto& pattern : st.patterns) mention_pattern(pattern, m);
        if (st.function) mention_function(*st.function, m);
        if (st.range_type) {
            mention_text(st.range_type->base.name, m);
            mention_expr(st.range_type->interval, m);
        }
    }

    // 타입 매개변수에 닿는 이름은 그 매개변수와, 타입 표기에 그것을 쓰는 매개변수(제네릭 구조체 메서드의
    // `self`도 `Box<T>`처럼 적힌다)다. 이런 이름을 적거나, 타입 인자로 제네릭 메서드를 부르거나, 결과 타입이
    // 닿을 때 결과 자리를 쓰는 문장은 닿는 문장이다. 닿는 문장이 적은 이름은 모두 닿는 이름이 된다(그 문장이
    // 값·이동·대여 상태를 바꿀 수 있다). 타입 인자 없는 `Box`나 `Self`는 어떤 `T`에서도 오류라 따로 두지 않는다.
    struct DefinitionTaint {
        std::vector<bool> statements; // 본문의 최상위 문장마다
        std::unordered_set<std::string> names;
        bool result = false;
        bool contracts = false;
    };

    static bool touches(const Mentions& used, const std::unordered_set<std::string>& names) {
        return std::ranges::any_of(used.names, [&](const std::string& name) { return names.contains(name); });
    }

    static DefinitionTaint definition_taint(const Function& fn) {
        DefinitionTaint taint;
        taint.names = {fn.type_parameter->name};
        for (const auto& parameter : fn.params) {
            Mentions type;
            mention_text(parameter.type.name, type);
            if (touches(type, taint.names)) taint.names.insert(parameter.name);
        }
        Mentions result;
        mention_text(fn.result.name, result);
        // 추론하는 결과 타입(`Result<_>`)은 표기에 `T`가 없어도 추론된 성공 타입이 `T`일 수 있다.
        taint.result = touches(result, taint.names) || result.names.contains("_");
        for (const auto& statement : fn.body) {
            Mentions m;
            mention_statement(statement, m);
            const bool tainted = m.type_argument || (taint.result && m.returns) || touches(m, taint.names);
            taint.statements.push_back(tainted);
            if (tainted) taint.names.insert(m.names.begin(), m.names.end());
        }
        Mentions contracts;
        for (const auto& clause : fn.contracts) {
            mention_text(clause.binding, contracts);
            mention_expr(clause.predicate, contracts);
        }
        taint.contracts = contracts.type_argument || touches(contracts, taint.names);
        return taint;
    }

    bool top_level_origin() const {
        if (!diagnostic_origin_) return false;
        for (const Function& fn : program_.functions)
            if (&fn == diagnostic_origin_) return true;
        for (const Structure& structure : program_.structures)
            if (structure.destructor && &*structure.destructor == diagnostic_origin_) return true;
        return false;
    }

    // 시험 특수화는 버리는 분석에서 만든다. 지금 분석의 특수화·인스턴스·지역 함수 목록에 남지 않으므로
    // MIR 변환과 실행기는 이 검사의 영향을 받지 않는다. 보고할 진단이 없으면 비어 있다.
    std::optional<Diagnostic> probe_generic_definition(const Function& fn, Type argument,
                                                       const DefinitionTaint& taint) const {
        Analysis scratch;
        Checker checker(program_, scratch, marker_identities_, compiled_cell_);
        checker.doc_omissions_ = doc_omissions_;
        checker.probe_root_ = &fn;
        try {
            checker.collect_declarations();
            checker.specialize_method(fn, std::move(argument), fn.pos, true);
            return std::nullopt;
        } catch (const Diagnostic& diagnostic) {
            // 다른 함수의 본문(다른 제네릭 메서드의 특수화, 지연 검사한 최상위 함수)에서 난 오류는 그 함수의 몫이다.
            if (checker.probe_foreign_failure_ || checker.top_level_origin()) return std::nullopt;
            switch (checker.probe_phase_) {
            case ProbePhase::Statements: {
                const std::size_t at = checker.probe_statement_;
                if (at < fn.body.size()) {
                    if (taint.statements[at]) return std::nullopt;
                    return diagnostic;
                }
                // 모든 문장을 지난 뒤의 미사용 바인딩 진단이다. 그 이름을 적은 문장이 모두 닿지 않아야 한다.
                if (!diagnostic.unused_binding) return std::nullopt;
                for (const Statement& st : fn.body) {
                    const bool patterned = st.kind == Statement::Kind::LetElse;
                    if (st.kind != Statement::Kind::Let && !patterned) continue;
                    const auto& name = patterned ? st.patterns.front().path : st.name;
                    const Position pos = patterned ? st.patterns.front().pos : st.name_pos;
                    if (pos != diagnostic.pos) continue;
                    if (taint.names.contains(name)) return std::nullopt;
                    return diagnostic;
                }
                return std::nullopt;
            }
            case ProbePhase::AfterStatements:
                // 결과 타입 누락처럼 본문 전체에 걸린 진단이다. 본문 전체가 닿지 않을 때만 보고한다.
                if (std::ranges::none_of(taint.statements, std::identity{}) && !taint.result && !taint.contracts)
                    return diagnostic;
                return std::nullopt;
            case ProbePhase::Before:
            case ProbePhase::Moves:
                // 서명·기본식·진입 조건과 이동 검사는 `T`의 타입과 복사 여부에 기댈 수 있어 보고하지 않는다.
                return std::nullopt;
            }
            return std::nullopt;
        }
    }

    void check_generic_definition(const Function& fn) {
        const DefinitionTaint taint = definition_taint(fn);
        // 복사 가능한 두 스칼라와 이동 전용 소유 문자열이다. 시험 타입이 닿는 문장을 통과해야 그 뒤 문장에
        // 이르므로 여럿을 쓴다. 보고하는 진단은 `T`와 무관하므로 어느 시험 타입에서 얻어도 같다.
        const Type probes[] = {simple_type(Kind::Int32), simple_type(Kind::Bool), owned_string_type()};
        for (const Type& argument : probes)
            if (auto diagnostic = probe_generic_definition(fn, argument, taint)) throw *diagnostic;
    }

    struct CaptureUse {
        FieldName use;
        bool borrows = false;
    };

    struct AsyncMemberDiagnostic {
        Position pos;
        const char* code = nullptr;
        std::string message;
    };

    static bool borrowed_live_capture(const BindingType& binding, const Function& function) {
        return is_live_handle(binding.kind) && std::ranges::any_of(function.params, [&](const Parameter& parameter) {
            return parameter.pos == binding.position && is_live_handle_borrow(parameter.type.name);
        });
    }

    bool borrowed_async_capture(const BindingType& binding) const {
        return binding.shared_structure || binding.text_view || !binding.text_loans.empty() ||
            !is_owned(binding) || borrowed_live_capture(binding, *current_function_);
    }

    static bool text_observer(const std::string& path) {
        return path == "text::field" || path == "text::field_count" || path == "text::byte_len" ||
            path == "text::contains_only" || path == "text::trim" || path == "text::contains" ||
            path == "text::starts_with" || path == "text::ends_with" || path == "text::replace" ||
            path == "text::parse_i32_ok" || path == "text::parse_i32" ||
            path == "text::parse_i64_ok" || path == "text::parse_i64";
    }

    bool borrows_call_arguments(const Expr& call) const {
        const std::string path = compact(call.text);
        if (!(text_observer(path) || path == "io::println" || path == "log::info" ||
              path == "trace::audit" || path == "String::from")) return false;
        if (associated_callee(path, call.pos)) return false;
        const auto* owner = enum_owner(path, call.pos);
        if (owner && owner->variant_indices.contains(variant_name(path))) return false;
        return path != "String::from" || (!owner && !imported_module("String", path, call.pos));
    }

    // 비동기 클로저의 캡처 사전 분류에서 캡처한 값에 없는 필드·메서드 접근을 소유 캡처로 오분류하지 않기 위한
    // 판별이다(ANO-011). `check_field`·`check_method`와 같은 위치·코드·문구를 만든다.
    std::optional<AsyncMemberDiagnostic> async_missing_member(const Expr& e, const Type& receiver) const {
        if (e.kind == Expr::Kind::Field) {
            if (receiver.kind != Kind::Struct) return std::nullopt;
            const auto& structure = *receiver.structure;
            const bool numbered = !e.text.empty() && is_integer_literal(e.text);
            if (numbered && !structure.tuple)
                return AsyncMemberDiagnostic{e.pos, "E_TYPE", "a numbered field needs a tuple, got " + type_text(receiver)};
            if (structure.field_indices.contains(field_key(e.text))) return std::nullopt;
            if (structure.decl->omitted_body)
                return AsyncMemberDiagnostic{e.pos, "E_DOC_FRAGMENT",
                    "field `" + e.text + "` of struct `" + spelled(structure, e.pos.file) +
                    "` needs its omitted declaration. Declare the field or mark the document example as a fragment"};
            return AsyncMemberDiagnostic{e.pos, "E_NAME",
                "`" + spelled(structure, e.pos.file) + "` has no field `" + e.text + "`"};
        }
        if (e.kind != Expr::Kind::Method) return std::nullopt;
        if (receiver.kind == Kind::TaskScope || receiver.kind == Kind::Never || is_protected(receiver))
            return std::nullopt;
        const std::string& name = e.text;
        if (is_arc(receiver) && name == "clone" && !e.method_type_argument) return std::nullopt;
        if (receiver_method(arc_receiver_type(receiver), name)) return std::nullopt;
        if (e.method_type_argument)
            return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no generic method `." + name + "()`"};
        if ((receiver.kind == Kind::Number && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite")) ||
            (receiver.kind == Kind::Struct && receiver.structure->vector_element &&
             (name == "len" || name == "push" || name == "remove" || name == "retain")) ||
            (receiver.kind == Kind::Channel && (name == "send" || name == "recv")) ||
            (receiver.kind == Kind::Atomic && (name == "load" || name == "store")) ||
            ((receiver.kind == Kind::Cell || receiver.kind == Kind::CellRef) && (name == "get" || name == "set")) ||
            receiver.kind == Kind::CellRef)
            return std::nullopt;
        if (receiver.shared_structure)
            return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no shared method `." + name + "()`"};
        if (program_.doc_prelude && receiver.kind == Kind::Struct &&
            receiver.structure->decl->pos.file == *program_.doc_prelude) {
            const auto* doc_member = modules::selected_member(program_.modules, e.pos.file, name);
            if (doc_member && doc_member->kind == LinkedExport::Kind::Function && doc_member->owner == *program_.doc_prelude)
                return std::nullopt;
        }
        if (name == "clone" || name == "into" || (name == "len" && receiver.kind == Kind::Array) ||
            (name == "distance" && receiver.kind == Kind::Point))
            return std::nullopt;
        return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no method `." + name + "()`"};
    }

    // 가려지지 않은 바깥 이름의 첫 사용 순서는 숨은 매개변수의 순서가 된다.
    // let의 초기식은 새 이름을 등록하기 전에 검사하고, 매치와 조건의 패턴은 해당 갈래에만 적용한다.
    std::vector<CaptureUse> closure_free_names(const Expr& closure, const Scope& outer,
                                               std::vector<AsyncMemberDiagnostic>* unresolved = nullptr) {
        std::vector<CaptureUse> names;
        std::unordered_map<std::string, std::size_t> seen;
        struct LocalNames {
            std::unordered_set<std::string> values;
            std::unordered_set<std::string> functions;
        };
        std::vector<LocalNames> locals(1);
        for (const auto& param : closure.params) locals.back().values.insert(param.name);
        const auto bind_pattern = [&](const auto& self, const Pattern& pattern) -> void {
            if (pattern.kind == Pattern::Kind::Binding) locals.back().values.insert(pattern.path);
            for (const auto& field : pattern.fields) self(self, field.pattern);
        };
        const auto is_local_value = [&](const std::string& name) {
            return std::any_of(locals.begin(), locals.end(), [&](const auto& scope_names) {
                return scope_names.values.contains(name);
            });
        };
        const auto place_type = [&](const auto& self, const Expr& e) -> const Type* {
            if (e.kind == Expr::Kind::Name) return is_local_value(e.text) ? nullptr : outer.find(e.text);
            if (e.kind != Expr::Kind::Field && e.kind != Expr::Kind::Index) return nullptr;
            const Type* base = self(self, e.args.front());
            if (!base) return nullptr;
            if (e.kind == Expr::Kind::Index) return base->element.get();
            if (base->kind != Kind::Struct) return nullptr;
            const auto field = base->structure->field_indices.find(field_key(e.text));
            return field == base->structure->field_indices.end() ? nullptr : &base->structure->fields[field->second];
        };
        std::function<void(const Expr&, bool)> expression;
        bool inside_future = closure.kind == Expr::Kind::AsyncMove;
        const auto statements = [&](const std::vector<Statement>& block) {
            for (const auto& st : block) {
                for (const auto& value : st.values) expression(value, false);
                if (st.kind == Statement::Kind::Let) locals.back().values.insert(st.name);
                if (st.kind == Statement::Kind::LetElse)
                    bind_pattern(bind_pattern, st.patterns.front());
                if (st.kind == Statement::Kind::LocalFunction)
                    locals.back().functions.insert(st.function->name);
            }
        };
        expression = [&](const Expr& e, bool borrowed) {
            if (e.kind == Expr::Kind::MoveClosure || e.kind == Expr::Kind::Closure || e.closure_invocation) {
                if (!inside_future)
                    fail(e.pos, "E_TYPE", e.kind == Expr::Kind::MoveClosure && closure.kind == Expr::Kind::MoveClosure
                         ? "a move closure cannot be nested inside another move closure"
                         : "a closure cannot be nested inside another closure");
                for (const auto& arg : e.args) expression(arg, false);
                locals.emplace_back();
                for (const auto& param : e.params) locals.back().values.insert(param.name);
                statements(e.body);
                locals.pop_back();
                return;
            }
            if (const auto* captured = outer.find(e.text);
                captured && (e.kind == Expr::Kind::Name ||
                             (e.kind == Expr::Kind::Call && captured->kind == Kind::Closure)) &&
                std::none_of(locals.begin(), locals.end(), [&](const auto& names) {
                    return names.values.contains(e.text) ||
                           (e.kind == Expr::Kind::Call && names.functions.contains(e.text));
                })) {
                const bool borrows = closure.closure_async && (borrowed || borrowed_async_capture(*captured));
                const auto [entry, inserted] = seen.emplace(e.text, names.size());
                if (inserted) names.push_back({{e.pos, e.text}, borrows});
                else names[entry->second].borrows &= borrows;
            }
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                bool borrow_arg = false;
                if (closure.closure_async) {
                    borrow_arg = e.kind == Expr::Kind::Format ||
                        (e.kind == Expr::Kind::Binary && is_comparison(e.text)) ||
                        (e.kind == Expr::Kind::Call && borrows_call_arguments(e));
                    if (e.update_base && i + 1 == e.args.size()) {
                        if (const Type* base = place_type(place_type, e.args[i]); base && base->kind == Kind::Struct) {
                            const auto& structure = *base->structure;
                            borrow_arg = true;
                            for (std::size_t field = 0; field < structure.fields.size(); ++field) {
                                if (is_owned(structure.fields[field]) &&
                                    std::ranges::find(e.fields, structure.decl->fields[field].name, &FieldName::name) == e.fields.end()) {
                                    borrow_arg = false;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (closure.closure_async && i == 0) {
                    if (unresolved && (e.kind == Expr::Kind::Field || e.kind == Expr::Kind::Method)) {
                        if (const Type* receiver = place_type(place_type, e.args.front())) {
                            if (auto missing = async_missing_member(e, *receiver)) {
                                unresolved->push_back(std::move(*missing));
                                continue;
                            }
                        }
                    }
                    borrow_arg |= (e.kind == Expr::Kind::Unary && e.text == "&") || e.kind == Expr::Kind::Assign;
                    if (e.kind == Expr::Kind::Field || e.kind == Expr::Kind::Index) {
                        const Type* selected = place_type(place_type, e);
                        borrow_arg = borrowed || (selected && !is_owned(*selected));
                    } else if (e.kind == Expr::Kind::Method) {
                        if (const Type* receiver = place_type(place_type, e.args.front())) {
                            const auto* method = receiver_method(arc_receiver_type(*receiver), e.text);
                            borrow_arg = method ? method->borrowed_receiver() :
                                (is_arc(*receiver) && e.text == "clone") ||
                                (receiver->kind == Kind::Text && e.text == "clone") ||
                                (receiver->kind == Kind::Cell && (e.text == "get" || e.text == "set")) ||
                                (receiver->kind == Kind::Array && e.text == "len") ||
                                (receiver->kind == Kind::Struct && receiver->structure->vector_element &&
                                 (e.text == "len" || e.text == "push" || e.text == "remove" || e.text == "retain"));
                        }
                    }
                }
                const auto arm = std::find_if(e.arms.begin(), e.arms.end(), [&](const MatchArm& arm) {
                    return arm.value == i || arm.guard == i;
                });
                const bool task_binder = (e.kind == Expr::Kind::Scope || e.kind == Expr::Kind::Timeout) &&
                    i + 1 == e.args.size();
                if (task_binder || arm != e.arms.end()) {
                    locals.emplace_back();
                    if (task_binder) locals.back().values.insert(e.text);
                    else bind_pattern(bind_pattern, arm->patterns.front());
                    expression(e.args[i], borrow_arg);
                    locals.pop_back();
                } else {
                    expression(e.args[i], borrow_arg);
                }
            }
            if (!e.body.empty()) {
                locals.emplace_back();
                const bool previous = std::exchange(inside_future, inside_future || e.kind == Expr::Kind::AsyncMove);
                statements(e.body);
                inside_future = previous;
                locals.pop_back();
            }
        };
        statements(closure.body);
        return names;
    }

    [[noreturn]] static void reject_async_capture(Position pos, const std::string& name, bool borrows) {
        if (borrows)
            fail(pos, "E_BORROW", "an async closure cannot capture a borrow of `" + name + "`");
        fail(pos, "E_TYPE", "capturing owned value `" + name + "` in an async closure is not supported");
    }

    void check_async_captures(const Expr& closure, const Scope& outer) {
        std::vector<AsyncMemberDiagnostic> unresolved;
        const auto captures = closure_free_names(closure, outer, &unresolved);
        for (const auto& capture : captures)
            if (capture.borrows) reject_async_capture(closure.pos, capture.use.name, true);
        if (!unresolved.empty()) {
            const auto& member = unresolved.front();
            fail(member.pos, member.code, member.message);
        }
        if (!captures.empty()) reject_async_capture(closure.pos, captures.front().use.name, false);
    }

    // move 클로저가 받은 Cell은 호출마다 숨은 매개변수로 공유 대여한다. 일반 클로저는
    // 캡처 없이 검사하며, 즉시 호출에서만 실제 인자의 타입으로 생략한 매개변수 타입을 채운다.
    void add_closure_capture(ClosureCaptureContext& context, Signature& signature, const FieldName& use) {
        if (!context.moving)
            fail(use.pos, "E_BORROW", "a non-capturing closure cannot capture `" + use.name +
                "`; pass it as a parameter");
        const auto& source = *context.outer.find(use.name);
        const bool future = context.future_parent != nullptr;
        if (future && (!source.text_loans.empty() || source.text_view ||
                       source.shared_structure || source.exclusive_structure || source.kind == Kind::CellRef ||
                       source.kind == Kind::TaskScope || borrowed_live_capture(source, *context.future_parent)))
            fail(context.closure.body.pos, "E_BORROW", "an async move block cannot capture a borrow of `" + use.name + "`");
        require_storable_text(source, use.pos);
        if (!future && source.kind == Kind::Struct && (source.shared_structure || source.exclusive_structure))
            fail(use.pos, "E_BORROW", "a move closure must own its captured structure");
        const bool owned = future ? is_owned(source) : source.kind == Kind::Cell || source.kind == Kind::Struct;
        if (future && !storable_option_payload(source))
            fail(context.closure.body.pos, "E_TYPE", "an async move block cannot capture " + type_text(source));
        if (!future && !owned && source.kind != Kind::Int32 && source.kind != Kind::Bool)
            fail(use.pos, "E_TYPE", "a move closure cannot capture " + type_text(source) +
                 "; supported captures are owned Cell<i32>, Arc<T>, i32, bool and owned structures");
        read_binding(source);
        const bool borrowed_cell = source.kind == Kind::Cell && !future;
        Type param = borrowed_cell ? simple_type(Kind::CellRef) : static_cast<const Type&>(source);
        if (!future && is_arc(source)) {
            if (source.shared_structure)
                fail(use.pos, "E_BORROW", "a move closure must own its captured Arc handle");
            param.shared_structure = true;
        }
        auto& closure = context.closure;
        const auto insertion = closure.captures.size();
        closure.captures.push_back({use.name, owned});
        closure.body.params.insert(closure.body.params.begin() + insertion, {use.pos, use.name, {use.pos, type_text(param)}});
        signature.params.insert(signature.params.begin() + insertion, param);
        if (!future) {
            closure.environment.info.fields.push_back(source);
            closure.environment.declaration.fields.push_back({use.pos, use.name, {use.pos, type_text(source)}});
        }
        // 이동한 값의 제자리 변경은 바깥 이름을 바꾸지 않는다. 배타성은 새 클로저의 var에서 얻는다.
        const bool mutable_capture = !future && source.kind == Kind::Struct && !is_arc(source);
        auto& local = context.locals.locals.emplace(use.name, BindingType(param, mutable_capture)).first->second;
        local.closure_capture = !future;
        local.captured_cell = borrowed_cell;
    }

    // None이 실제 변형이면 구문상의 바인딩은 사라진다. 바깥 값을 정말로 읽는
    // 지점에서만 캡처를 추가하며, 일반 바인딩이면 기존 어휘 스코프가 우선한다.
    void capture_contextual_none(const Expr& e, const Scope& scope) {
        if (!closure_captures_ || e.text != "None" || scope.find(e.text)) return;
        if (e.kind == Expr::Kind::Name) capture_contextual_none(*closure_captures_, {e.pos, e.text});
        else if (e.kind == Expr::Kind::Call) {
            const auto* outer = closure_captures_->outer.find(e.text);
            if (outer && outer->kind == Kind::Closure) capture_contextual_none(*closure_captures_, {e.pos, e.text});
        }
    }

    void capture_contextual_none(ClosureCaptureContext& context, const FieldName& use) {
        if (!context.outer.find(use.name) && context.enclosing) capture_contextual_none(*context.enclosing, use);
        const auto* outer = context.outer.find(use.name);
        if (!outer || context.locals.find(use.name)) return;
        const auto& function = context.closure.body;
        if (function.is_async && !context.future_parent) {
            const bool borrows = outer->shared_structure || outer->text_view || !outer->text_loans.empty() ||
                !is_owned(*outer) || borrowed_live_capture(*outer, function);
            reject_async_capture(function.pos, use.name, borrows);
        }
        add_closure_capture(context, analysis_.signatures.at(&function), use);
    }

    void start_future_result(const Type& error, Position at) {
        const Function& fn = *current_function_;
        auto& signature = analysis_.signatures.at(&fn);
        if (!fn.owned_future_body || signature.result.kind != Kind::Never) return;
        auto& result = analysis_.inferred_results.try_emplace(&fn, "Result<_>",
            std::vector<std::pair<std::string, std::vector<Type>>>{{"Ok", {}}, {"Err", {error}}},
            StructInfo::ResultKind::Inferred).first->second;
        result.decl.pos = at;
        result.info.protected_fields = is_protected(error);
        if (const auto* drops = destructors_of(error)) result.info.destructors = *drops;
        signature.result = struct_type(result.info);
    }

    Type check_future_return(const Expr& e, const Scope& scope, bool tail) {
        const Function& fn = *current_function_;
        auto& signature = analysis_.signatures.at(&fn);
        if (signature.result.kind == Kind::Never && needs_result_context(e, result_shadowing(scope, e.pos)))
            start_future_result(checked_error_type(), e.pos);
        const Type returned = signature.result.kind == Kind::Never
            ? check_expr(e, scope) : check_expected(e, scope, signature.result);
        if (returned.kind == Kind::Never) return returned;
        if (signature.result.kind == Kind::Never) {
            reject_local_text_escape(returned, 0, e.pos);
            signature.result = returned;
        } else if (!(tail && returned.kind == Kind::Void &&
                     (is_unit_result(signature.result) || unresolved_result(signature.result)))) {
            require_function_result(fn, signature, returned, e.pos);
        }
        return returned;
    }

    Type check_async_move(const Expr& e, const Scope& outer) {
        if (current_function_->parameter_default || in_cell_)
            fail(e.pos, "E_TYPE", "an async move block requires a function body");
        auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
        auto& fn = closure.body;
        fn.pos = e.pos;
        fn.name = "<async-move@" + position_text(e.pos) + ">";
        fn.result = {e.pos, "void"};
        fn.is_async = fn.local = fn.owned_future_body = true;
        fn.body = e.body;
        Signature signature;
        signature.result = simple_type(Kind::Never); // 아직 반환형을 결정하지 않았다.
        Scope captured;
        Scope locals{&captured, {}};
        ClosureCaptureContext captures{closure, outer, captured, true, current_function_, closure_captures_};
        for (const auto& use : closure_free_names(e, outer))
            add_closure_capture(captures, signature, use.use);
        auto& checked = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
        {
            FunctionBodyContext boundary(*this, fn, true);
            closure_captures_ = &captures;
            const Type body = check_statements(fn.body, locals, false, true);
            if (checked.result.kind == Kind::Never) checked.result = void_type();
            if (unresolved_result(checked.result)) finish_result(void_type(), e.pos);
            if (body.kind == Kind::Void && checked.result.kind != Kind::Void && !is_unit_result(checked.result))
                fail(e.pos, "E_TYPE", "the async move block can reach its end without a result");
            for (const auto& param : checked.params) note_drops(param, fn.pos);
            check_moves(fn, move_queries());
        }
        auto& storage = closure.future.emplace();
        closure.future_result = checked.result;
        storage.declaration.pos = e.pos;
        storage.declaration.name = fn.name;
        storage.declaration.fields = fn.params;
        storage.info.decl = &storage.declaration;
        storage.info.state = StructInfo::State::Ready;
        storage.info.owned_future = &closure;
        storage.info.fields = checked.params;
        for (const auto& param : checked.params) {
            storage.info.protected_fields |= is_protected(param);
            const auto& leaf = leaf_type(param);
            storage.info.depth = std::max(storage.info.depth, param.rank + 1 +
                (leaf.kind == Kind::Struct ? leaf.structure->depth : 0));
            if (const auto* drops = destructors_of(param))
                storage.info.destructors.insert(storage.info.destructors.end(), drops->begin(), drops->end());
        }
        if (storage.info.depth > max_array_rank)
            fail(e.pos, "E_TYPE", "async move capture storage is nested too deeply");
        note_drops(struct_type(storage.info), e.pos);
        ExprInfo info;
        info.type = struct_type(storage.info);
        info.closure = &closure;
        return record(e, std::move(info));
    }

    static void reject_omitted_closure(const Expr& e) {
        if (e.omitted_block)
            fail(*e.omitted_block, "E_SYNTAX", "an omitted closure body is only allowed as a task scope body");
    }

    const ClosureInfo& check_closure(const Expr& e, const Scope& outer, const Type* retain_element = nullptr) {
        reject_omitted_closure(e);
        const bool moving = e.kind == Expr::Kind::MoveClosure;
        if (current_function_->parameter_default)
            fail(e.pos, "E_TYPE", moving ? "a parameter default expression cannot define a move closure"
                                        : "a parameter default expression cannot define a closure");
        if (in_cell_) fail(e.pos, "E_TYPE", "a closure requires a function body");
        if (e.closure_async) check_async_captures(e, outer);
        if (e.closure_invocation)
            require_arity(e, "closure", e.params.size(), e.args.size());
        auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
        auto& fn = closure.body;
        fn.pos = e.pos;
        fn.result = retain_element ? TypeRef{e.pos, "bool"} :
            e.closure_result.name.empty() ? TypeRef{e.pos, "void"} : e.closure_result;
        fn.name = std::string(moving ? "<move@" : e.closure_async ? "<async-closure@" : "<closure@") +
                  std::to_string(e.pos.line) + ":" + std::to_string(e.pos.column) + ">";
        closure.environment.declaration.pos = e.pos;
        closure.environment.declaration.name = fn.name;
        closure.environment.info.decl = &closure.environment.declaration;
        closure.environment.info.state = StructInfo::State::Ready;
        fn.local = !moving;
        fn.is_async = e.closure_async;
        fn.annotated_move_closure = moving && !e.closure_result.name.empty();
        fn.body = e.body;
        Signature signature;
        Scope captured;
        Scope scope{&captured, {}};
        ClosureCaptureContext capture_context{closure, outer, captured, moving};
        if (!e.closure_async)
            for (const auto& use : closure_free_names(e, outer))
                add_closure_capture(capture_context, signature, use.use);
        for (std::size_t i = 0; i < e.params.size(); ++i) {
            Parameter p = e.params[i];
            Type param;
            if (retain_element) {
                param = *retain_element;
                borrow_vector_element(param, {p.pos, p.name}, 0);
                if (!p.type.name.empty()) {
                    Type annotated;
                    if (param.shared_structure && is_shared_structure_parameter(p.type.name)) {
                        annotated = resolve_type({p.type.pos, p.type.name.substr(1)});
                        annotated.shared_structure = true;
                    } else {
                        annotated = resolve_type(p.type);
                    }
                    require_signature_type(param, annotated, p.type.pos, "Vec.retain predicate parameter");
                }
                p.type = {p.pos, type_text(param)};
            } else if (p.type.name.empty()) {
                if (!e.closure_invocation)
                    fail(p.pos, "E_TYPE", "closure parameter `" + p.name + "` needs a type annotation");
                if (e.closure_async && (cell_address(e.args[i]) || cell_alias(e.args[i], outer)))
                    fail(e.args[i].pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
                param = check_expr(e.args[i], outer);
                if (!param.text_loans.empty())
                    fail(e.args[i].pos, "E_BORROW", "a borrowed string cannot be passed to a closure");
                if (param.kind == Kind::Never)
                    fail(p.pos, "E_TYPE", "cannot infer a closure parameter type from an argument that does not return");
                p.type = {p.pos, type_text(param)};
            } else {
                if (e.closure_async && p.type.name.starts_with('&'))
                    fail(p.type.pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
                param = is_shared_cell_reference(p.type.name) ? cell_reference_type(p.type) : resolve_type(p.type);
            }
            if (e.closure_async && (param.kind == Kind::CellRef || param.shared_structure || param.text_view))
                fail(p.type.pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
            if (leaf_type(param).kind == Kind::Closure)
                fail(p.type.pos, "E_TYPE", "a Fn callback may only be a direct parameter of a bounded method");
            if (param.kind == Kind::Void)
                fail(p.pos, "E_TYPE", "a closure parameter cannot have type void");
            if (captured.locals.contains(p.name) || !scope.locals.emplace(p.name, BindingType(param, false, p.pos)).second)
                fail(p.pos, "E_NAME", "duplicate closure parameter `" + p.name + "`");
            fn.params.push_back(p);
            signature.params.push_back(std::move(param));
        }
        auto& checked_signature = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
        {
            FunctionBodyContext boundary(*this, fn, true);
            closure_captures_ = &capture_context;
            for (std::size_t i = closure.captures.size(); i < fn.params.size(); ++i)
                if (!checked_signature.params[i].shared_structure)
                    note_drops(checked_signature.params[i], fn.params[i].pos);
            const bool annotated = retain_element || !e.closure_result.name.empty();
            if (retain_element) {
                checked_signature.result = simple_type(Kind::Bool);
                if (!e.closure_result.name.empty())
                    require_signature_type(checked_signature.result, resolve_type(e.closure_result),
                                           e.closure_result.pos, "Vec.retain predicate result");
            } else if (annotated) {
                checked_signature.result = resolve_type(e.closure_result);
                if (leaf_type(checked_signature.result).kind == Kind::Closure)
                    fail(e.closure_result.pos, "E_TYPE", "a Fn callback cannot be returned from a closure");
            }
            const Type result = check_statements(fn.body, scope,
                                                 annotated && checked_signature.result.kind == Kind::Int32, annotated,
                                                 annotated ? &checked_signature.result : nullptr);
            if (annotated) {
                if (result.kind == Kind::Void && checked_signature.result.kind != Kind::Void &&
                    !is_unit_result(checked_signature.result))
                    fail(retain_element ? e.pos : e.closure_result.pos, "E_TYPE",
                         "the closure can reach its end without a result");
            } else {
                checked_signature.result = result;
                reject_local_text_escape(result, 0, e.pos);
            }
            if (uses_owned_ || !analysis_.structures.empty() || !closure.captures.empty()) {
                auto queries = move_queries();
                queries.parameter_access = [&](std::size_t i, CaptureAccess access) {
                    if (i < closure.captures.size() && checked_signature.params[i].kind == Kind::Struct)
                        closure.access = std::max(closure.access, access);
                };
                check_moves(fn, queries);
            }
            for (std::size_t i = 0; i < closure.captures.size(); ++i) {
                auto& capture = checked_signature.params[i];
                if (capture.kind != Kind::Struct || capture.shared_structure) continue;
                if (closure.access == CaptureAccess::Consume)
                    note_drops(capture, fn.params[i].pos);
                else
                    capture.shared_structure = true;
            }
        }
        return closure;
    }

    Type record_closure(const Expr& e, const ClosureInfo& closure) {
        ExprInfo info;
        info.type = simple_type(Kind::Closure);
        info.type.closure = info.closure = &closure;
        info.type.structure = &closure.environment.info;
        return record(e, std::move(info));
    }

    Type check_callback_argument(const Expr& e, const Scope& scope) {
        if (e.kind == Expr::Kind::Name) {
            capture_contextual_none(e, scope);
            if (const auto* bound = scope.find(e.text); bound && bound->kind == Kind::Closure && !bound->closure->body.is_async) {
                if (bound->closure->access != CaptureAccess::Read)
                    fail(e.pos, "E_TYPE", "a Fn callback must not mutate or consume its captures");
                Type borrowed = *bound;
                borrowed.shared_structure = true;
                analysis_.passed_callbacks.insert(borrowed.closure);
                return record(e, borrowed);
            }
        }
        if ((e.kind == Expr::Kind::Closure || e.kind == Expr::Kind::MoveClosure) && !e.closure_async) {
            const auto previous = analysis_.exprs.find(&e);
            const bool fresh = previous == analysis_.exprs.end();
            Type type = fresh
                ? record_closure(e, check_closure(e, scope)) : previous->second.type;
            if (type.closure->access != CaptureAccess::Read)
                fail(e.pos, "E_TYPE", "a Fn callback must not mutate or consume its captures");
            type.shared_structure = true;
            analysis_.passed_callbacks.insert(type.closure);
            if (fresh) {
                for (const auto& capture : type.closure->captures)
                    if (capture.owned) note_drops(*scope.find(capture.name), e.pos);
            }
            return type;
        }
        fail(e.pos, "E_TYPE", "a Fn argument must be a reusable synchronous closure by name or literal");
    }

    const Function& specialize_quantity_function(const Function& declaration, const Expr& call,
                                                 const Scope& scope) {
        const std::string& tp = declaration.type_parameter->name;
        const auto param_it = std::ranges::find_if(declaration.params, [&](const Parameter& p) {
            return p.type.name == tp || p.type.name == "&" + tp;
        });
        const std::size_t param_index = static_cast<std::size_t>(param_it - declaration.params.begin());
        const bool borrowed_param = param_it->type.name == "&" + tp;
        const Expr* sample_arg = nullptr;
        for (std::size_t i = 0; i < call.args.size(); ++i) {
            if (i < call.argument_labels.size() && !call.argument_labels[i].name.empty()) {
                if (call.argument_labels[i].name == param_it->name) {
                    sample_arg = &call.args[i];
                    break;
                }
            } else if (i == param_index) {
                sample_arg = &call.args[i];
                break;
            }
        }
        if (!sample_arg)
            fail(call.pos, "E_TYPE", "missing argument for `" + param_it->name + "` to infer `" + tp + "`");
        Type inferred = borrowed_param ? check_shared_structure_argument(*sample_arg, scope) : check_expr(*sample_arg, scope);
        if (borrowed_param) inferred.shared_structure = false;
        if (declaration.type_bound->name == "Quantity") {
            if (!inferred.quantity)
                fail(sample_arg->pos, "E_TYPE", "type `" + type_text(inferred) + "` does not satisfy `Quantity` bound for `" +
                     tp + "`");
        } else {
            const std::string concept_key = scoped_name(declaration.pos.file, declaration.type_bound->name);
            const StructInfo* target = inferred.kind == Kind::Struct ? inferred.structure : nullptr;
            if (!target || !analysis_.concept_impls.contains(std::pair{concept_key, target}))
                fail(sample_arg->pos, "E_TYPE", "type `" + type_text(inferred) + "` does not implement concept `" +
                     declaration.type_bound->name + "`");
        }
        return specialize_method(declaration, inferred, call.pos);
    }

    const Function& specialize_callback_method(const Function& declaration, const Expr& call, const Scope& scope) {
        ExprInfo layout;
        bind_arguments(call, declaration, "." + call.text, 0, layout, false);
        const auto callback = std::ranges::find(declaration.params, declaration.type_parameter->name,
            [](const Parameter& parameter) -> const std::string& { return parameter.type.name; });
        const auto slot = static_cast<std::size_t>(callback - declaration.params.begin());
        for (std::size_t i = 1; i < call.args.size(); ++i) {
            if (layout.argument_slot(i) != slot) continue;
            return specialize_method(declaration, check_callback_argument(call.args[i], scope), call.pos);
        }
        fail(call.pos, "E_TYPE", "a Fn callback argument must be supplied explicitly");
    }

    Type check_let(const Statement& st, Scope& scope) {
        require_new_binding(st.name, scope, st.pos);
        const Expr& value = st.values.front();
        Type bound;
        ExprInfo constant;
        if (st.is_const) {
            bound = resolve_type(st.annotation);
            if (is_i32_quantity(bound) || bound.kind == Kind::RangeValue) {
                require_constant_expression(value, &scope);
                require_signature_type(bound, check_constant_value(value, scope, bound), value.pos, "const initializer");
                auto folded = fold_constant(value);
                constant = folded;
                analysis_.exprs.at(&value) = std::move(folded);
            } else if (!is_unsigned_integer(bound.kind)) {
                fail(st.annotation.pos, "E_TYPE", "a block const requires u8, u16, u32, i32[unit] or a range type");
            } else constant.unsigned_literal = check_const_unsigned(value, bound, false, &scope);
        } else if (value.kind == Expr::Kind::MoveClosure || value.kind == Expr::Kind::Closure) {
            if ((st.is_mutable && value.kind != Expr::Kind::MoveClosure) || in_cell_ || !st.annotation.name.empty())
                fail(st.pos, "E_TYPE", value.kind == Expr::Kind::MoveClosure
                     ? "a move closure requires an unannotated local let or var binding in a function"
                     : "a closure requires an unannotated local let binding in a function");
            const auto& closure = check_closure(value, scope);
            if (closure.access == CaptureAccess::Mutate && !st.is_mutable)
                fail(st.pos, "E_TYPE", "a FnMut closure must be bound with var");
            for (const auto& capture : closure.captures)
                if (capture.owned) note_drops(*scope.find(capture.name), value.pos);
            bound = record_closure(value, closure);
        } else if (cell_address(value, scope) || cell_alias(value, scope) || is_shared_cell_reference(st.annotation.name)) {
            if (st.is_mutable || (!st.annotation.name.empty() && !is_shared_cell_reference(st.annotation.name)))
                fail(st.pos, "E_TYPE", "a shared Cell reference requires an immutable let binding");
            if (!st.annotation.name.empty()) cell_reference_type(st.annotation);
            bound = check_cell_reference(value, scope);
        } else {
            bound = binding_type(st, scope, false);
        }
        if (!bound.text_loans.empty() && (st.is_mutable || in_cell_))
            fail(value.pos, "E_BORROW", "a borrowed string requires an immutable local binding in a function");
        if (!bound.text_loans.empty()) bound.owned_text = false;
        analysis_.locals.insert_or_assign(&st, bound);
        auto& binding = scope.locals.emplace(st.name, BindingType(std::move(bound), st.is_mutable, st.pos)).first->second;
        binding.constant_i32 = constant.i32_literal;
        binding.constant_unsigned = constant.unsigned_literal;
        binding.constant_i64 = constant.i64_literal;
        binding.constant_f32 = constant.f32_literal;
        return analysis_.exprs.at(&st.values.front()).type;
    }

    void require_function_result(const Function& fn, const Signature& sig, const Type& actual,
                                 Position pos) {
        if (actual.kind == Kind::Never) return;
        reject_local_text_escape(actual, 0, pos);
        merge_text_loans(analysis_.signatures.at(&fn).returned_text, actual.text_loans);
        infer_result_from(sig.result, actual, pos);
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

    // -- 호환성 규칙 --------------------------------------------------

    // `have` 타입의 값이 왜 `want`가 아닌지 설명한다(둘 다 단위가 다른
    // Number인 경우). 정확한 변환이 없으면 단위 라이브러리 자체의
    // 진단(차원 불일치 또는 표현 불가능한 배율)을 조언으로 쓴다.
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

    // 아핀(점) 단위를 가진 Number: Cel 또는 [degF].
    static bool is_point_quantity(const Type& t) {
        return t.kind == Kind::Number && is_affine_unit(t.unit);
    }

    void require_assignable(const Type& expected, const Type& actual, Position pos,
                            const std::string& what) const {
        if (actual.kind == Kind::Never || same_type(expected, actual)) {
            require_text_representation(expected, actual, pos);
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
            case Kind::Int32: case Kind::Int64: {
                const char* advice = !expected.quantity ? "; integer quantities cannot implicitly lose their units" :
                    !actual.quantity ? "; use a unit literal or attach the unit with `as`" :
                    "; conversion between integer units must be explicit";
                fail(pos, "E_UNIT", what + " expects " + type_text(expected) + " but receives " + type_text(actual) + advice);
            }
            case Kind::Float32:
                fail(pos, "E_UNIT", what + " expects " + type_text(expected) + " but receives " + type_text(actual));
            case Kind::Number:
                fail(pos, "E_UNIT",
                     what + " expects " + type_text(expected) + " but receives " +
                         type_text(actual) + "; " + unit_advice(expected, actual, pos));
            case Kind::Point:
                fail(pos, "E_SPACE",
                     what + " expects " + type_text(expected) + " but receives " +
                         type_text(actual) + frame_change(actual.frame, expected.frame,
                             "; transform it explicitly", ", e.g. "));
            case Kind::Affine:
                fail(pos, "E_SPACE",
                     what + " expects " + type_text(expected) + " but receives " +
                         type_text(actual) + "; use a transform between the intended frames");
            case Kind::Array:
                // 길이가 같으면 원소 불일치로 진단을 결정한다.
                if (expected.length == actual.length) {
                    require_assignable(*expected.element, *actual.element, pos, what + " element");
                }
                break;
            default:
                break;
            }
        }
        const std::string want = type_text(expected);
        const std::string have = type_text(actual);
        std::string note = ((expected.kind == Kind::Struct && actual.kind == Kind::Struct) ||
                            (expected.kind == Kind::RangeValue && actual.kind == Kind::RangeValue))
            ? distinct_note(*expected.structure, *actual.structure) : std::string();
        if (note.empty() && want == have)
            note = "; these are distinct types with the same spelling";
        fail(pos, "E_TYPE", what + " expects " + want + " but receives " + have + note);
    }

    // 같은 이름의 다른 선언이다. 레이아웃이 같아도 섞지 않으며, 두 정의 위치를 알려 준다.
    std::string distinct_note(const StructInfo& expected, const StructInfo& actual) const {
        if (&expected == &actual || expected.decl->name != actual.decl->name) return {};
        if (expected.decl == actual.decl && expected.type_argument && actual.type_argument)
            return "; the struct type arguments must match";
        if (expected.vector_element && actual.vector_element) {
            const Type& want = *expected.vector_element;
            const Type& have = *actual.vector_element;
            return want.kind == Kind::Struct && have.kind == Kind::Struct
                ? distinct_note(*want.structure, *have.structure) : std::string();
        }
        return "; these are distinct types declared in " + module_of(expected) + " (line " +
               std::to_string(expected.decl->pos.line) + ") and " + module_of(actual) + " (line " +
               std::to_string(actual.decl->pos.line) + ")";
    }

    static void require_value(const Type& t, Position pos, const std::string& what) {
        if (t.kind == Kind::Void) {
            fail(pos, "E_TYPE", what + " needs a value, but the expression produces no value (void)");
        }
    }

    void require_signature_type(const Type& expected, const Type& actual, Position pos,
                                const std::string& what) const {
        require_assignable(expected, actual, pos, what);
        const Type& want_text = leaf_type(expected);
        if (want_text.kind == Kind::Text && !want_text.owned_text && leaf_type(actual).owned_text)
            fail(pos, "E_TYPE", what + " would erase String ownership. Use the String type at this boundary");
        if (expected.kind != Kind::Array || actual.kind != Kind::Array) return;
        // 별도로 검사되는 함수는 선언된 원소 타입만 본다.
        // f64[1]과 태그 없는 f64의 구분을 유지해야 한다.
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
        if (t.kind == Kind::Cell)
            fail(pos, "E_TYPE", what + " cannot display opaque Cell<i32>; display its value with `.get()`");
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

    static void require_positional(const Expr& e, const std::string& name) {
        if (!e.argument_labels.empty()) {
            const auto label = std::ranges::find_if(e.argument_labels, [](const FieldName& field) {
                return !field.name.empty();
            });
            fail(label->pos, "E_TYPE", "`" + name + "` accepts only positional arguments");
        }
    }

    static void require_arity(const Expr& e, const std::string& name, std::size_t expected,
                              std::size_t given) {
        require_positional(e, name);
        if (expected != given) {
            fail(e.pos, "E_TYPE",
                 "`" + name + "` expects " + plural_arguments(expected) + " but " +
                     std::to_string(given) + (given == 1 ? " was" : " were") + " given");
        }
    }

    // -- 식 --------------------------------------------------------

    Type record(const Expr& e, ExprInfo info) {
        info.parameter_default = current_function_ && current_function_->parameter_default;
        uses_owned_ = uses_owned_ || is_owned(info.type) || info.type.shared_structure;
        // 이 구문들은 값을 만들기 전에 모든 인자의 평가를 끝내야 한다.
        if (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Method ||
            e.kind == Expr::Kind::Format || e.kind == Expr::Kind::Construct) {
            for (const Expr& arg : e.args) {
                if (analysis_.exprs.at(&arg).type.kind == Kind::Never) {
                    info.type = simple_type(Kind::Never);
                    break;
                }
            }
        }
        for (const auto& argument : info.default_arguments) {
            const auto checked = analysis_.exprs.find(&argument.second->default_expression());
            if (checked != analysis_.exprs.end() && checked->second.type.kind == Kind::Never) {
                info.type = simple_type(Kind::Never);
                break;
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

    Type record_i32_literal(const Expr& e, std::string_view digits, bool negative, Type type = simple_type(Kind::Int32)) {
        ExprInfo info;
        info.type = std::move(type);
        info.i32_literal = parse_i32_literal(digits, negative, e.pos);
        return record(e, std::move(info));
    }

    static const Expr* integer_quantity_literal(const Expr& e) {
        const auto& candidate = e.kind == Expr::Kind::Unary && (e.text == "-" || e.text == "+") ? e.args.front() : e;
        return candidate.kind == Expr::Kind::Number && !candidate.unit.empty() && is_integer_literal(candidate.text)
            ? &candidate : nullptr;
    }

    // `want_i32`는 정수 문맥이다. 설정되면 태그 없는 정수
    // 리터럴(및 그것만으로 된 리터럴 산술)은 i32 타입이 된다. 그 밖의
    // 모든 식은 자기가 확정한 타입을 유지한다.
    // 결합 식과 분기는 전체 기대 타입을 자식 문맥으로 전한다. 다른 식에는 리터럴에
    // 필요한 기대 타입만 적용하며 이미 타입이 있는 값을 다른 폭으로 바꾸지 않는다.
    Type check_expr(const Expr& e, const Scope& scope, bool want_i32 = false,
                    const Type* expect = nullptr) {
        using K = Expr::Kind;
        if (expect && e.kind != K::Coalesce && e.kind != K::OptionalChain && e.kind != K::If && e.kind != K::Match &&
            e.kind != K::IfLet && e.kind != K::Block)
            expect = literal_context(*expect);
        // 노드는 항상 같은 어휘적 바인딩을 가진다. 정수 문맥에서 분기를 다시 방문할 때는
        // 문맥이 바뀐 결과만 타입을 다시 매기면 된다.
        // 특히 조건과 지역 let 초기화식은 확정된 상태로 유지된다.
        const auto known = analysis_.exprs.find(&e);
        if (known != analysis_.exprs.end()) {
            const bool same_context = known->second.i32_context == want_i32 &&
                                      expect == nullptr && !known->second.had_literal_context;
            // 루프와 즉시 호출한 클로저의 결과는 주변 값 문맥과 무관하다.
            if (same_context || e.closure_invocation || e.kind == Expr::Kind::AsyncMove ||
                e.kind == Expr::Kind::While || e.kind == Expr::Kind::WhileLet ||
                e.kind == Expr::Kind::For || e.kind == Expr::Kind::Loop)
                return known->second.type;
        }
        const Type result = resolve_expr(e, scope, want_i32, expect);
        ExprInfo& info = analysis_.exprs.at(&e);
        if (current_function_ && current_function_->is_constexpr) {
            if (result.kind != Kind::Never && result.kind != Kind::Void && !constexpr_scalar(result))
                fail(e.pos, "E_TYPE", "constexpr fn requires a scalar value");
            if (info.constant && !info.constant->initializer)
                fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
        }
        info.i32_context = want_i32;
        info.had_literal_context = expect != nullptr;
        return result;
    }

    Type check_expected(const Expr& e, const Scope& scope, const Type& expected) {
        return check_expr(e, scope, expected.kind == Kind::Int32, &expected);
    }

    static std::uint32_t unsigned_max(Kind kind) {
        if (kind == Kind::UInt8) return std::numeric_limits<std::uint8_t>::max();
        if (kind == Kind::UInt16) return std::numeric_limits<std::uint16_t>::max();
        return std::numeric_limits<std::uint32_t>::max();
    }

    std::optional<Type> check_unsigned_literal(const Expr& e, const Type& expected) {
        const bool negative = e.kind == Expr::Kind::Unary && e.text == "-";
        const Expr& literal = negative ? e.args.front() : e;
        if (!is_bare_integer(literal)) return std::nullopt;
        const auto max = unsigned_max(expected.kind);
        const auto value = parse_integer_magnitude(literal.text);
        if (!value || *value > max || (negative && *value != 0))
            fail(e.pos, "E_TYPE", type_text(expected) + " literal is out of range [0, " + std::to_string(max) + "]");
        ExprInfo info;
        info.type = expected;
        info.unsigned_literal = static_cast<std::uint32_t>(*value);
        return record(e, std::move(info));
    }

    std::uint32_t check_const_unsigned(const Expr& e, const Type& expected, bool module_constant = false,
                                       const Scope* locals = nullptr) {
        if (e.kind == Expr::Kind::Call) {
            require_constant_expression(e, locals);
            const auto actual = check_constant_value(e, locals ? *locals : Scope{}, expected);
            require_signature_type(expected, actual, e.pos, "const initializer");
            auto folded = fold_constant(e);
            const auto value = *folded.unsigned_literal;
            analysis_.exprs.at(&e) = std::move(folded);
            return value;
        }
        if (check_unsigned_literal(e, expected)) return *analysis_.exprs.at(&e).unsigned_literal;
        if (module_constant && e.kind == Expr::Kind::Name) {
            if (const auto* local = locals ? locals->find(e.text) : nullptr) {
                if (!local->constant_unsigned)
                    fail(e.pos, "E_TYPE", "const initializer requires a compile-time unsigned integer expression");
                require_signature_type(expected, *local, e.pos, "const initializer");
                check_expected(e, *locals, expected);
                return *local->constant_unsigned;
            }
            const auto* constant = named_constant(e);
            if (!constant)
                fail(e.pos, "E_NAME", "unknown constant `" + e.text + "`");
            const auto value = evaluate_constant(*constant, e.pos);
            require_signature_type(expected, value.type, e.pos, "const initializer");
            if (!value.unsigned_literal)
                fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
            record(e, value);
            return *value.unsigned_literal;
        }
        if (e.kind != Expr::Kind::Binary || (e.text != "+" && e.text != "-" && e.text != "*"))
            fail(e.pos, "E_TYPE", "const initializer requires a compile-time unsigned integer expression");
        // 두 u32 이하 값의 곱까지 uint64_t 범위에 들어간다.
        const std::uint64_t lhs = check_const_unsigned(e.args[0], expected, module_constant, locals);
        const std::uint64_t rhs = check_const_unsigned(e.args[1], expected, module_constant, locals);
        const auto max = unsigned_max(expected.kind);
        if ((e.text == "-" && lhs < rhs) ||
            (e.text == "+" && lhs + rhs > max) ||
            (e.text == "*" && lhs * rhs > max))
            fail(e.pos, "E_TYPE", type_text(expected) + " const expression is out of range [0, " +
                                 std::to_string(max) + "]");
        const auto result = e.text == "+" ? lhs + rhs : e.text == "-" ? lhs - rhs : lhs * rhs;
        ExprInfo info;
        info.type = expected;
        info.unsigned_literal = static_cast<std::uint32_t>(result);
        record(e, std::move(info));
        return static_cast<std::uint32_t>(result);
    }

    std::optional<Type> check_i64_literal(const Expr& e, const Type& expected, bool contextual_duration = true) {
        const bool negative = e.kind == Expr::Kind::Unary && e.text == "-";
        const Expr& literal = negative ? e.args.front() : e;
        const Expr* quantity = expected.quantity ? integer_quantity_literal(e) : nullptr;
        if (!quantity && !is_bare_integer(literal)) return std::nullopt;

        constexpr auto max = std::numeric_limits<std::int64_t>::max();
        constexpr auto min = std::numeric_limits<std::int64_t>::min();
        const auto magnitude = parse_integer_magnitude(quantity ? quantity->text : literal.text);
        if (!magnitude || *magnitude > static_cast<std::uint64_t>(max) + negative)
            fail(e.pos, "E_TYPE", "i64 literal is out of range [" + std::to_string(min) + ", " +
                                 std::to_string(max) + "]");
        ExprInfo info;
        info.type = simple_type(Kind::Int64);
        if (quantity) {
            info.type.unit = parse_unit(quantity->unit, quantity->pos);
            info.type.quantity = true;
        }
        if (*magnitude > static_cast<std::uint64_t>(max)) info.i64_literal = min;
        else {
            const auto value = static_cast<std::int64_t>(*magnitude);
            info.i64_literal = negative ? -value : value;
        }
        // 나노초 별칭 문맥에서는 끝까지 정수인 단위 리터럴만 환산한다. 이름이나
        // 계산으로 얻은 다른 척도의 값은 check_i64_literal에 들어오지 않는다.
        if (quantity && contextual_duration && same_type(expected, duration_type()) && info.type.unit != expected.unit) {
            const auto factor = i64_unit_scale(info.type.unit, expected.unit, e.pos, IntegerUnitContext::DurationLiteral);
            try { info.i64_literal = eval_i64_scale(*info.i64_literal, factor, e.pos); }
            catch (const Diagnostic& error) { fail(error.pos, "E_TYPE", error.message + " in duration literal"); }
            info.type = expected;
        }
        return record(e, std::move(info));
    }

    Type resolve_expr(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        if (expect && is_i32_quantity(*expect)) {
            if (const auto* literal = integer_quantity_literal(e)) {
                Type type = *expect;
                if (is_blank(literal->unit)) fail_empty_unit(literal->pos);
                type.unit = parse_unit(literal->unit, literal->pos);
                return record_i32_literal(e, literal->text, e.kind == Expr::Kind::Unary && e.text == "-", std::move(type));
            }
        }
        if (expect && expect->kind == Kind::Int64) {
            if (auto literal = check_i64_literal(e, *expect)) return *literal;
        }
        if (expect && is_unsigned_integer(expect->kind)) {
            if (auto literal = check_unsigned_literal(e, *expect)) return *literal;
        }
        switch (e.kind) {
        case Expr::Kind::Number:
            return check_number(e, want_i32, expect && expect->kind == Kind::Float32);
        case Expr::Kind::Unit:
            return record(e, void_type());
        case Expr::Kind::Boolean:
            return record(e, simple_type(Kind::Bool));
        case Expr::Kind::If:
            return check_if(e, scope, want_i32, expect);
        case Expr::Kind::While: case Expr::Kind::WhileLet:
            return check_while(e, scope);
        case Expr::Kind::For:
            return check_for(e, scope);
        case Expr::Kind::Loop:
            return check_loop(e, scope, want_i32, expect);
        case Expr::Kind::Break: case Expr::Kind::Continue: {
            const bool stop = e.kind == Expr::Kind::Break;
            if (!loop_break_) fail(e.pos, "E_TYPE", std::string(stop ? "`break`" : "`continue`") +
                                   " requires an enclosing loop in the same function, task body or predicate");
            if (stop) check_break(e, scope, *loop_break_);
            return record(e, simple_type(Kind::Never));
        }
        case Expr::Kind::Return:
            check_return(e.pos, e.args, scope);
            return record(e, simple_type(Kind::Never));
        case Expr::Kind::Match: case Expr::Kind::IfLet:
            return check_match(e, scope, want_i32, expect);
        case Expr::Kind::Block: {
            if (e.omitted_block && !doc_omissions_)
                fail(*e.omitted_block, "E_SYNTAX", "an omitted block is only allowed during documentation checks");
            if (e.is_unsafe && e.safety_rationale.find_first_not_of(" \t\r\n") == std::string::npos)
                fail(e.pos, "E_TYPE", "unsafe block requires a non-empty #[safety(\"...\")] rationale");
            Scope local{&scope, {}};
            if (e.is_unsafe) ++unsafe_depth_;
            Type type;
            try {
                type = check_statements(e.body, local, want_i32, false, expect);
            } catch (...) {
                if (e.is_unsafe) --unsafe_depth_;
                throw;
            }
            if (e.is_unsafe) --unsafe_depth_;
            if (!type.text_loans.empty()) {
                const Position tail = e.body.empty() ? e.pos : single_value(e.body.back()).pos;
                reject_local_text_escape(type, scope_level(local), tail);
            }
            return record(e, std::move(type));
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
        case Expr::Kind::Tuple:
            return check_tuple(e, scope, expect);
        case Expr::Kind::Field:
            return check_field(e, scope);
        case Expr::Kind::String:
            return record(e, simple_type(Kind::Text));
        case Expr::Kind::CodeLiteral: {
            const Expr& literal = e.args.front();
            if (e.text == "loinc") {
                validate_loinc(literal.text, literal.pos);
                return record(e, simple_type(Kind::LoincCode));
            }
            if (e.text == "snomed") {
                validate_snomed(literal.text, literal.pos);
                return record(e, simple_type(Kind::SnomedCode));
            }
            const Expr& edition = e.args.at(1);
            const auto kind = kcd_edition(edition.text);
            if (!kind) fail(edition.pos, "E_TYPE", "a KCD literal requires edition 8 or 9");
            validate_kcd(literal.text, literal.pos);
            return record(e, simple_type(*kind));
        }
        case Expr::Kind::Closure:
            reject_omitted_closure(e);
            if (e.closure_async) check_async_captures(e, scope);
            fail(e.pos, "E_TYPE", "call a closure directly or bind it to a local let before calling it");
        case Expr::Kind::MoveClosure:
            fail(e.pos, "E_TYPE", "bind a move closure to a local let or var before calling it");
        case Expr::Kind::AsyncMove:
            return check_async_move(e, scope);
        case Expr::Kind::Name:
            capture_contextual_none(e, scope);
            if (const auto* bound = scope.find(e.text); bound && bound->captured_cell)
                fail(e.pos, "E_MOVE", "cannot move captured Cell `" + e.text + "` out of a reusable closure");
            if (cell_alias(e, scope)) fail(e.pos, "E_TYPE", "a shared Cell reference cannot escape its local binding");
            return check_name(e, scope, false, expect);
        case Expr::Kind::Format:
            return check_format(e, scope);
        case Expr::Kind::Call:
            return check_call(e, scope, want_i32, expect);
        case Expr::Kind::Propagate:
            return check_propagation(e, scope);
        case Expr::Kind::OptionalChain:
            return check_optional_chain(e, scope, want_i32, expect, false);
        case Expr::Kind::ChainValue:
            return record(e, *scope.find(e.text));
        case Expr::Kind::Coalesce:
            return check_coalesce(e, scope, want_i32, expect);
        case Expr::Kind::Method:
            return check_method(e, scope, expect);
        case Expr::Kind::Unary:
            return check_unary(e, scope, want_i32, expect);
        case Expr::Kind::Binary:
            return check_binary(e, scope, want_i32, e.text, expect);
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

    // 성공 값은 피연산자의 Ok에서 꺼낸다. Err일 때는 같은 오류 값을 현재 함수의
    // 반환 레이아웃으로 다시 감싸므로 피연산자와 반환형의 성공 타입이 달라도 된다.
    const Type& propagation_target(const Expr& e) const {
        if (current_function_->parameter_default)
            fail(e.pos, "E_TYPE", "`?` cannot leave a parameter default expression");
        if (in_cell_ || (in_closure_ && !current_function_->is_async) || in_contract_ || scope_depth_ > 0)
            fail(e.pos, "E_TYPE", "`?` cannot return from this context");
        const Type& returned = analysis_.signatures.at(current_function_).result;
        if (!is_checked_result(returned))
            fail(e.pos, "E_TYPE", "`?` requires a function returning Result");
        return returned;
    }

    Type check_propagation(const Expr& e, const Scope& scope) {
        const bool future = current_function_->owned_future_body;
        const Type* expected = future ? nullptr : &propagation_target(e);
        const Type target = check_expr(e.args.front(), scope);
        if (future && is_checked_result(target)) start_future_result(result_error_type(*target.structure), e.pos);
        const Type& returned = expected ? *expected : propagation_target(e);
        if (target.kind == Kind::Never) return record(e, target);
        if (!is_checked_result(target))
            fail(e.pos, "E_TYPE", "`?` expects a Result operand");
        require_signature_type(result_error_type(*returned.structure), result_error_type(*target.structure), e.pos,
                               "`?` error type");
        ExprInfo info;
        info.type = result_success_type(*target.structure);
        info.propagation_result = returned.structure;
        return record(e, std::move(info));
    }

    Type check_optional_chain(const Expr& e, const Scope& scope, bool want_i32, const Type* expect, bool outer_option) {
        const Expr& receiver = e.args.front();
        const Type input = check_expr(receiver, scope);
        if (input.kind == Kind::Never) return record(e, input);
        const bool optional = is_option(input);
        ExprInfo info;
        if (!optional) {
            if (!is_checked_result(input))
                fail(e.pos, "E_TYPE", "`?.` expects an Option or Result receiver, got " + type_text(input));
            start_future_result(result_error_type(*input.structure), e.pos);
            const Type& returned = propagation_target(e);
            require_signature_type(result_error_type(*returned.structure), result_error_type(*input.structure), e.pos,
                                   "`?.` error type");
            info.propagation_result = returned.structure;
        }
        const Type& payload = optional ? option_payload(*input.structure) : result_success_type(*input.structure);
        const Expr& continuation = e.args.back();
        Scope active{&scope, {}};
        active.locals.emplace(std::string(), BindingType(payload, false, e.pos));
        const bool nested = continuation.kind == Expr::Kind::OptionalChain;
        const bool lifted = outer_option || optional;
        const Type* expected_payload = expect && lifted && is_option(*expect) ? &option_payload(*expect->structure) : expect;
        Type value = nested ? check_optional_chain(continuation, active, want_i32, expect, lifted) :
            check_expr(continuation, active, want_i32, expected_payload);
        const bool inner_lifted = nested && analysis_.exprs.at(&continuation).chain_lifted;
        info.chain_lifted = optional || inner_lifted;
        info.chain_wraps = optional && !inner_lifted;
        if (info.chain_wraps) {
            if (value.kind == Kind::Never && expect && is_option(*expect)) value = option_payload(*expect->structure);
            require_storable_text(value, continuation.pos);
            if (!storable_option_payload(value))
                fail(continuation.pos, "E_TYPE", "an Option chain must produce a storable value");
            info.type = struct_type(option_type(value, e.pos));
        } else {
            info.type = std::move(value);
        }
        return record(e, std::move(info));
    }

    Type check_coalesce(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        const Expr& left = e.args.front();
        const Expr& right = e.args.back();
        const Type* context = expect;
        std::optional<Type> fallback;
        if ((!context || !storable_option_payload(*context)) && is_builtin_none(left, scope)) {
            fallback = check_expr(right, scope, want_i32, expect);
            require_storable_text(*fallback, right.pos);
            if (!storable_option_payload(*fallback))
                fail(left.pos, "E_TYPE", "cannot infer an Option payload for `None ?? …`; give the expression a value type");
            context = &*fallback;
        }
        std::optional<Type> expected_option;
        if (context && storable_option_payload(*context))
            expected_option = struct_type(option_type(*context, left.pos));
        const Type optional = check_expr(left, scope, want_i32, expected_option ? &*expected_option : nullptr);
        if (optional.kind == Kind::Never) {
            if (!fallback) check_expr(right, scope, want_i32, expect);
            return record(e, optional);
        }
        if (!is_option(optional))
            fail(left.pos, "E_TYPE", "the left operand of `??` must be an Option, got " + type_text(optional));
        const Type& payload = option_payload(*optional.structure);
        if (!fallback) fallback = check_expected(right, scope, payload);
        require_signature_type(payload, *fallback, right.pos, "the fallback of `??`");
        return record(e, join_types(payload, *fallback));
    }

    Type check_if(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        const Type condition = check_expr(e.args[0], scope);
        require_assignable(simple_type(Kind::Bool), condition, e.args[0].pos, "`if` condition");
        const Expr& then_arm = e.args[1];
        Type result = void_type();
        if (e.args.size() == 2) {
            require_assignable(result, check_expr(then_arm, scope, want_i32, expect), then_arm.pos, "`if` without `else`");
        } else {
            const Expr& else_arm = e.args[2];
            const auto check_arm = [&](const Expr& arm, bool integer, const Type* context) {
                Type type = check_expr(arm, scope, integer, context);
                if (expect) infer_result_from(*expect, type, arm.pos);
                return type;
            };
            const auto shadows = expect && unresolved_result(*expect) ?
                result_shadowing(scope, e.pos) : ResultShadowing{};
            const bool else_first = expect && unresolved_result(*expect) &&
                needs_result_context(then_arm, shadows) && !needs_result_context(else_arm, shadows);
            Type second;
            if (else_first) second = check_arm(else_arm, want_i32, expect);
            Type first = check_arm(then_arm, want_i32, expect);
            // 바깥 문맥이 없으면 배열 타입인 첫 분기가 둘째 분기를 안내한다.
            if (!else_first) second = check_arm(else_arm, want_i32 || first.kind == Kind::Int32,
                                               expect ? expect : &first);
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

    void require_result_pattern(const Pattern& p, const Type& type) const {
        if (p.kind == Pattern::Kind::Variant && bare_result_variant(p.path) && !is_checked_result(type))
            fail(p.pos, "E_TYPE", "pattern `" + p.path + "` requires a Result subject or payload, got " + type_text(type));
    }

    static bool bare_option_variant(std::string_view name) { return name == "Some" || name == "None"; }

    static void require_option_pattern(const Pattern& p, const Type& type) {
        if (p.kind == Pattern::Kind::Variant && bare_option_variant(p.path) && !is_option(type))
            fail(p.pos, "E_TYPE", "pattern `" + p.path + "` requires an Option subject or payload, got " + type_text(type));
    }

    void check_scalar_pattern(const Pattern& p, const Type& t) {
        if ((t.kind == Kind::Bool && p.kind == Pattern::Kind::Boolean) ||
            (t.kind == Kind::JobPriority && p.kind == Pattern::Kind::JobPriority) ||
            (t.kind == Kind::Int32 && !t.quantity && p.kind == Pattern::Kind::Integer) ||
            (t.kind == Kind::Text && p.kind == Pattern::Kind::String)) return;
        if (is_protected(t) && !is_enum(t))
            fail(p.pos, "E_PHI", "a pattern cannot inspect a protected value");
        require_result_pattern(p, t);
        require_option_pattern(p, t);
        fail(p.pos, "E_TYPE", is_enum(t) ? "expected a variant of `" + type_text(t) + "` or `_`" :
             t.kind == Kind::Bool ? "expected a bool pattern" :
             is_i32_quantity(t) ? "integer quantity patterns require a binding or wildcard" :
             t.kind == Kind::Int32 ? "expected an i32 pattern" :
             t.kind == Kind::Text ? "expected a string literal or `_`" : "cannot inspect " + type_text(t) + " with this pattern");
    }

    // 이름 있는 변형은 필드 이름으로, 튜플 변형은 순서로 슬롯을 결정한다. 같은 필드를 두 번 바인딩하는 패턴도 검사한다.
    PatternInfo resolve_variant_pattern(const Pattern& p, const StructInfo& owner, Scope& names) {
        const Type owner_type = struct_type(owner);
        require_result_pattern(p, owner_type);
        require_option_pattern(p, owner_type);
        const bool builtin_pattern = is_checked_result(owner_type) &&
            (bare_result_variant(p.path) || p.path.starts_with("Result::"));
        const bool option_pattern = is_option(owner_type) &&
            (bare_option_variant(p.path) || p.path == "Option::Some" || p.path == "Option::None");
        const auto* written = builtin_pattern || option_pattern ? &owner : enum_owner(p.path, p.pos);
        if (written != &owner) {
            // 경로를 이 파일에서 열거형으로 해석하지 못했고 고칠 import·한정이 있으면 식의 변형 경로와 같은 이름
            // 진단이다. 기대한 타입은 이 파일에서 보이지 않는 모듈일 수 있으므로 메시지에 넣지 않는다.
            if (!written) {
                if (const std::string hint = enum_path_hint(p.path, p.pos); !hint.empty())
                    fail(p.pos, "E_NAME", "unknown enum variant `" + p.path + "`" + hint);
            }
            fail(p.pos, "E_TYPE", "expected a variant of `" + spelled(owner, p.pos.file) + "`, got `" + p.path + "`" +
                                      (written ? distinct_note(owner, *written) : std::string()));
        }
        const VariantInfo& v = lookup_variant(owner, p.path, p.variant_pos);
        const bool foreign = owner.decl->pos.file != p.pos.file;
        const bool unit_success = is_unit_result(owner_type) && v.tag == 0;
        if (p.unit_payload && !unit_success)
            fail(*p.unit_payload, "E_TYPE", "the unit payload pattern `()` requires the Ok variant of Result<void>");
        if (p.form != v.decl->form && !(unit_success && p.form == VariantForm::Tuple && p.fields.empty()))
            fail(p.pos, "E_TYPE", "pattern form does not match variant `" + p.path + "`");
        PatternInfo info{&v, {}, {}, builtin_pattern ? "Result" : option_pattern ? "Option" : ""};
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
            info.fields.push_back(index);
            const Pattern& child = f.pattern;
            const Type& type = v.fields[index];
            const bool none_variant = child.contextual_none && is_option(type);
            if (child.kind == Pattern::Kind::Wildcard) continue;
            if (child.kind == Pattern::Kind::Binding && !none_variant) {
                if (foreign) require_visible(type, child.pos, "pattern binding `" + child.path + "`");
                if (!names.locals.emplace(child.path, BindingType(type, false, child.pos)).second)
                    fail(child.pos, "E_NAME", "duplicate pattern binding `" + child.path + "`");
                info.bindings.push_back({child.path, {{&v, index}}, type});
            } else if (child.kind == Pattern::Kind::Tuple) {
                if (foreign) require_visible(type, child.pos, "nested pattern");
                auto nested = resolve_tuple_pattern(child, type, names);
                for (auto& binding : nested.bindings) {
                    binding.path.insert(binding.path.begin(), PatternStep{&v, index});
                    info.bindings.push_back(std::move(binding));
                }
                nested.bindings.clear();
                analysis_.patterns[&child] = std::move(nested);
            } else if (child.kind == Pattern::Kind::Variant || none_variant) {
                if (foreign) require_visible(type, child.pos, "nested pattern");
                if (!is_protected(type)) {
                    require_result_pattern(child, type);
                    require_option_pattern(child, type);
                }
                if (!is_enum(type))
                    fail(child.pos, is_protected(type) ? "E_PHI" : "E_TYPE",
                         "a nested variant pattern needs an enum payload, got " + type_text(type));
                auto nested = resolve_variant_pattern(child, *type.structure, names);
                for (auto& binding : nested.bindings) {
                    binding.path.insert(binding.path.begin(), PatternStep{&v, index});
                    info.bindings.push_back(std::move(binding));
                }
                nested.bindings.clear();
                analysis_.patterns[&child] = std::move(nested);
            } else {
                if (foreign) require_visible(type, child.pos, "nested pattern");
                check_scalar_pattern(child, type);
            }
        }
        if (!p.rest && p.fields.size() != v.fields.size())
            fail(p.pos, "E_TYPE", "missing payload in pattern `" + p.path + "`; bind or discard each field");
        return info;
    }

    PatternInfo resolve_tuple_pattern(const Pattern& pattern, const Type& subject, Scope& names) {
        if (subject.kind != Kind::Struct || !subject.structure->tuple)
            fail(pattern.pos, "E_TYPE", "a tuple pattern needs a tuple value, got " + type_text(subject));
        const auto& tuple = *subject.structure;
        if (pattern.fields.size() != tuple.fields.size())
            fail(pattern.pos, "E_TYPE", "tuple pattern has " + std::to_string(pattern.fields.size()) +
                 " slots but its value has " + std::to_string(tuple.fields.size()) + " elements");
        PatternInfo info;
        info.tuple = &tuple;
        for (std::size_t i = 0; i < pattern.fields.size(); ++i) {
            const auto& child = pattern.fields[i].pattern;
            const auto& type = tuple.fields[i];
            const PatternStep step{nullptr, i, &tuple};
            if (child.kind == Pattern::Kind::Wildcard) continue;
            if (child.kind == Pattern::Kind::Tuple) {
                auto nested = resolve_tuple_pattern(child, type, names);
                for (auto& binding : nested.bindings) {
                    binding.path.insert(binding.path.begin(), step);
                    info.bindings.push_back(std::move(binding));
                }
                nested.bindings.clear();
                analysis_.patterns[&child] = std::move(nested);
                continue;
            }
            if (child.kind != Pattern::Kind::Binding || (child.contextual_none && is_option(type)))
                fail(child.pos, "E_TYPE", "tuple patterns currently require a name, `_` or another tuple in each slot");
            if (!names.locals.emplace(child.path, BindingType(type, false, child.pos)).second)
                fail(child.pos, "E_NAME", "duplicate pattern binding `" + child.path + "`");
            info.bindings.push_back({child.path, {step}, type});
        }
        return info;
    }

    struct PatternDomain {
        using Row = std::vector<const Pattern*>; // nullptr은 이 필드의 모든 값과 일치한다.
        static constexpr std::size_t coverage_budget = 100000;
        enum class Coverage { Covered, Missing, Unknown };
        struct PayloadCoverage {
            std::vector<Row> rows;
            bool truncated = false;
        };
        struct Gap {
            std::int64_t value;
            bool uncertain = false;
        };
        Type type;
        std::string spelling; // 열거형을 패턴의 파일에서 쓰는 표기다(예: model::Event).
        const Analysis& analysis;
        std::int32_t low = 0, high = 0;
        PatternCoverage covered;
        std::unordered_set<std::string_view> strings;
        std::map<std::int32_t, PayloadCoverage> payloads;
        std::size_t stored_cells = 0;

        static std::pair<std::int32_t, std::int32_t> scalar_bounds(Kind kind) {
            if (kind == Kind::Bool) return {0, 1};
            if (kind == Kind::JobPriority) return {0, static_cast<std::int32_t>(JobPriority::High)};
            if (kind == Kind::Int32) return {std::numeric_limits<std::int32_t>::min(),
                                            std::numeric_limits<std::int32_t>::max()};
            return {0, 0};
        }

        PatternDomain(Type t, std::string enum_spelling, const Analysis& checked)
            : type(std::move(t)), spelling(std::move(enum_spelling)), analysis(checked) {
            if (is_enum(type)) high = static_cast<std::int32_t>(type.structure->variants.size()) - 1;
            else std::tie(low, high) = scalar_bounds(type.kind);
        }

        Row row(const Pattern* p, const VariantInfo& v) const {
            Row cells(v.fields.size(), nullptr);
            if (p) {
                const auto& info = analysis.patterns.at(p);
                for (std::size_t i = 0; i < p->fields.size(); ++i)
                    if (analysis.tests_pattern_value(p->fields[i].pattern)) cells[info.fields[i]] = &p->fields[i].pattern;
            }
            return cells;
        }

        const VariantInfo& variant(const Pattern* p) const { return *analysis.patterns.at(p).variant; }

        // 한 열을 구체화할 때 같은 행의 다른 필드에 걸린 제약을 함께 유지한다.
        // 탐색 한도를 넘으면 누락된 경우가 있을 수 있다고 판단한다.
        Coverage uncovered(const Row& candidate, const std::vector<Row>& prior, const std::vector<const Type*>& types,
                           std::size_t& work, unsigned depth) const {
            if (prior.empty()) return Coverage::Missing;
            const auto width = std::max<std::size_t>(candidate.size(), 1);
            if (depth == 256 || work / width < prior.size()) return Coverage::Unknown;
            work -= width * prior.size();
            const auto concrete = [](const Pattern* p) { return p != nullptr; };
            if (std::ranges::any_of(prior, [&](const Row& r) { return std::ranges::none_of(r, concrete); }))
                return Coverage::Covered;
            std::size_t col = 0;
            while (!candidate[col] && std::ranges::none_of(prior, [&](const Row& r) { return r[col] != nullptr; })) ++col;
            const auto specialize = [&](const auto& accepts, const VariantInfo* v = nullptr) {
                const auto expanded_width = std::max<std::size_t>(types.size() - 1 + (v ? v->fields.size() : 0), 1);
                if (work / expanded_width <= prior.size()) return Coverage::Unknown;
                work -= expanded_width * (prior.size() + 1);
                std::vector<const Type*> fields = types;
                fields.erase(fields.begin() + col);
                if (v) for (const Type& field : v->fields) fields.push_back(&field);
                const auto expand = [&](const Row& r) {
                    Row child = r;
                    child.erase(child.begin() + col);
                    if (v) {
                        auto slots = row(r[col], *v);
                        child.insert(child.end(), slots.begin(), slots.end());
                    }
                    return child;
                };
                std::vector<Row> matching;
                for (const Row& r : prior)
                    if (!r[col] || accepts(*r[col])) matching.push_back(expand(r));
                return uncovered(expand(candidate), matching, fields, work, depth + 1);
            };
            const Pattern* chosen = candidate[col];
            const Type& subject = *types[col];
            if (is_enum(subject)) {
                const auto test = [&](const VariantInfo& v) {
                    return specialize([&](const Pattern& p) { return &variant(&p) == &v; }, &v);
                };
                if (chosen) return test(variant(chosen));
                for (const auto& v : subject.structure->variants) {
                    const auto result = test(v);
                    if (result != Coverage::Covered) return result;
                }
                return Coverage::Covered;
            }
            if (subject.kind == Kind::Text) {
                // 와일드카드를 검사할 때 이 열의 모든 문자열을 허용하는 기존 행만 나머지 경우를 덮을 수 있다.
                // 그 행들이 나머지 경우를 덮으면 이 열의 개별 리터럴도 모두 덮는다.
                return specialize([&](const Pattern& p) { return chosen && p.literal == chosen->literal; });
            }
            const auto [lo, hi] = chosen ? std::pair{chosen->lo, chosen->hi} : scalar_bounds(subject.kind);
            if (work / 2 < prior.size()) return Coverage::Unknown;
            work -= 2 * prior.size();
            std::vector<std::int32_t> boundaries{lo};
            for (const Row& r : prior) if (const Pattern* p = r[col]) {
                if (lo < p->lo && p->lo <= hi) boundaries.push_back(p->lo);
                if (lo <= p->hi && p->hi < hi) boundaries.push_back(p->hi + 1);
            }
            // 두 경계 사이에서는 각 구간의 포함 여부가 바뀌지 않는다.
            std::ranges::sort(boundaries);
            boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());
            for (const auto value : boundaries) {
                const auto result = specialize([&](const Pattern& p) { return p.lo <= value && value <= p.hi; });
                if (result != Coverage::Covered) return result;
            }
            return Coverage::Covered;
        }

        Coverage coverage(const Row& candidate, const PayloadCoverage& prior, const VariantInfo& v) const {
            std::vector<const Type*> types;
            for (const auto& type : v.fields) types.push_back(&type);
            std::size_t work = coverage_budget;
            const auto result = uncovered(candidate, prior.rows, types, work, 0);
            return result == Coverage::Missing && prior.truncated ? Coverage::Unknown : result;
        }

        // str에서는 구간 [0, 0]이 열린 나머지를 나타낸다. 이는 catch-all만이
        // 덮을 수 있다. 리터럴 키는 파싱된 프로그램의 바이트를 빌린다.
        bool include(const Pattern& pattern, std::int32_t lo, std::int32_t hi, bool guarded) {
            if (lo > hi || !covered.first_missing(lo, hi)) return false;
            if (pattern.kind == Pattern::Kind::String)
                return guarded ? !strings.contains(pattern.literal) : strings.insert(pattern.literal).second;
            if (is_enum(type)) {
                if (analysis.pattern_variant(pattern)) {
                    const bool nested = std::ranges::any_of(pattern.fields, [&](const PatternField& f) {
                        return analysis.tests_pattern_value(f.pattern);
                    });
                    if (const auto prior = payloads.find(lo); prior != payloads.end()) {
                        const auto& v = variant(&pattern);
                        if (coverage(row(&pattern, v), prior->second, v) == Coverage::Covered) return false;
                    }
                    if (nested) {
                        if (!guarded) {
                            auto& prior = payloads[lo];
                            const auto& v = variant(&pattern);
                            if (v.fields.size() <= coverage_budget - stored_cells) {
                                stored_cells += v.fields.size();
                                prior.rows.push_back(row(&pattern, v));
                            } else prior.truncated = true;
                        }
                        return true;
                    }
                } else if (!missing()) return false;
            }
            if (!guarded) covered.add(lo, hi);
            return true;
        }

        std::optional<Gap> missing() const {
            if (low > high) return std::nullopt;
            for (auto first = covered.first_missing(low, high); first; first = covered.first_missing(*first + 1, high)) {
                const auto it = payloads.find(*first);
                if (it == payloads.end()) return Gap{*first};
                const auto& v = type.structure->variants.at(*first);
                const auto result = coverage(row(nullptr, v), it->second, v);
                if (result != Coverage::Covered) return Gap{*first, result == Coverage::Unknown};
                if (*first == high) break;
            }
            return std::nullopt;
        }

        std::string witness(Gap gap) const {
            const auto value = gap.value;
            if (is_enum(type)) {
                const auto name = spelling + "::" + type.structure->variants.at(value).decl->name.name;
                const auto it = payloads.find(value);
                return it != payloads.end() ? (gap.uncertain ? "all payloads of " : "a payload of ") + name : name;
            }
            if (type.kind == Kind::Bool) return value ? "true" : "false";
            if (type.kind == Kind::JobPriority)
                return "task::Priority::" + std::string(job_priority_names.at(value));
            if (type.kind == Kind::Text) return "other strings";
            return std::to_string(value);
        }
    };

    // 누락된 변형은 패턴을 쓴 파일의 표기로 알려 준다.
    PatternDomain domain_for(Type type, Position at) const {
        std::string spelling = is_enum(type) ? spelled(*type.structure, at.file) : std::string();
        return PatternDomain(std::move(type), std::move(spelling), analysis_);
    }

    static bool integer_patterns(const std::vector<Pattern>& patterns) {
        return std::ranges::any_of(patterns, [](const Pattern& p) { return p.kind == Pattern::Kind::Integer; });
    }

    // 반환하는 대상에는 런타임 값이 없다. 그래도 작성된 패턴이 각 갈래의 타입을 결정한다.
    void infer_pattern_type(Type& type, const std::vector<Pattern>& patterns) const {
        for (const Pattern& p : patterns) {
            if (p.kind == Pattern::Kind::Boolean) type = simple_type(Kind::Bool);
            if (p.kind == Pattern::Kind::JobPriority) type = simple_type(Kind::JobPriority);
            if (p.kind == Pattern::Kind::String) type = simple_type(Kind::Text);
            if (p.kind == Pattern::Kind::Variant)
                if (const auto* owner = enum_owner(p.path, p.pos)) type = struct_type(*owner);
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
        // 대안들이 필드를 서로 다른 순서로 나열하더라도 선언/해제 순서는 하나로 유지한다.
        auto& current = analysis_.patterns.at(&p).bindings;
        std::unordered_map<std::string, PatternBinding> bindings;
        for (auto& binding : current) {
            const auto name = binding.name;
            bindings.emplace(name, std::move(binding));
        }
        current.clear();
        for (const auto& binding : analysis_.patterns.at(&first).bindings)
            current.push_back(std::move(bindings.at(binding.name)));
    }

    Scope check_alternatives(const std::vector<Pattern>& patterns, PatternDomain& domain,
                             const Scope& outer, bool guarded, bool& reachable, bool borrowed_subject = false) {
        Scope common{&outer, {}};
        for (const Pattern& p : patterns) {
            Scope names{&outer, {}};
            auto lo = domain.low, hi = domain.high;
            const Type& t = domain.type;
            const bool none_variant = p.contextual_none && is_option(t);
            if (p.kind == Pattern::Kind::Binding && !none_variant) {
                names.locals.emplace(p.path, BindingType(domain.type, false, p.pos));
                analysis_.patterns[&p] = {nullptr, {{p.path, {}, domain.type}}, {}};
            } else if (p.kind == Pattern::Kind::Tuple) {
                analysis_.patterns[&p] = resolve_tuple_pattern(p, t, names);
            } else if (p.kind != Pattern::Kind::Wildcard) {
                if (is_enum(t) && (p.kind == Pattern::Kind::Variant || none_variant)) {
                    PatternInfo info = resolve_variant_pattern(p, *t.structure, names);
                    lo = hi = info.variant->tag;
                    analysis_.patterns[&p] = std::move(info);
                } else {
                    check_scalar_pattern(p, t);
                    lo = p.lo;
                    hi = p.hi;
                }
            }
            if (borrowed_subject && !names.locals.empty()) {
                for (auto& binding : analysis_.patterns.at(&p).bindings) {
                    auto& local = names.locals.at(binding.name);
                    local.borrowed_string = local.owned_text;
                    borrow_vector_element(local, {local.position, binding.name}, scope_level(names));
                    local.borrowed_copy = dereferenceable_copy(local);
                    local.borrowed_pattern = true;
                    binding.type = local;
                }
            }
            if (&p == &patterns.front()) common.locals = std::move(names.locals);
            else align_alternatives(p, patterns.front(), names, common);
            if (domain.include(p, lo, hi, guarded)) reachable = true;
        }
        return common;
    }

    // 값 있는 break는 가장 가까운 반복문이 `loop`일 때만 쓴다. 한 `loop`의 break는 모두 값을 주거나 모두 주지 않는다.
    void check_break(const Expr& e, const Scope& scope, LoopBreaks& target) {
        target.any = true;
        if (e.args.empty()) {
            if (target.valued)
                fail(e.pos, "E_TYPE", "this `break` needs a value; the `break` at " + position_text(*target.valued) +
                     " gives this `loop` a value");
            if (!target.bare) target.bare = e.pos;
            return;
        }
        const Expr& value = e.args.front();
        if (!target.takes_value)
            fail(e.pos, "E_TYPE", "`break` with a value is only allowed inside `loop`; `while` and `for` produce no value");
        if (target.bare)
            fail(e.pos, "E_TYPE", "this `break` gives a value but the `break` at " + position_text(*target.bare) +
                 " does not; every `break` of a `loop` must give a value or none must");
        // 값 식 안의 값 없는 break(`break { if c { break; } 5 }`, `break break;`)도 같은 loop를 끝내므로,
        // 값 식을 검사하기 전에 이 break를 기록해야 그 break가 혼용 검사에 걸린다.
        if (!target.valued) target.valued = e.pos;
        const Type* context = target.expect ? target.expect : target.value ? &*target.value : nullptr;
        const Type type = context ? check_expected(value, scope, *context) : check_expr(value, scope, target.want_i32);
        require_value(type, value.pos, "`break`");
        if (target.expect && type.kind != Kind::Never) require_assignable(*target.expect, type, value.pos, "`break` value");
        reject_local_text_escape(type, target.level, value.pos);
        if (type.kind == Kind::Never) return;
        if (target.value) {
            require_assignable(*target.value, type, value.pos, "`break` value");
            target.value = join_types(*target.value, type);
        } else {
            target.value = type;
        }
    }

    // `loop`은 break로만 끝난다. break가 없으면 발산하고, 값 없는 break만 있으면 void, 값 있는 break가 있으면 그 값의 타입이다.
    Type check_loop(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        LoopBreaks breaks;
        breaks.takes_value = true;
        breaks.want_i32 = want_i32;
        breaks.expect = expect && expect->kind != Kind::Void ? expect : nullptr;
        breaks.level = scope_level(scope) + 1;
        const LoopTarget target(loop_break_, &breaks);
        const Expr& block = e.args.front();
        require_assignable(void_type(), check_expr(block, scope), block.pos, "loop body");
        // break가 없거나 모든 break 값이 발산하면(`break return 1;`) loop도 발산한다.
        if (!breaks.any || (breaks.valued && !breaks.value)) return record(e, simple_type(Kind::Never));
        return record(e, breaks.value ? *breaks.value : void_type());
    }

    Type check_while(const Expr& e, const Scope& scope) {
        LoopBreaks breaks;
        const LoopTarget target(loop_break_, &breaks);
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
            PatternDomain domain = domain_for(type, head.pos);
            bool reachable = false;
            body = check_alternatives(patterns, domain, scope, false, reachable);
            always = !domain.missing();
            analysis_.exprs.at(&head).pattern_exhaustive = always;
        } else {
            require_assignable(simple_type(Kind::Bool), subject, head.pos, "`while` condition");
        }
        const Expr& block = e.args.back();
        require_assignable(void_type(), check_expr(block, body), block.pos, "loop body");
        return record(e, !breaks.any && (always || subject.kind == Kind::Never) ? simple_type(Kind::Never) : void_type());
    }

    const Function& check_async_producer(const Type& producer, const Expr& source, const Scope& scope) {
        if (producer.shared_structure || shared_structure_place(source, scope))
            fail(source.pos, "E_BORROW", "`for await` needs an owned producer; it cannot iterate a borrowed value");
        const Function* next = receiver_method(producer, "next");
        if (!next || !next->is_async || !next->borrowed_receiver() || next->mutable_receiver() ||
            next->type_parameter || next->params.size() != 1) {
            fail(source.pos, is_protected(producer) ? "E_PHI" : "E_TYPE",
                 "`for await` needs a producer with `async fn next(&self) -> Option<T>`, found " + type_text(producer));
        }
        if (next->pos.file != source.pos.file) {
            if (!producer.structure->decl->exported || !next->exported)
                fail(source.pos, "E_MODULE_PRIVATE", "method `.next()` is private to its defining module");
            require_imported_signature(*next, source.pos, ".next");
        }
        const Type& result = analysis_.signatures.at(next).result;
        if (!is_option(result))
            fail(source.pos, "E_TYPE", "`for await` needs `.next()` to return Option<T>, found " + type_text(result));
        note_call(*next, source.pos);
        note_drops(result, source.pos);
        note_drops(producer, source.pos);
        return *next;
    }

    Type check_for(const Expr& e, const Scope& scope) {
        const Expr& iterable = e.args.front();
        Type sequence;
        std::optional<VectorLoan> loan;
        if (e.for_await) require_task_context(*e.for_await, "`for await`");
        if (!e.for_await && cell_address(iterable)) {
            const Expr& owner = iterable.args.front();
            const Type source = owner.kind == Expr::Kind::Name ? check_name(owner, scope, true) : check_expr(owner, scope);
            if (source.kind == Kind::Struct && source.structure->vector_element) {
                loan = vector_place(owner, scope);
                if (!loan->root)
                    fail(owner.pos, "E_BORROW", "shared Vec iteration requires a named Vec or a field of a named value");
                sequence = source;
                sequence.shared_structure = true;
                record(iterable, sequence);
            } else {
                sequence = check_expr(iterable, scope);
            }
        } else {
            sequence = check_expr(iterable, scope);
        }
        const auto& patterns = e.arms.front().patterns;
        Type element;
        ExprInfo info;
        if (e.for_await && sequence.kind != Kind::Never) {
            info.callee = &check_async_producer(sequence, iterable, scope);
            const Type& result = analysis_.signatures.at(info.callee).result;
            element = option_payload(*result.structure);
        } else if (loan) {
            element = *sequence.structure->vector_element;
        } else if (sequence.kind == Kind::Array) {
            element = *sequence.element;
        } else if (sequence.kind == Kind::Range) {
            element = simple_type(Kind::Int32);
        } else if (sequence.kind == Kind::Never) {
            element = simple_type(Kind::Int32);
            infer_pattern_type(element, patterns);
        } else {
            fail(iterable.pos, is_protected(sequence) ? "E_PHI" : "E_TYPE",
                 "`for` expects a fixed array [T; N], Range<i32> or shared Vec (`&values`), found " + type_text(sequence));
        }
        PatternDomain domain = domain_for(element, iterable.pos);
        bool reachable = false;
        const Scope body = check_alternatives(patterns, domain, scope, false, reachable, loan.has_value());
        if (const auto missing = domain.missing()) {
            fail(patterns.front().pos, "E_MATCH", (missing->uncertain ? "cannot prove for pattern covers " :
                 "refutable for pattern: missing ") + domain.witness(*missing) +
                 ". Use `if let` in the loop body to filter elements");
        }
        LoopBreaks breaks;
        const LoopTarget target(loop_break_, &breaks);
        const Expr& block = e.args.back();
        const auto* outer = vector_loan_;
        if (loan) vector_loan_ = &*loan;
        Type result;
        try { result = check_expr(block, body); }
        catch (...) { vector_loan_ = outer; throw; }
        vector_loan_ = outer;
        require_assignable(void_type(), result, block.pos, "loop body");
        info.type = sequence.kind == Kind::Never ? sequence : void_type();
        return record(e, std::move(info));
    }

    Type check_pattern_let(const Statement& st, Scope& scope) {
        Type type = binding_type(st, scope, integer_patterns(st.patterns));
        if ((is_checked_result(type) || is_owned_future(type)) && !explicit_discard(st) &&
            std::ranges::any_of(st.patterns, [](const Pattern& pattern) {
                return pattern.kind == Pattern::Kind::Wildcard;
            }))
            fail(st.patterns.front().pos, "E_TYPE", "discard with `let _ =`");
        auto& initializer = analysis_.exprs.at(&st.values.front());
        if (initializer.discarded_async_call) {
            // 합성 퓨처 값을 만들지 않는다. 단일 와일드카드에 전달할 바인딩도 없다.
            analysis_.patterns.try_emplace(&st.patterns.front());
            initializer.pattern_exhaustive = true;
            return type;
        }
        if (type.kind == Kind::Never) {
            type = simple_type(Kind::Int32);
            infer_pattern_type(type, st.patterns);
        }
        PatternDomain domain = domain_for(type, st.pos);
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
            fail(st.patterns.front().pos, "E_MATCH", (missing->uncertain ? "cannot prove let pattern covers " :
                 "refutable let pattern: missing ") + domain.witness(*missing) + ". Add an `else` block that exits");
        }
        for (const auto& [name, bound] : names.locals) {
            require_new_binding(name, scope, st.patterns.front().pos);
            scope.locals.emplace(name, BindingType(bound, st.is_mutable, bound.position));
        }
        return analysis_.exprs.at(&st.values.front()).type;
    }

    Type check_match(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        const bool conditional = e.kind == Expr::Kind::IfLet;
        const Expr& input = e.args.front();
        const auto* bound = input.kind == Expr::Kind::Name ? scope.find(input.text) : nullptr;
        const bool shared = bound && bound->shared_structure && is_enum(*bound);
        const Type subject = shared ? check_name(input, scope, true) :
            check_expr(input, scope, !conditional || integer_patterns(e.arms.front().patterns));
        const bool tuple = subject.kind == Kind::Struct && subject.structure->tuple;
        if (!conditional && is_protected(subject) && !is_enum(subject) && !tuple)
            fail(e.args.front().pos, "E_PHI", "match cannot inspect a protected subject");
        if (!conditional && subject.kind != Kind::Bool && subject.kind != Kind::Int32 && subject.kind != Kind::Text &&
            subject.kind != Kind::Never && subject.kind != Kind::JobPriority && !is_enum(subject) && !tuple)
            fail(e.args.front().pos, "E_TYPE", "match subject must be bool, i32, str or an enum, got " + type_text(subject));
        if (subject.kind == Kind::Void) fail(e.args.front().pos, "E_TYPE", "a pattern requires a value");
        Type type = subject;
        if (type.kind == Kind::Never) {
            if (e.arms.empty()) return record(e, subject);
            type = simple_type(Kind::Int32);
            for (const MatchArm& arm : e.arms) infer_pattern_type(type, arm.patterns);
        }
        PatternDomain domain = domain_for(type, e.pos);
        std::vector<Scope> scopes;
        for (const MatchArm& arm : e.arms) {
            bool reachable = false;
            scopes.push_back(check_alternatives(arm.patterns, domain, scope, arm.guard.has_value(), reachable, shared));
            if (conditional && &arm == &e.arms.front())
                analysis_.exprs.at(&e.args.front()).pattern_exhaustive = !domain.missing();
            if (!reachable && !conditional) fail(arm.patterns.front().pos, "E_MATCH", "unreachable match arm");
        }
        if (!conditional) {
            if (const auto missing = domain.missing())
                fail(e.pos, "E_MATCH", (missing->uncertain ? "cannot prove match covers " : "non-exhaustive match: missing ") +
                     domain.witness(*missing) + (missing->uncertain || type.kind == Kind::Text ?
                     "; add an unguarded `_` arm" : "; add an unguarded arm"));
        }

        std::vector<Type> values(e.arms.size());
        std::vector<std::size_t> order;
        for (std::size_t i = 0; i < e.arms.size(); ++i) order.push_back(i);
        if (expect && unresolved_result(*expect) && !e.implicit_else) {
            std::stable_partition(order.begin(), order.end(), [&](std::size_t i) {
                return !needs_result_context(e.args[e.arms[i].value], result_shadowing(scopes[i], e.pos));
            });
        }
        const Type* context = expect;
        bool integer = want_i32;
        for (const std::size_t i : order) {
            const MatchArm& arm = e.arms[i];
            const Scope& local = scopes[i];
            if (arm.guard) {
                const Expr& guard = e.args[*arm.guard];
                require_assignable(simple_type(Kind::Bool), check_expr(guard, local), guard.pos, "match guard");
            }
            const Expr& expression = e.args[arm.value];
            const Type& value = values[i] = check_expr(expression, local, integer, context);
            reject_local_text_escape(value, scope_level(local), expression.pos);
            if (expect && !e.implicit_else) infer_result_from(*expect, value, expression.pos);
            integer |= value.kind == Kind::Int32;
            if (!context && value.kind == Kind::Array) context = &analysis_.exprs.at(&expression).type;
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

    Type check_number(const Expr& e, bool want_i32, bool want_f32) {
        if (want_i32 && is_bare_integer(e)) {
            return record_i32_literal(e, e.text, false);
        }
        const auto malformed = [&] {
            fail(e.pos, "E_TYPE", "malformed numeric literal; use a decimal such as 1.5 or 2e3");
        };
        ExprInfo info;
        if (want_f32) {
            const auto value = parse_number<float>(e.text);
            if (!value) malformed();
            info.number32 = *value;
        } else {
            const auto value = parse_number(e.text);
            if (!value) malformed();
            info.number = *value;
        }
        if (e.unit.empty()) {
            info.type = number_type(Unit{}, false); // 단위 대괄호가 없는 f64 리터럴이다.
        } else {
            if (is_blank(e.unit)) {
                fail_empty_unit(e.pos);
            }
            // `1[m L]`이 mL로 읽히지 않고 거부되도록 그대로 전달한다.
            info.type = number_type(parse_unit(e.unit, e.pos), true);
        }
        if (want_f32) info.type.kind = Kind::Float32;
        return record(e, std::move(info));
    }

    // 변형 경로 `Enum::Variant`(경로를 쓴 소스의 열거형) 또는 `한정자::Enum::Variant`(그 소스가 직접 가져온
    // 모듈의 공개 열거형)의 열거형이다. 열거형 경로가 아니면 nullptr이다. 공개 열거형의 변형은 모두 공개다.
    const StructInfo* enum_owner(const std::string& path, Position pos) const {
        const auto sep = path.find("::");
        if (sep == std::string::npos) return nullptr;
        const auto last = path.rfind("::");
        if (sep == last) {
            const std::string name = path.substr(0, sep);
            if (local_types_ && local_types_->find(name)) return nullptr;
            const auto it = analysis_.structures.find(scoped_name(pos.file, name));
            if (it != analysis_.structures.end()) return it->second.decl->variants ? &it->second : nullptr;
            if (const auto* selected = selected_type(name, pos))
                return selected->decl->variants ? selected : nullptr;
            if (name == "Error" && !imported_module(name, path, pos)) return checked_error_type().structure;
            if (name == "ParseError" && !imported_module(name, path, pos)) return parse_error_type().structure;
            return nullptr;
        }
        if (path.find("::", sep + 2) != last) return nullptr;
        const std::string qualifier = path.substr(0, sep), name = path.substr(sep + 2, last - sep - 2);
        // `Point3::<Lps>::new` 같은 내장 경로는 식별자 셋으로 이루어지지 않는다.
        if (!is_identifier(qualifier) || !is_identifier(name) || !is_identifier(path.substr(last + 2))) return nullptr;
        const StructInfo* owner = foreign_type(qualifier, name, path, pos);
        if (owner && !owner->decl->variants) {
            fail(pos, "E_TYPE",
                 "`" + qualifier + "::" + name + "` is a struct; only an enum variant is written `module::Type::Variant`");
        }
        return owner;
    }

    const VariantInfo& lookup_variant(const StructInfo& owner, const std::string& path, Position pos) const {
        const auto it = owner.variant_indices.find(variant_name(path));
        if (it == owner.variant_indices.end()) fail(pos, "E_NAME", "unknown enum variant `" + path + "`");
        return owner.variants[it->second];
    }

    static std::string variant_name(const std::string& path) {
        const auto sep = path.rfind("::");
        return sep == path.npos ? path : path.substr(sep + 2);
    }

    // 연관 함수의 키는 호출에 쓴 한정자나 별칭이 아니라 실제 구조체 선언의 이름과 파일이다.
    const Function* associated_callee(const std::string& path, Position pos) const {
        const auto first = path.find("::"), last = path.rfind("::");
        if (first == path.npos) return nullptr;
        const std::string member = path.substr(last + 2);
        if (!is_identifier(member)) return nullptr;
        const StructInfo* owner = nullptr;
        if (first == last) {
            const std::string name = path.substr(0, first);
            if (!is_identifier(name) || (local_types_ && local_types_->find(name))) return nullptr;
            const auto local = analysis_.structures.find(scoped_name(pos.file, name));
            owner = local == analysis_.structures.end() ? selected_type(name, pos) : &local->second;
        } else {
            const std::string qualifier = path.substr(0, first), name = path.substr(first + 2, last - first - 2);
            if (!is_identifier(qualifier) || !is_identifier(name)) return nullptr;
            owner = foreign_type(qualifier, name, path, pos);
        }
        if (!owner || owner->decl->variants) return nullptr;
        const auto& decl = *owner->decl;
        const auto found = analysis_.functions.find(scoped_name(decl.pos.file, decl.name + "::" + member));
        if (found == analysis_.functions.end()) {
            if (first != last) fail(pos, "E_NAME", "unknown associated function `" + path + "`");
            return nullptr;
        }
        const Function& fn = *found->second;
        if (decl.pos.file != pos.file) {
            if (!fn.exported)
                fail(pos, "E_MODULE_PRIVATE", "associated function `" + path + "` is private to its defining module");
            if (!fn.type_parameter) require_imported_signature(fn, pos, path);
        }
        if (fn.has_receiver())
            fail(pos, "E_TYPE", "`" + path + "` needs a receiver; write value." + member + "(...)");
        return &fn;
    }

    // 열거형으로 해석하지 못한 변형 경로를 설명한다. `Enum::Variant`의 Enum이 이 파일의 타입이 아니고 직접 가져온
    // 모듈의 공개 타입이면 한정한 표기를, `q::Enum::Variant`의 q가 이 파일의 import가 아니면 직접 import가
    // 필요하다는 것을 알린다. Enum이 이 파일의 import 한정자이면 모듈 경로이므로 알리지 않는다. 다른 소스가
    // 가져온 모듈은 드러내지 않는다.
    std::string enum_path_hint(const std::string& path, Position pos) const {
        const auto sep = path.find("::");
        if (sep == std::string::npos) return {};
        const auto last = path.rfind("::");
        if (last != sep) {
            const std::string qualifier = path.substr(0, sep);
            if (path.find("::", sep + 2) != last || !is_identifier(qualifier) || is_builtin_namespace(qualifier) ||
                !is_identifier(path.substr(sep + 2, last - sep - 2)) || !is_identifier(path.substr(last + 2)))
                return {};
            return "; `" + qualifier + "` is not the qualifier of a module imported by this file; a variant of another "
                   "module's enum needs " + direct_import_hint(qualifier, pos);
        }
        const std::string head = path.substr(0, sep);
        if (!is_identifier(head) || analysis_.structures.contains(scoped_name(pos.file, head))) return {};
        // `한정자::이름`은 그 모듈의 구조체·함수를 가리킨다. 다른 모듈이 한정자와 같은 이름의 열거형을 공개해도
        // 힌트로 실제 해석을 가리지 않는다.
        if (!program_.modules.empty() && program_.modules.at(pos.file).imports.contains(head)) return {};
        const std::string hint = imported_type_hint(pos.file, head);
        return hint.empty() ? hint : "; `" + head + "` is not a type of this file" + hint;
    }

    Type check_none(const Expr& e, const Scope& scope, const Type* expect) {
        if (!expect || !is_option(*expect))
            fail(e.pos, "E_TYPE", "`" + e.text + "` needs an expected Option type");
        return check_variant(e, scope, *expect->structure, VariantForm::Unit);
    }

    bool is_builtin_none(const Expr& e, const Scope& scope) {
        if (e.kind != Expr::Kind::Name) return false;
        if (e.text == "Option::None")
            return !enum_owner(e.text, e.pos) && !imported_module("Option", e.text, e.pos) &&
                !associated_callee(e.text, e.pos);
        if (e.text != "None") return false;
        capture_contextual_none(e, scope);
        return !scope.find(e.text) && !function_name(e) && !named_constant(e);
    }

    bool function_name(const Expr& e) const {
        const bool option_variant = e.text == "None" || e.text == "Some";
        const auto* selected = option_variant ? modules::selected_member(program_.modules, e.pos.file, e.text) : nullptr;
        return (local_functions_ && local_functions_->find(e.text)) ||
            analysis_.functions.contains(scoped_name(e.pos.file, e.text)) ||
            (selected && selected->kind == LinkedExport::Kind::Function);
    }

    int option_literal_context(const Expr& e, const Scope& scope) {
        if (is_builtin_none(e, scope)) return 2;
        if (e.kind != Expr::Kind::Call || e.closure_invocation || e.args.size() != 1) return 0;
        if (e.text == "Some") {
            if (scope.find(e.text) || function_name(e)) return 0;
        } else if (e.text == "Option::Some") {
            if (associated_callee(e.text, e.pos) || enum_owner(e.text, e.pos) || imported_module("Option", e.text, e.pos))
                return 0;
        } else return 0;
        const Expr& payload = e.args.front();
        if (payload.kind == Expr::Kind::String || is_integer_literal_tree(payload) || integer_quantity_literal(payload)) return 1;
        return option_literal_context(payload, scope);
    }

    Type check_name(const Expr& e, const Scope& scope, bool shared_observation = false,
                    const Type* expect = nullptr, bool read = true) {
        capture_contextual_none(e, scope);
        constexpr std::string_view prefix = "task::Priority::";
        if (e.text.starts_with(prefix)) {
            const auto level = job_priority_named(std::string_view(e.text).substr(prefix.size()));
            if (!level) fail(e.pos, "E_NAME", "unknown job priority; use task::Priority::Low, Normal or High");
            ExprInfo info;
            info.type = simple_type(Kind::JobPriority);
            info.i32_literal = static_cast<std::int32_t>(*level);
            return record(e, std::move(info));
        }
        if (const auto* owner = enum_owner(e.text, e.pos)) return check_variant(e, scope, *owner, VariantForm::Unit);
        if (!scope.find(e.text))
            if (const auto* constant = named_constant(e)) {
                const auto value = evaluate_constant(*constant, e.pos);
                if (constant->pos.file != e.pos.file) require_visible(value.type, e.pos, "constant `" + e.text + "`");
                return record(e, value);
            }
        if (const auto kind = builtin_nonfinite(e)) {
            ExprInfo info;
            info.type = simple_type(*kind);
            info.explicit_nonfinite = true;
            if (*kind == Kind::Float32) info.constant_scalar = quiet_nan32;
            else info.constant_scalar = *explicit_f64_nonfinite(e);
            return record(e, std::move(info));
        }
        if (e.text == "Option::None" && !imported_module("Option", e.text, e.pos) && !associated_callee(e.text, e.pos))
            return check_none(e, scope, expect);
        if (const std::string hint = enum_path_hint(e.text, e.pos); !hint.empty())
            fail(e.pos, "E_NAME", "unknown enum variant `" + e.text + "`" + hint);
        if (e.text.find("::") != std::string::npos)
            fail(e.pos, "E_SYNTAX", "qualified function path `" + e.text + "` requires an argument list");
        if (const auto* type = scope.find(e.text)) {
            if (read) read_binding(*type);
            if (type->kind == Kind::Closure && type->shared_structure)
                fail(e.pos, "E_BORROW", "a Fn callback can only be called or passed to a scoped Fn parameter");
            if (type->shared_structure && !shared_observation) {
                if (type->kind == Kind::PatientId)
                    fail(e.pos, "E_BORROW", "a shared PatientId parameter can only be passed to a shared PatientId parameter");
                fail(e.pos, "E_BORROW", "a shared structure parameter can only be read through its fields or passed to a shared parameter");
            }
            if (type->kind == Kind::Closure)
                fail(e.pos, "E_TYPE", type->closure->body.local
                    ? "a local closure can only be called by name"
                    : "a local move closure can only be called by name");
            if (type->kind == Kind::TaskScope) {
                fail(e.pos, "E_TYPE",
                     "task scope `" + e.text + "` can only be used as the receiver of a scope method; "
                     "it cannot be copied, stored, passed, returned or used as a value");
            }
            ExprInfo info;
            info.type = *type;
            info.mutable_binding = type->is_mutable;
            info.i32_literal = type->constant_i32;
            info.unsigned_literal = type->constant_unsigned;
            info.i64_literal = type->constant_i64;
            info.f32_literal = type->constant_f32;
            return record(e, std::move(info));
        }
        if (function_name(e)) {
            fail(e.pos, "E_NAME",
                 "`" + e.text + "` is a function, not a value; call it with `" + e.text + "(...)`");
        }
        if (e.text == "None") return check_none(e, scope, expect);
        fail(e.pos, "E_NAME",
             "unknown name `" + e.text + "`; declare it with `let` or as a parameter before use");
    }

    Type check_construct(const Expr& e, const Scope& scope) {
        if (!e.text.ends_with('>')) {
            if (const auto* owner = enum_owner(e.text, e.pos)) return check_variant(e, scope, *owner, VariantForm::Record);
            if (const std::string hint = enum_path_hint(e.text, e.pos); !hint.empty())
                fail(e.pos, "E_NAME", "unknown enum variant `" + e.text + "`" + hint);
        }
        const StructInfo* found = nominal(e.text, e.pos);
        if (!found) fail(e.pos, "E_NAME", "unknown struct `" + e.text + "`");
        const StructInfo& structure = *found;
        if (structure.decl->type_parameter && !structure.type_argument)
            fail(e.pos, "E_TYPE", "generic struct `" + e.text + "` requires one type argument");
        if (structure.decl->variants) fail(e.pos, "E_TYPE", "construct an enum through one of its named variants");
        if (structure.decl->range_type) fail(e.pos, "E_TYPE", "construct a range value with `new` or `of`");
        if (structure.decl->pos.file != e.pos.file) {
            // 다른 모듈의 구조체 리터럴은 모든 필드가 공개일 때만 쓸 수 있다. 비공개 필드가 있으면 그 모듈의 공개
            // 함수가 값을 만든다.
            for (std::size_t i = 0; i < structure.fields.size(); ++i) {
                const Parameter& field = structure.decl->fields[i];
                if (!field.exported) {
                    fail(e.pos, "E_MODULE_PRIVATE",
                         "`" + e.text + "` has the private field `" + field.name + "`, so only " +
                             module_of(structure) + " can construct it; call a function that the module exports");
                }
                require_visible(structure.fields[i], e.pos, "field `" + field.name + "` of `" + e.text + "`");
            }
        }
        ExprInfo info;
        info.type = struct_type(structure);
        if (structure.decl->omitted_body && !e.fields.empty())
            omitted_field(structure, e.fields.front().name, e.fields.front().pos);
        check_initializers(e, scope, structure, structure.decl->fields, info);
        if (e.update_base) {
            if (structure.decl->omitted_body)
                fail(*e.update_base, "E_DOC_FRAGMENT", "a struct update needs the omitted fields of `" + e.text + "`");
            const Expr& base = e.args.back();
            const bool shared = shared_structure_place(base, scope);
            Type base_type = shared && base.kind == Expr::Kind::Name
                ? check_name(base, scope, true) : check_expected(base, scope, info.type);
            base_type.shared_structure = base_type.exclusive_structure = false;
            require_signature_type(info.type, base_type, base.pos, "struct update base");
            if (shared) {
                for (const auto index : info.inherited_fields) {
                    const Kind kind = leaf_type(structure.fields.at(index)).kind;
                    if (kind == Kind::Atomic || kind == Kind::Channel)
                        fail(base.pos, "E_BORROW", "a shared structure parameter cannot expose a mutable shared handle");
                }
            }
        }
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }

    Type check_tuple(const Expr& e, const Scope& scope, const Type* expect) {
        const auto* expected = expect && expect->kind == Kind::Struct && expect->structure->tuple
            ? expect->structure : nullptr;
        if (expected && e.args.size() != expected->fields.size())
            fail(e.pos, "E_TYPE", "tuple expects " + std::to_string(expected->fields.size()) +
                 " elements but receives " + std::to_string(e.args.size()));
        ExprInfo info;
        std::vector<Type> fields;
        bool exits = false;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Expr& arg = e.args[i];
            Type value = expected ? check_expected(arg, scope, expected->fields.at(i)) : check_expr(arg, scope);
            info.field_indices.push_back(i);
            if (value.kind == Kind::Never) { exits = true; continue; }
            require_storable_text(value, arg.pos);
            if (!storable_option_payload(value))
                fail(arg.pos, "E_TYPE", "a tuple element must be a storable value type");
            if (expected) {
                const Type& want = expected->fields[i];
                require_signature_type(want, value, arg.pos, "tuple element " + std::to_string(i));
                if (leaf_type(value).quantity && !leaf_type(want).quantity)
                    fail(arg.pos, "E_UNIT", "declare the tuple element as f64[1] to retain its unit");
            }
            fields.push_back(std::move(value));
        }
        if (exits) {
            info.type = simple_type(Kind::Never);
            return record(e, std::move(info));
        }
        info.type = struct_type(expected ? *expected : tuple_type(std::move(fields), e.pos));
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }

    Type check_variant(const Expr& e, const Scope& scope, const StructInfo& owner, VariantForm form) {
        const VariantInfo& variant = lookup_variant(owner, e.text, e.pos);
        if (variant.decl->form != form) fail(e.pos, "E_TYPE", "constructor form does not match variant `" + e.text + "`");
        if (e.update_base) fail(*e.update_base, "E_TYPE", "a struct update is not available for an enum variant");
        if (owner.decl->pos.file != e.pos.file) {
            for (std::size_t i = 0; i < variant.fields.size(); ++i) {
                const std::string& field = variant.decl->fields[i].name;
                require_visible(variant.fields[i], e.pos,
                                (field.empty() ? "payload " + std::to_string(i + 1) : "field `" + field + "`") +
                                    " of `" + e.text + "`");
            }
        }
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
        const std::size_t explicit_count = e.args.size() - e.update_base.has_value();
        for (std::size_t i = 0; i < explicit_count; ++i) {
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
            require_storable_text(value, e.args[i].pos);
            const std::string label = fields[index].name.empty() ? "payload " + std::to_string(index + 1)
                                                                 : "field `" + fields[index].name + "`";
            require_signature_type(target, value, e.args[i].pos, label);
            if (target.kind == Kind::Number && value.quantity && !target.quantity)
                fail(e.args[i].pos, "E_UNIT", "declare " + label + " as f64[1] to retain its unit");
            info.field_indices.push_back(index);
        }
        for (std::size_t i = 0; i < initialized.size(); ++i) {
            if (initialized[i]) continue;
            if (e.update_base) info.inherited_fields.push_back(i);
            else {
                fail(e.pos, "E_TYPE", "missing field `" + fields[i].name + "` in `" + e.text + "`");
            }
        }
    }

    // 해석된 명목 선언의 본문이 생략됐을 때만 필드 사용 위치를 문서 조각으로 보고한다.
    // 완전한 선언의 오타나 비공개 필드는 호출자가 일반 진단으로 처리한다.
    [[noreturn]] void omitted_field(const StructInfo& structure, const std::string& field, Position pos) const {
        fail(pos, "E_DOC_FRAGMENT", "field `" + field + "` of struct `" + spelled(structure, pos.file) +
             "` needs its omitted declaration. Declare the field or mark the document example as a fragment");
    }

    Type check_field(const Expr& e, const Scope& scope) {
        const auto& target = e.args.front();
        const bool shared = shared_structure_place(target, scope);
        const Type receiver = shared && target.kind == Expr::Kind::Name
            ? check_name(target, scope, true) : check_expr(target, scope);
        if (receiver.kind == Kind::Never) return record(e, receiver);
        if (receiver.kind != Kind::Struct) {
            fail(e.pos, is_protected(receiver) ? "E_PHI" : "E_TYPE",
                 "field `" + e.text + "` is not available on " + type_text(receiver));
        }
        const auto& structure = *receiver.structure;
        const bool numbered = !e.text.empty() && is_integer_literal(e.text);
        if (numbered && !structure.tuple)
            fail(e.pos, "E_TYPE", "a numbered field needs a tuple, got " + type_text(receiver));
        const auto found = structure.field_indices.find(field_key(e.text));
        if (found == structure.field_indices.end()) {
            if (structure.decl->omitted_body) omitted_field(structure, e.text, e.pos);
            fail(e.pos, "E_NAME", "`" + spelled(structure, e.pos.file) + "` has no field `" + e.text + "`");
        }
        ExprInfo info;
        info.field_index = found->second;
        info.type = structure.fields[info.field_index];
        // 다른 모듈의 구조체는 `export` 필드만 읽을 수 있다. 값의 타입을 적었는지 추론했는지와 무관하다.
        if (structure.decl->pos.file != e.pos.file) {
            const std::string what = "field `" + e.text + "` of `" + spelled(structure, e.pos.file) + "`";
            if (!structure.decl->fields.at(info.field_index).exported) {
                fail(e.pos, "E_MODULE_PRIVATE",
                     what + " is private to its module; the module must declare it `export " + e.text +
                         ": ...` to let other modules read it");
            }
            require_visible(info.type, e.pos, what);
        }
        const Kind leaf = leaf_type(info.type).kind;
        if (shared && (leaf == Kind::Atomic || leaf == Kind::Channel))
            fail(e.pos, "E_BORROW", "a shared structure parameter cannot expose a mutable shared handle");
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

    Type check_result_constructor(const Expr& e, const Scope& scope, const Type* expect, const std::string& path) {
        require_positional(e, path);
        if (!expect || !is_checked_result(*expect))
            fail(e.pos, "E_TYPE", "Result construction needs an expected Result type");
        const bool success = path == "Ok" || path == "Result::Ok";
        if (success && (unresolved_result(*expect) ||
            (is_unit_result(*expect) && e.args.size() == 1 &&
             (e.args.front().kind == Expr::Kind::Unit || analysis_.inferred_results.contains(current_function_))))) {
            if (e.args.size() > 1) require_arity(e, path, 1, e.args.size());
            const Position at = e.args.empty() ? e.pos : e.args.front().pos;
            const Type payload = e.args.empty() ? void_type() : check_expr(e.args.front(), scope);
            require_storable_text(payload, at);
            if (payload.kind == Kind::Never) {
                ExprInfo info;
                info.type = payload;
                info.unit_result_argument = true;
                return record(e, std::move(info));
            }
            if (unresolved_result(*expect)) finish_result(payload, at);
            else require_signature_type(void_type(), payload, at, "Result success value");
            ExprInfo info;
            info.type = *expect;
            info.variant = &expect->structure->variants.front();
            info.unit_result_argument = payload.kind == Kind::Void && !e.args.empty();
            if (payload.kind != Kind::Void) info.field_indices.push_back(0);
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        const auto form = lookup_variant(*expect->structure, path, e.pos).decl->form;
        return check_variant(e, scope, *expect->structure, form);
    }

    Type check_some(const Expr& e, const Scope& scope, bool want_i32, const Type* expect, const std::string& path) {
        require_positional(e, path);
        require_arity(e, path, 1, e.args.size());
        if (expect && is_option(*expect))
            return check_variant(e, scope, *expect->structure, VariantForm::Tuple);
        const Expr& arg = e.args.front();
        const Type payload = check_expr(arg, scope, want_i32);
        require_storable_text(payload, arg.pos);
        const StructInfo& owner = option_type(payload, arg.pos);
        ExprInfo info;
        info.type = struct_type(owner);
        info.variant = &owner.variants.front();
        info.field_indices.push_back(0);
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }

    Type check_call(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
        if (e.closure_invocation) {
            const auto& closure = check_closure(e, scope);
            return check_user_call(e, closure.body, "closure", scope, &closure);
        }
        const std::string path = compact(e.text);
        capture_contextual_none(e, scope);
        if (const auto* local = scope.find(path); local && local->closure) {
            if (in_contract_ && local->closure->access != CaptureAccess::Read && predicate_outer_->find(path) == local)
                fail(e.pos, "E_TYPE", "a contract or assert cannot call a FnMut or FnOnce closure");
            return check_user_call(e, local->closure->body, path, scope, local->closure);
        }
        if (local_functions_)
            if (const auto* local = local_functions_->find(path))
                return check_user_call(e, **local, path, scope);
        if (e.text.find("::") == e.text.rfind("::") && named_constant(e))
            fail(e.pos, "E_NAME", "`" + e.text + "` is a constant and cannot be called");
        if (const auto* range = bounded_range_owner(path, e.pos))
            return check_bounded_range_constructor(e, path, scope, *range);
        if (const auto ext_it = extern_functions_.find(path); ext_it != extern_functions_.end()) {
            if (unsafe_depth_ == 0) {
                fail(e.pos, "E_TYPE",
                     "extern \"C\" function `" + path + "` can only be called inside a #[safety(\"...\")] unsafe block");
            }
            const Signature& sig = ext_it->second;
            require_arity(e, path, sig.params.size(), e.args.size());
            for (std::size_t i = 0; i < sig.params.size(); ++i) {
                const Type actual = check_expected(e.args[i], scope, sig.params[i]);
                require_assignable(sig.params[i], actual, e.args[i].pos,
                                   "argument " + std::to_string(i + 1) + " of extern `" + path + "`");
            }
            ExprInfo info;
            info.type = sig.result;
            info.extern_callee = path;
            return record(e, std::move(info));
        }
        if (const Function* associated = associated_callee(path, e.pos))
            return check_user_call(e, *associated, path, scope);
        const auto* owner = enum_owner(path, e.pos);
        if (checking_constant_value_ || (current_function_ && current_function_->is_constexpr)) {
            if (const Function* imported = module_callee(e, path, owner))
                return check_user_call(e, *imported, path, scope);
            const auto local = analysis_.functions.find(scoped_name(e.pos.file, path));
            if (!owner && local != analysis_.functions.end() && local->second->associated_type.empty())
                return check_user_call(e, *local->second, path, scope);
            fail(e.pos, "E_TYPE", "a compile-time scalar expression can only call a visible constexpr fn");
        }
        if (owner && owner->variant_indices.contains(variant_name(path)))
            return check_variant(e, scope, *owner, VariantForm::Tuple);
        if (!owner && (path == "Result::Ok" || path == "Result::Err") &&
            !imported_module("Result", path, e.pos))
            return check_result_constructor(e, scope, expect, path);
        if (!owner && path == "Option::Some" && !imported_module("Option", path, e.pos))
            return check_some(e, scope, want_i32, expect, path);
        ExprInfo info;

        if (builtin_duration_constructor(e))
            return check_duration_conversion(e, path, scope);

        constexpr std::string_view arc_open = "Arc::<", arc_close = ">::new";
        const bool arc_explicit = path.starts_with(arc_open) && path.ends_with(arc_close);
        if (!owner && (path == "Arc::new" || arc_explicit) && !imported_module("Arc", path, e.pos)) {
            require_arity(e, path, 1, e.args.size());
            const Expr& arg = e.args.front();
            std::optional<Type> explicit_type;
            if (arc_explicit) explicit_type = scoped_type(std::string_view(path).substr(arc_open.size(),
                path.size() - arc_open.size() - arc_close.size()), e.pos);
            const Type* expected = explicit_type ? &*explicit_type : expect && is_arc(*expect)
                ? &expect->structure->fields.front() : nullptr;
            const Type actual = expected ? check_expected(arg, scope, *expected) : check_expr(arg, scope);
            if (actual.kind == Kind::Never) return record(e, actual);
            if (actual.shared_structure || actual.exclusive_structure)
                fail(arg.pos, "E_BORROW", "Arc::new needs an owned value");
            if (expected) require_signature_type(*expected, actual, arg.pos, "Arc payload");
            require_storable_text(actual, arg.pos);
            const Type& payload = expected ? *expected : actual;
            info.builtin = Builtin::ArcNew;
            info.type = struct_type(arc_type(payload, arg.pos));
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }

        if (path == "u8::try_from" && !imported_module("u8", path, e.pos)) {
            require_arity(e, path, 1, e.args.size());
            const auto input = simple_type(Kind::Int32);
            require_assignable(input, check_expected(e.args[0], scope, input), e.args[0].pos, path);
            info.type = checked_result_type(true);
            info.builtin = Builtin::TryFromU8;
            return record(e, std::move(info));
        }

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

        if (path == "dev::breakpoint_if" || path == "dev::trace") {
            require_arity(e, path, 1, e.args.size());
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot call `" + path + "`");
            const std::string& current_mod =
                (current_function_ && current_function_->pos.file != 0 && current_function_->pos.file < program_.modules.size())
                    ? program_.modules[current_function_->pos.file].name
                    : program_.module_name;
            const bool allowed = (current_function_ && current_function_->is_test) || is_dev_module_name(current_mod);
            if (!allowed) {
                fail(e.pos, "E_PROFILE",
                     "`" + path + "` is only allowed in `#[test]` functions or dev/test modules; remove development hooks from product modules");
            }
            if (path == "dev::breakpoint_if") {
                const Type t = check_expected(e.args[0], scope, simple_type(Kind::Bool));
                require_assignable(simple_type(Kind::Bool), t, e.args[0].pos, "condition of `dev::breakpoint_if`");
                info.builtin = Builtin::DevBreakpointIf;
            } else {
                const Type t = check_expr(e.args[0], scope);
                require_value(t, e.args[0].pos, "`dev::trace`");
                if (is_protected(t)) {
                    fail(e.args[0].pos, "E_PHI",
                         "`dev::trace` would output protected " + type_text(t) +
                             "; remove the protected value from the trace");
                }
                require_assignable(simple_type(Kind::Text), t, e.args[0].pos, "message of `dev::trace`");
                info.builtin = Builtin::DevTrace;
            }
            info.type = void_type();
            return record(e, std::move(info));
        }

        if (path == "task::supervise") {
            require_arity(e, path, 4, e.args.size());
            if (immediate_ != &e) {
                fail(e.pos, "E_TYPE",
                     "`task::supervise(...)` must be awaited directly in an async function: write "
                     "`task::supervise(max_restarts, within_ticks, child(...), on_failure).await`");
            }
            require_task_context(e.pos, "`task::supervise`");
            const Type i32 = simple_type(Kind::Int32);
            const Type max_t = check_expected(e.args[0], scope, i32);
            require_assignable(i32, max_t, e.args[0].pos, "max_restarts of `task::supervise`");
            const Type win_t = check_expected(e.args[1], scope, i32);
            require_assignable(i32, win_t, e.args[1].pos, "within_ticks of `task::supervise`");

            const Expr& child = e.args[2];
            if (child.kind != Expr::Kind::Call) {
                fail(child.pos, "E_TYPE",
                     "`task::supervise` needs a direct call of an async function returning void as its 3rd argument");
            }
            check_operand(child, scope);
            const ExprInfo& child_info = analysis_.exprs.at(&child);
            if (!child_info.callee || !child_info.callee->is_async) {
                fail(child.pos, "E_TYPE",
                     "`task::supervise` child must be an async function; `" + compact(child.text) + "` is not async");
            }
            const Signature& child_sig = analysis_.signatures.at(child_info.callee);
            if (child_sig.result.kind != Kind::Void) {
                fail(child.pos, "E_TYPE",
                     "a supervised child task must return void, but `" + child_info.callee->name + "` returns " +
                         type_text(child_sig.result));
            }
            for (std::size_t idx = 0; idx < child_sig.params.size(); ++idx) {
                if (is_owned(child_sig.params[idx])) {
                    fail(child.pos, "E_MOVE",
                         "cannot pass move-only " + type_text(child_sig.params[idx]) +
                             " to a supervised child task; supervised tasks must be restartable with copyable arguments");
                }
            }
            note_call(*child_info.callee, child.pos, "supervised child task");

            const Expr& handler = e.args[3];
            if (handler.kind != Expr::Kind::Name) {
                fail(handler.pos, "E_TYPE",
                     "`task::supervise` 4th argument must be a failure handler function name `fn(i32)`");
            }
            const Function* on_fail = module_callee(handler, handler.text, nullptr);
            if (!on_fail) {
                auto fit = analysis_.functions.find(scoped_name(handler.pos.file, handler.text));
                if (fit != analysis_.functions.end() && fit->second->associated_type.empty()) on_fail = fit->second;
            }
            if (!on_fail || on_fail->is_async) {
                fail(handler.pos, "E_TYPE",
                     "`task::supervise` failure handler must be a synchronous function `fn(i32)`");
            }
            const Signature& fail_sig = analysis_.signatures.at(on_fail);
            if (fail_sig.params.size() != 1 || fail_sig.params[0].kind != Kind::Int32 || fail_sig.params[0].quantity ||
                fail_sig.result.kind != Kind::Void) {
                fail(handler.pos, "E_TYPE",
                     "`task::supervise` failure handler must have signature `fn(i32)` returning void");
            }
            note_call(*on_fail, handler.pos, "supervisor failure handler");
            note_task_effect();
            ExprInfo handler_info;
            handler_info.type = void_type();
            record(handler, std::move(handler_info));

            info.builtin = Builtin::TaskSupervise;
            info.callee = child_info.callee;
            info.secondary_callee = on_fail;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }

        if (path == "channel::bounded") {
            require_arity(e, path, 1, e.args.size());
            const Type i32 = simple_type(Kind::Int32);
            const Type t = check_expected(e.args[0], scope, i32);
            require_assignable(i32, t, e.args[0].pos, "capacity of `channel::bounded`");
            // 용량의 유효성은 평가할 때 검사한다.
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot create a channel");
            note_task_effect();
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
            // 음수 마감 시각은 평가할 때 보고한다.
            note_task_effect();
            info.builtin = Builtin::SleepUntil;
            info.type = void_type();
            return record(e, std::move(info));
        }

        if (path == "time::now") {
            require_arity(e, path, 0, e.args.size());
            // 시계 읽기는 절대 일시 중단하지 않지만 스케줄러를 관찰한다.
            if (in_contract_) {
                fail(e.pos, "E_TYPE",
                     "a contract or assert predicate cannot read the clock with `time::now()`");
            }
            note_task_effect();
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

        if (auto live = check_live_call(e, path, scope)) return *live;
        if (text_observer(path)) {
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
        if (path == "loinc::parse" || path == "snomed::parse" || path == "kcd8::parse" || path == "kcd9::parse") {
            require_arity(e, path, 1, e.args.size());
            const Type actual = check_expected(e.args.front(), scope, simple_type(Kind::Text));
            require_assignable(simple_type(Kind::Text), actual, e.args.front().pos, "argument of `" + path + "`");
            const Kind code_kind = path == "loinc::parse"    ? Kind::LoincCode
                                   : path == "snomed::parse" ? Kind::SnomedCode
                                   : path == "kcd8::parse"   ? Kind::Kcd8Code
                                                             : Kind::Kcd9Code;
            ExprInfo info;
            info.builtin = Builtin::CodeParse;
            info.type = actual.kind == Kind::Never
                            ? actual
                            : struct_type(*explicit_result(simple_type(code_kind), parse_error_type(), e.pos));
            return record(e, std::move(info));
        }
        if (path == "Phi::new") {
            std::optional<Type> expected_inner;
            if (expect && expect->kind == Kind::Phi) expected_inner = phi_inner(*expect);
            Type inner = check_protect_constructor(e, path, scope, expected_inner ? &*expected_inner : nullptr);
            info.builtin = Builtin::PhiNew;
            info.type = inner.kind == Kind::Never ? inner : phi_type(std::move(inner));
            return record(e, std::move(info));
        }

        std::string base;
        std::string rest;
        std::vector<std::string> params;
        if (path.starts_with("Vec::<") && path.ends_with(">::new")) {
            require_arity(e, path, 0, e.args.size());
            constexpr std::string_view prefix = "Vec::", suffix = "::new";
            info.type = resolve_type({e.pos, "Vec" + path.substr(prefix.size(), path.size() - prefix.size() - suffix.size())});
            info.builtin = Builtin::VecNew;
            return record(e, std::move(info));
        }
        if (split_generic(path, base, params, rest)) {
            if (base == "Phi" && rest == "::new" && params.size() == 1) {
                if (params[0] == "str" || params[0] == "&str" || params[0] == "String") {
                    const Type str_t = simple_type(Kind::Text);
                    check_protect_constructor(e, path, scope, &str_t);
                    info.builtin = Builtin::PhiNew;
                    info.type = simple_type(Kind::Phi);
                    return record(e, std::move(info));
                }
                Type target = resolve_type({e.pos, params[0]});
                if (target.kind == Kind::Void) fail(e.pos, "E_TYPE", "Phi<T> cannot wrap void");
                if (target.kind == Kind::Phi) fail(e.pos, "E_TYPE", "nested Phi<Phi<...>> is not allowed");
                check_protect_constructor(e, path, scope, &target);
                info.builtin = Builtin::PhiNew;
                info.type = phi_type(std::move(target));
                return record(e, std::move(info));
            }
            if (base == "Point3" && rest == "::new" && params.size() == 1) {
                const Frame frame = parse_frame(params[0], e.pos, named_type());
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
                const Frame from = parse_frame(params[0], e.pos, named_type());
                const Frame to = parse_frame(params[1], e.pos, named_type());
                require_builtin_affine(from, to, e.pos);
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

        if (const Function* imported = module_callee(e, path, owner)) {
            const Function& target = imported->type_parameter
                ? specialize_quantity_function(*imported, e, scope)
                : *imported;
            return check_user_call(e, target, path, scope);
        }
        auto it = analysis_.functions.find(scoped_name(e.pos.file, path));
        if (it != analysis_.functions.end() && !it->second->associated_type.empty()) it = analysis_.functions.end();
        if (it == analysis_.functions.end() && !owner && path == "String::from") {
            require_arity(e, path, 1, e.args.size());
            const Type input = check_expr(e.args.front(), scope);
            require_assignable(simple_type(Kind::Text), input, e.args.front().pos, "String::from argument");
            return check_owned_text_copy(e, input);
        }
        if (it == analysis_.functions.end() && !owner && path == "Cell::new") {
            require_arity(e, path, 1, e.args.size());
            const Type i32 = simple_type(Kind::Int32);
            const Type t = check_expected(e.args[0], scope, i32);
            require_assignable(i32, t, e.args[0].pos, "initial value of `Cell::new`");
            info.builtin = Builtin::CellNew;
            info.type = simple_type(Kind::Cell);
            return record(e, std::move(info));
        }
        if (it == analysis_.functions.end()) {
            if (owner) fail(e.pos, "E_NAME", "unknown enum variant `" + path + "`");
            if (bare_result_variant(path) || path == "Some") {
                if (const auto* local = scope.find(path))
                    fail(e.pos, "E_TYPE", "binding `" + path + "` of type " + type_text(*local) + " is not callable");
                return path == "Some" ? check_some(e, scope, want_i32, expect, path) :
                    check_result_constructor(e, scope, expect, path);
            }
            if (const std::string hint = enum_path_hint(path, e.pos); !hint.empty())
                fail(e.pos, "E_NAME", "unknown enum variant `" + path + "`" + hint);
            if (const auto sep = path.find("::"); sep != std::string::npos) {
                const std::string qualifier = path.substr(0, sep);
                // 다른 소스가 가져온 모듈인지는 알리지 않는다. 이 소스에서 보이는 이름만으로 설명한다.
                if (!is_builtin_namespace(qualifier) && path.find('<') == std::string::npos) {
                    fail(e.pos, "E_NAME",
                         "unknown function `" + path + "`; `" + qualifier +
                             "` is not a built-in namespace, an enum of this file or the qualifier of a module "
                             "imported by this file; a call into another module needs " + direct_import_hint(qualifier, e.pos));
                }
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
                     "(...)` or check the spelling" + imported_hint(e.pos.file, path));
        }
        const Function& target = it->second->type_parameter
            ? specialize_quantity_function(*it->second, e, scope)
            : *it->second;
        return check_user_call(e, target, path, scope);
    }

    // 인자 목록은 소스 순서 그대로 두고 슬롯 대응만 만든다. 생략된 슬롯에는 선언에서
    // 검사한 기본식을 연결한다. 클로저 캡처의 숨은 슬롯은 이름 인자에서 접근할 수 없다.
    const StructInfo* bounded_range_owner(const std::string& path, Position at) const {
        const auto last = path.rfind("::");
        if (last == path.npos) return nullptr;
        const std::string_view member = std::string_view(path).substr(last + 2);
        if (member != "new" && member != "of" && member != "from_str") return nullptr;
        const std::string name = path.substr(0, last);
        const auto first = name.find("::");
        const StructInfo* owner;
        if (first == name.npos) {
            if (!is_identifier(name)) return nullptr;
            if (const auto* local = local_types_ ? local_types_->find(name) : nullptr) {
                owner = *local;
            } else if (const auto found = analysis_.structures.find(scoped_name(at.file, name));
                       found != analysis_.structures.end()) {
                owner = &found->second;
            } else {
                owner = selected_type(name, at);
            }
        } else {
            const auto qualifier = name.substr(0, first);
            const auto type = name.substr(first + 2);
            if (!is_identifier(qualifier) || !is_identifier(type)) return nullptr;
            owner = foreign_type(qualifier, type, path, at);
        }
        return owner && owner->bounded_range ? owner : nullptr;
    }

    Type check_bounded_range_constructor(const Expr& e, const std::string& path, const Scope& scope,
                                         const StructInfo& range) {
        require_arity(e, path, 1, e.args.size());
        const Expr& arg = e.args.front();
        const auto& underlying = range.bounded_range->base;
        if (path.ends_with("::new")) {
            if (checking_constant_value_ || (current_function_ && current_function_->is_constexpr))
                fail(e.pos, "E_TYPE", "constant range values must use `of`");
            const auto actual = check_expected(arg, scope, underlying);
            require_signature_type(underlying, actual, arg.pos, "argument of `" + path + "`");
            ExprInfo info;
            info.builtin = Builtin::BoundedRangeNew;
            info.type = actual.kind == Kind::Never ? actual :
                struct_type(*explicit_result(struct_type(range), checked_error_type(), e.pos));
            return record(e, std::move(info));
        }
        if (path.ends_with("::from_str")) {
            if (checking_constant_value_ || (current_function_ && current_function_->is_constexpr))
                fail(e.pos, "E_TYPE", "constant range values must use `of`");
            if (!std::holds_alternative<RangeBounds<std::int64_t>>(range.bounded_range->bounds))
                fail(e.pos, "E_TYPE", "`from_str` is only supported for integer range types");
            const auto actual = check_expected(arg, scope, simple_type(Kind::Text));
            require_signature_type(simple_type(Kind::Text), actual, arg.pos, "argument of `" + path + "`");
            ExprInfo info;
            info.builtin = Builtin::BoundedRangeFromStr;
            info.type = actual.kind == Kind::Never ? actual :
                struct_type(*explicit_result(struct_type(range), parse_error_type(), e.pos));
            return record(e, std::move(info));
        }

        ExprInfo value;
        if (is_unsigned_integer(underlying.kind)) {
            value.unsigned_literal = check_const_unsigned(arg, underlying, true, &scope);
        } else {
            require_constant_expression(arg, &scope);
            require_signature_type(underlying, check_constant_value(arg, scope, underlying), arg.pos,
                                   "argument of `" + path + "`");
            value = fold_constant(arg);
        }
        const auto reject = [&](std::string lower, std::string upper, bool inclusive) {
            fail(arg.pos, "E_TYPE", "constant is outside `" + type_text(struct_type(range)) + "` range " +
                 lower + (inclusive ? "..=" : "..") + upper);
        };
        ExprInfo result;
        if (const auto* bounds = std::get_if<RangeBounds<float>>(&range.bounded_range->bounds)) {
            const auto bounded = std::get<float>(value.constant_scalar);
            if (!bounds->contains(bounded))
                reject(format_float32(bounds->lower), format_float32(bounds->upper), bounds->inclusive);
            result.f32_literal = bounded;
        } else {
            const auto& integers = std::get<RangeBounds<std::int64_t>>(range.bounded_range->bounds);
            const auto bounded = value.unsigned_literal ? static_cast<std::int64_t>(*value.unsigned_literal) :
                value.i64_literal ? *value.i64_literal : static_cast<std::int64_t>(*value.i32_literal);
            if (!integers.contains(bounded))
                reject(std::to_string(integers.lower), std::to_string(integers.upper), integers.inclusive);
        }
        result.type = struct_type(range);
        result.i32_literal = value.i32_literal;
        result.i64_literal = value.i64_literal;
        result.unsigned_literal = value.unsigned_literal;
        return record(e, std::move(result));
    }

    Type check_duration_conversion(const Expr& e, const std::string& path, const Scope& scope) {
        static const Function signature = [] {
            Function fn{};
            fn.params.resize(2);
            fn.params[0].name = "seconds";
            fn.params[1].name = "round";
            return fn;
        }();
        if (e.argument_labels.empty())
            fail(e.pos, "E_TYPE", "`Duration::from_secs_f64` requires explicit `round: Nearest`");
        ExprInfo info;
        bind_arguments(e, signature, path, 0, info, false);
        const auto seconds_slot = info.argument_slot(0) == 0 ? 0 : 1;
        const auto mode_slot = 1 - seconds_slot;
        const Expr& mode = e.args[mode_slot];
        if (e.argument_labels[mode_slot].name != "round" || mode.kind != Expr::Kind::Name ||
            mode.text != "Nearest" || scope.find(mode.text) || named_constant(mode))
            fail(mode.pos, "E_TYPE", "the rounding mode must be explicitly written as `round: Nearest`");
        record(mode, void_type()); // 모드는 런타임에 평가하는 값이 아니다.
        const Expr& seconds = e.args[seconds_slot];
        const Type input = check_expr(seconds, scope);
        const Type expected = number_type(Unit{}, false);
        require_signature_type(expected, input, seconds.pos, "seconds");
        if (input.quantity)
            fail(seconds.pos, "E_UNIT", "seconds must be an f64 without a unit");
        info.type = input.kind == Kind::Never ? input : duration_type();
        info.builtin = Builtin::DurationFromSeconds;
        return record(e, std::move(info));
    }

    void bind_arguments(const Expr& e, const Function& fn, const std::string& path,
                        std::size_t hidden, ExprInfo& info, bool resolve_defaults = true) {
        const std::size_t count = fn.params.size() - hidden;
        const bool named = !e.argument_labels.empty();
        // 멈춘 네이티브 셀을 리로드에서 다시 검사할 때에는 해당 호출에 이미
        // 컴파일된 상수도 포함해야 한다.
        const ExprInfo* frozen = nullptr;
        if (resolve_defaults && compiled_cell_) {
            const auto old = compiled_cell_->exprs.find(&e);
            if (old != compiled_cell_->exprs.end() && !old->second.default_arguments.empty()) frozen = &old->second;
        }
        if (!named && ((!frozen && fn.defaults.empty()) || e.args.size() >= count)) {
            const std::size_t receiver = fn.has_receiver() ? 1 : 0;
            require_arity(e, path, count - receiver, e.args.size() - receiver);
            return;
        }
        const auto first = fn.params.begin() + static_cast<std::ptrdiff_t>(hidden);
        std::vector<bool> supplied(count);
        if (named) info.argument_slots.reserve(e.args.size());
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const FieldName* label = named && !e.argument_labels[i].name.empty() ? &e.argument_labels[i] : nullptr;
            std::size_t slot = i;
            if (label) {
                const auto parameter = std::find_if(first, fn.params.end(), [&](const Parameter& item) {
                    return item.name == label->name;
                });
                if (parameter == fn.params.end())
                    fail(label->pos, "E_NAME", "`" + path + "` has no parameter named `" + label->name + "`");
                slot = static_cast<std::size_t>(parameter - first);
                if (supplied[slot])
                    fail(label->pos, "E_TYPE", "argument for parameter `" + label->name +
                         "` of `" + path + "` is supplied more than once");
            } else if (slot >= count) {
                fail(e.args[i].pos, "E_TYPE", "`" + path + "` has no parameter for this positional argument");
            }
            supplied[slot] = true;
            if (named) info.argument_slots.push_back(slot);
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (supplied[i]) continue;
            if (frozen) {
                const auto old = std::ranges::find_if(frozen->default_arguments, [&](const auto& arg) { return arg.first == i; });
                if (old != frozen->default_arguments.end()) {
                    check_default(*old->second, fn, hidden + i, e.pos);
                    uses_frozen_defaults_ = true;
                    info.default_arguments.push_back(*old);
                    continue;
                }
            }
            if (fn.defaults.empty() || !fn.defaults[hidden + i])
                fail(e.pos, "E_TYPE", "missing argument for parameter `" + fn.params[hidden + i].name +
                     "` of `" + path + "`");
            const auto& value = *fn.defaults[hidden + i];
            if (resolve_defaults && current_function_->parameter_default) check_default(value, fn, hidden + i, e.pos);
            info.default_arguments.emplace_back(i, &value);
        }
    }

    // 인자와 결과는 같은 모듈 안의 호출과 같은 규칙으로 검사한다. path는 작성한 호출 경로이며 진단에 그대로 쓴다.
    Type check_user_call(const Expr& e, const Function& fn, const std::string& path, const Scope& scope,
                         const ClosureInfo* closure = nullptr, const Type* checked_receiver = nullptr) {
        const bool constant_call = checking_constant_value_ || (current_function_ && current_function_->is_constexpr);
        if (constant_call && !fn.is_constexpr)
            fail(e.pos, "E_TYPE", "a constant expression can only call a constexpr fn");
        ExprInfo info;
        const std::size_t hidden = closure ? closure->captures.size() : 0;
        const Signature& sig = analysis_.signatures.at(&fn);
        // 공유 구조체를 빌리는 퓨처는 수신자와 같이 그 자리에서 기다려야 하며 폐기하거나 태스크로 보낼 수 없다.
        const bool borrows = fn.borrowed_receiver() ||
            std::ranges::any_of(sig.params, [](const Type& t) { return t.shared_structure; });
        info.discarded_async_call = fn.is_async && discarded_call_ == &e && !borrows && hidden == 0;
        if (fn.is_async && immediate_ != &e && !info.discarded_async_call) {
            fail(e.pos, "E_TYPE",
                 "`" + path + "` is an async " + (closure ? "closure" : "function") + "; await the call directly (`" + path +
                     "(...).await`)" + ((fn.has_receiver() || closure || borrows) ? "" : " or spawn it in a task scope") +
                     ", this call does not produce a storable future");
        }
        bind_arguments(e, fn, path, hidden, info);
        if (analysis_.inferred_results.contains(&fn)) {
            infer_result(fn, e.pos);
            if (fn.pos.file != e.pos.file) require_visible(sig.result, e.pos, "the result of `" + path + "`");
        }
        std::vector<std::pair<std::size_t, std::vector<TextLoan>>> borrowed_text;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const std::size_t param = hidden + info.argument_slot(i);
            const Type& expected = sig.params[param];
            const Type t = e.closure_invocation && e.params[i].type.name.empty()
                ? analysis_.exprs.at(&e.args[i]).type
                : i == 0 && checked_receiver ? *checked_receiver :
                expected.kind == Kind::Closure ? check_callback_argument(e.args[i], scope) :
                expected.shared_structure ? check_shared_structure_argument(e.args[i], scope) :
                expected.kind == Kind::CellRef ? check_cell_reference(e.args[i], scope)
                                               : check_expected(e.args[i], scope, expected);
            const bool method = fn.has_receiver();
            const std::string argument = method && i == 0 ? "receiver" :
                "argument " + std::to_string(i + 1 - (method ? 1 : 0)) + " (`" + fn.params[param].name + "`)";
            require_signature_type(expected, t, e.args[i].pos, argument + " of `" + path + "`");
            if (!t.text_loans.empty()) {
                if (closure && fn.local)
                    fail(e.args[i].pos, "E_BORROW", "a borrowed string cannot be passed to a closure");
                if (fn.is_async || closure || fn.params[param].type.name != "&str")
                    fail(e.args[i].pos, "E_BORROW", "a borrowed string can only be passed to a synchronous &str parameter");
                borrowed_text.emplace_back(param, t.text_loans);
            }
        }
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const auto slot = hidden + info.argument_slot(i);
            if (is_live_handle(sig.params[slot].kind) && is_live_handle_borrow(fn.params[slot].type.name)) {
                check_live_borrow(e.args[i]);
                info.borrowed_args.resize(e.args.size());
                info.borrowed_args[i] = true;
            }
        }
        if (constant_call) check_constant_call(fn, e.pos);
        info.callee = &fn;
        info.closure = closure;
        info.predicate_call = in_contract_;
        for (const auto& argument : info.default_arguments) note_call(*argument.second, e.pos);
        if (info.discarded_async_call) {
            for (const auto& param : sig.params) note_drops(param, e.pos);
            return record(e, std::move(info)); // 호출 프레임 없이 인자 임시값을 문장이 정리한다.
        }
        note_call(fn, e.pos, closure ? path : std::string{});
        info.type = sig.result;
        // 반환한 형식 매개변수의 출처를 현재 호출의 실제 인자 출처로 바꾼다. 출처를
        // 확정하지 못하면 모든 대여 인자를 남긴다. 제외한 슬롯은 리로드 검사에 기록한다.
        if (info.type.kind == Kind::Text && !borrowed_text.empty()) {
            check_function_body(fn);
            for (const auto& [param, loans] : borrowed_text) {
                if (!text_bodies_.at(&fn) || std::ranges::any_of(sig.returned_text, [&](const TextLoan& loan) {
                    return loan.origin == TextLoan::Origin::Parameter && loan.index == param;
                })) {
                    merge_text_loans(info.type.text_loans, loans);
                } else {
                    info.excluded_text_sources.push_back(param);
                }
            }
            if (!info.type.text_loans.empty()) info.type.owned_text = false;
        }
        return record(e, std::move(info));
    }

    // `한정자::함수` 호출을 이 소스가 직접 가져온 모듈의 공개 함수로 해석한다. 한정자가 이 소스의 로컬 import가
    // 아니면 nullptr을 돌려주어 내장 함수와 같은 일반 진단으로 넘긴다. 다른 소스가 가져온 모듈은 여기서 보이지 않는다.
    const Function* module_callee(const Expr& e, const std::string& path, const StructInfo* owner) const {
        const auto sep = path.find("::");
        if (owner) return nullptr;
        if (sep == std::string::npos) {
            const auto* selected = modules::selected_member(program_.modules, e.pos.file, path);
            if (!selected || selected->kind != LinkedExport::Kind::Function) return nullptr;
            const Function& fn = *analysis_.functions.at(scoped_name(selected->owner, selected->member));
            require_imported_signature(fn, e.pos, path);
            return &fn;
        }
        const std::string qualifier = path.substr(0, sep), member = path.substr(sep + 2);
        const auto target = imported_module(qualifier, path, e.pos);
        if (!target) return nullptr;
        const LinkedModule& module = program_.modules.at(*target);
        const auto it = member.find(':') == std::string::npos
            ? analysis_.functions.find(member_key(*target, member, LinkedExport::Kind::Function)) : analysis_.functions.end();
        if (it == analysis_.functions.end())
            fail(e.pos, "E_NAME", "module `" + module.name + "` has no function `" + member + "`");
        const Function& fn = *it->second;
        if (!fn.exported) {
            fail(e.pos, "E_MODULE_PRIVATE",
                 "`" + member + "` is private to module `" + module.name + "`; declare it `export fn " + member +
                     "` to call it from another module");
        }
        // 공개 함수의 서명은 호출하는 쪽에 값의 타입을 드러낸다. 비공개 타입이 있는 공개 함수는 선언해도 되지만,
        // 다른 모듈에서 부를 수는 없다. 공개 타입의 값은 호출하는 쪽이 그 타입의 모듈을 가져오지 않아도 받는다.
        require_imported_signature(fn, e.pos, path);
        return &fn;
    }

    void require_imported_signature(const Function& fn, Position pos, const std::string& path) const {
        const Signature& sig = analysis_.signatures.at(&fn);
        require_visible(sig.result, pos, "the result of `" + path + "`");
        for (std::size_t i = 0; i < sig.params.size(); ++i)
            require_visible(sig.params[i], pos, "parameter `" + fn.params[i].name + "` of `" + path + "`");
    }

    // 직접 가져온 모듈이 같은 이름의 함수를 공개하면 한정자를 붙인 호출을 알려 준다. 비공개 함수와
    // 간접으로 연결된 모듈의 이름은 드러내지 않는다.
    std::string imported_hint(std::uint32_t file, const std::string& name) const {
        if (program_.modules.empty() || name.find(':') != std::string::npos) return {};
        std::string hint;
        for (const auto& [qualifier, target] : program_.modules.at(file).imports) {
            const auto it = analysis_.functions.find(member_key(target, name, LinkedExport::Kind::Function));
            if (it != analysis_.functions.end() && it->second->exported)
                hint += (hint.empty() ? "; an imported module exports it as `" : "` or `") + qualifier + "::" + name;
        }
        return hint.empty() ? hint : hint + "`";
    }

    static void check_live_borrow(const Expr& arg) {
        if (arg.kind != Expr::Kind::Name || arg.text.find("::") != std::string::npos)
            fail(arg.pos, "E_MOVE", "borrow requires a named local resource; bind the value before this call");
    }

    std::optional<Type> check_live_call(const Expr& e, const std::string& path, const Scope& scope) {
        if (const auto sep = path.find("::"); sep != std::string::npos &&
            imported_module(path.substr(0, sep), path, e.pos))
            return std::nullopt;
        using enum Kind;
        using L = live_io::Op;
        struct LiveCall {
            std::string_view name;
            L op;
            Kind result;
            std::initializer_list<Kind> params;
            bool consumes = false;
        };
        static const LiveCall calls[] = {
            {"bytes::new", L::BytesNew, Bytes, {Int32}},
            {"bytes::from_text", L::BytesFromText, Bytes, {Text, Int32}},
            {"bytes::to_text", L::BytesToText, Text, {Bytes}},
            {"file::read", L::FileRead, Int32, {Text, Bytes}},
            {"file::publish_new", L::FilePublishNew, Int32, {Text, Bytes}},
            {"file::write", L::FileWrite, Int32, {Text, Bytes}},
            {"file::append", L::FileAppend, Int32, {Text, Bytes}},
            {"file::exists", L::FileExists, Int32, {Text}},
            {"file::size", L::FileSize, Int64, {Text}},
            {"file::remove", L::FileRemove, Int32, {Text}},
            {"fs::mkdir_all", L::FsMkdirAll, Int32, {Text}},
            {"fs::list_dir", L::FsListDir, Text, {Text}},
            {"bytes::len", L::BytesLen, Int32, {Bytes}},
            {"bytes::get", L::BytesGet, Int32, {Bytes, Int32}},
            {"bytes::push", L::BytesPush, Void, {Bytes, Int32}},
            {"bytes::clear", L::BytesClear, Void, {Bytes}},
            {"bytes::drop", L::BytesClear, Void, {Bytes}, true},
            {"tcp::listen_loopback_plaintext", L::Listen, TcpListener, {Int32}},
            {"tcp::listen_addr", L::ListenAddr, TcpListener, {Text, Int32}},
            {"tcp::port", L::Port, Int32, {TcpListener}},
            {"tcp::accept", L::Accept, TcpStream, {TcpListener, Int32}},
            {"tcp::connect_loopback_plaintext", L::Connect, TcpStream, {Int32, Int32}},
            {"tcp::try_connect_loopback_plaintext", L::TryConnect, TcpStream, {Int32, Int32}},
            {"tcp::connect_addr", L::ConnectAddr, TcpStream, {Text, Int32, Int32}},
            {"tcp::try_connect_addr", L::TryConnectAddr, TcpStream, {Text, Int32, Int32}},
            {"tcp::connect_status", L::ConnectStatus, Int32, {TcpStream}},
            {"tcp::read", L::Read, Int32, {TcpStream, Bytes, Int32, Int32}},
            {"tcp::write", L::Write, Int32, {TcpStream, Bytes, Int32}},
            {"tcp::close_stream", L::Write, Void, {TcpStream}, true},
            {"tcp::close_listener", L::Listen, Void, {TcpListener}, true},
            {"term::is_tty", L::TermIsTty, Int32, {}},
            {"term::open", L::TermOpen, Terminal, {}},
            {"term::close", L::TermOpen, Void, {Terminal}, true},
            {"term::cols", L::TermCols, Int32, {Terminal}},
            {"term::rows", L::TermRows, Int32, {Terminal}},
            {"term::write", L::TermWrite, Int32, {Terminal, Bytes}},
            {"term::read_event", L::TermReadEvent, Int32, {Terminal, Int32}},
            {"env::arg_count", L::EnvArgCount, Int32, {}},
            {"env::arg", L::EnvArg, Text, {Int32}},
            {"env::has", L::EnvHas, Int32, {Text}},
            {"env::get", L::EnvGet, Text, {Text}},
            {"io::eprintln", L::IoEprintln, Void, {Text}},
            {"time::now_unix_ms", L::TimeNowUnixMs, Int64, {}},
            {"time::monotonic_ms", L::TimeMonotonicMs, Int64, {}},
            {"map::new", L::MapNew, StrMap, {}},
            {"map::set", L::MapSet, Void, {StrMap, Text, Text}},
            {"map::get", L::MapGet, Text, {StrMap, Text}},
            {"map::has", L::MapHas, Int32, {StrMap, Text}},
            {"map::remove", L::MapRemove, Int32, {StrMap, Text}},
            {"map::len", L::MapLen, Int32, {StrMap}},
            {"map::keys", L::MapKeys, Text, {StrMap}},
            {"map::drop", L::MapLen, Void, {StrMap}, true},
            {"json::valid", L::JsonValid, Int32, {Text}},
            {"json::has", L::JsonHas, Int32, {Text, Text}},
            {"json::get_str", L::JsonGetStr, Text, {Text, Text}},
            {"json::get_i64", L::JsonGetI64, Int64, {Text, Text}},
            {"json::escape", L::JsonEscape, Text, {Text}},
        };
        const auto call = std::find_if(std::begin(calls), std::end(calls),
                                       [&](const LiveCall& candidate) { return path == candidate.name; });
        if (call == std::end(calls)) return std::nullopt;
        if (in_contract_ || in_cell_)
            fail(e.pos, "E_TYPE", "binary I/O is unavailable in a contract, assert predicate or REPL");
        require_arity(e, path, call->params.size(), e.args.size());
        ExprInfo info;
        std::size_t i = 0;
        for (const auto kind : call->params) {
            const Type expected = simple_type(kind);
            const auto& arg = e.args[i++];
            const bool borrowed = !call->consumes && is_live_handle(kind);
            require_assignable(expected, check_expected(arg, scope, expected), arg.pos,
                               "argument " + std::to_string(i) + " of `" + path + "`");
            if (borrowed) check_live_borrow(arg);
            info.borrowed_args.push_back(borrowed);
        }
        live_io_effects_.insert(current_function_);
        if (!current_function_->parameter_default) analysis_.live_io = true;
        info.builtin = call->consumes ? Builtin::LiveDrop : Builtin::LiveIo;
        info.live_op = call->op;
        info.type = simple_type(call->result);
        return record(e, std::move(info));
    }

    // 순수 텍스트 내장 함수이다. 모든 인자를 순서대로 매개변수 타입(필드 인덱스는
    // i32 문맥)에 대해 검사하므로, 보호된 데이터는 E_PHI로 거부되고
    // 조기 반환하는 인자가 있으면 호출은 never가 된다.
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
        } else if (path == "text::trim") {
            params = {str};
            info.builtin = Builtin::TextTrim;
            info.type = str;
        } else if (path == "text::contains") {
            params = {str, str};
            info.builtin = Builtin::TextContains;
            info.type = simple_type(Kind::Bool);
        } else if (path == "text::starts_with") {
            params = {str, str};
            info.builtin = Builtin::TextStartsWith;
            info.type = simple_type(Kind::Bool);
        } else if (path == "text::ends_with") {
            params = {str, str};
            info.builtin = Builtin::TextEndsWith;
            info.type = simple_type(Kind::Bool);
        } else if (path == "text::replace") {
            params = {str, str, str};
            info.builtin = Builtin::TextReplace;
            info.type = str;
        } else if (path == "text::parse_i32_ok") {
            params = {str};
            info.builtin = Builtin::TextParseI32Ok;
            info.type = simple_type(Kind::Bool);
        } else if (path == "text::parse_i32") {
            params = {str};
            info.builtin = Builtin::TextParseI32;
            info.type = i32;
        } else if (path == "text::parse_i64_ok") {
            params = {str};
            info.builtin = Builtin::TextParseI64Ok;
            info.type = simple_type(Kind::Bool);
        } else if (path == "text::parse_i64") {
            params = {str};
            info.builtin = Builtin::TextParseI64;
            info.type = simple_type(Kind::Int64);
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

    // `Cel::from_absolute(t)`의 결과는 f64[Cel]이고 `DegF::from_absolute(t)`의 결과는 f64[[degF]]다.
    // f64[K]나 f64[[degR]]로 표현한 절대 온도를 온도점으로 바꿀 때 이 두 생성자 중 하나를 쓴다.
    // 인자는 하나이며, 온도 차원의 비율 척도 값이어야 한다.
    // 보호된 값, 단위 없는 f64, 이미 변환한 온도점, 다른 차원의 값은 거부한다.
    // 엔진은 인자를 한 번만 평가한 뒤 배율과 오프셋을 적용한다.
    // 변환에는 각 단위에 정의된 정확한 계수를 사용한다.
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

    // 원자적 연산은 동기적이지만 관찰 가능하므로 순수하지 않다.
    // 원자적 연산은 외부에서 관측할 수 있는 효과다. 계약식에서 수행하지 못하게 하고 함수의 효과 정보에도 기록한다.
    void note_atomic_effect(Position pos, const std::string& what) {
        if (in_contract_) fail(pos, "E_TYPE", "a contract or assert predicate cannot " + what);
        note_task_effect();
    }

    // 스코프·spawn·채널·타이머·시계·원자 연산은 함수의 태스크 효과다. 가져온 모듈에서도 같은 규칙으로 쓰며,
    // 연산의 위치(파일·행·열)는 세 엔진의 태스크 런타임까지 그대로 전달되어 실패를 그 파일의 경로로 보고한다.
    void note_task_effect() {
        task_effects_.insert(current_function_);
    }

    // `.load()` => i32 및 `.store(i32)` => void이며, 둘 다 순차적 일관성을 따른다.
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

    Type check_cell_method(const Expr& e, const Scope& scope) {
        const Expr& receiver = e.args.front();
        if (receiver.kind != Expr::Kind::Name || !scope.find(receiver.text))
            fail(receiver.pos, "E_TYPE", "Cell methods require a named local or parameter");
        const bool setter = e.text == "set";
        require_arity(e, "." + e.text, setter ? 1 : 0, e.args.size() - 1);
        const Type i32 = simple_type(Kind::Int32);
        ExprInfo info;
        info.method = setter ? Method::CellSet : Method::CellGet;
        info.type = setter ? void_type() : i32;
        if (setter) {
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract or assert predicate cannot modify a Cell");
            cell_writes_.insert(current_function_);
            const Type t = check_expected(e.args[1], scope, i32);
            require_assignable(i32, t, e.args[1].pos, "value stored in Cell");
        }
        return record(e, std::move(info));
    }

    Type check_protect_constructor(const Expr& e, const std::string& path, const Scope& scope,
                                   const Type* expected) {
        require_arity(e, path, 1, e.args.size());
        const Type t = expected ? check_expected(e.args[0], scope, *expected) : check_expr(e.args[0], scope);
        if (is_protected(t)) {
            fail(e.args[0].pos, "E_TYPE",
                 "`" + path + "` expects unprotected data but receives already protected " + type_text(t) +
                     "; use `.clone()` to copy a protected value");
        }
        if (t.kind == Kind::Never) return t;
        require_value(t, e.args[0].pos, "`" + path + "`");
        if (expected) {
            require_assignable(*expected, t, e.args[0].pos, "`" + path + "`");
            return *expected;
        }
        return t;
    }

    Type check_owned_text_copy(const Expr& e, const Type& input) {
        ExprInfo info;
        info.builtin = Builtin::StringFrom;
        info.type = input.kind == Kind::Never ? input : owned_string_type();
        return record(e, std::move(info));
    }

    Type check_float_method(const Expr& e, const Scope& scope, const Type& receiver) {
        const std::string path = "." + e.text + "()";
        const bool finite = e.text == "is_finite";
        const bool observe = finite || e.text == "is_nan";
        require_arity(e, path, observe ? 0 : 1, e.args.size() - 1);
        if (receiver.quantity && !finite)
            fail(e.args.front().pos, "E_UNIT", path + " requires a receiver of f64 without a unit");
        if (!observe) {
            const Expr& argument = e.args[1];
            const Type actual = check_expected(argument, scope, receiver);
            if (actual.quantity)
                fail(argument.pos, "E_UNIT", path + " requires an argument of f64 without a unit");
            require_signature_type(receiver, actual, argument.pos, "argument of `" + path + "`");
        }
        ExprInfo info;
        info.type = observe ? simple_type(Kind::Bool) : receiver;
        info.method = finite ? Method::FloatIsFinite :
            observe ? Method::FloatIsNan : e.text == "min" ? Method::FloatMin : Method::FloatMax;
        return record(e, std::move(info));
    }

    Type check_method(const Expr& e, const Scope& scope, const Type* expect) {
        if (e.args.empty()) {
            fail(e.pos, "E_TYPE", "malformed method call without a receiver");
        }
        // 스코프 메서드는 자신의 어휘적 바인더를 직접 빌린다.
        const Expr& target = e.args[0];
        if (target.kind == Expr::Kind::Name) capture_contextual_none(target, scope);
        const auto* bound = target.kind == Expr::Kind::Name ? scope.find(target.text) : nullptr;
        if (bound && bound->kind == Kind::TaskScope) {
            if (e.method_type_argument)
                fail(e.method_type_argument->pos, "E_TYPE", "a task scope method does not take a type argument");
            return check_scope_method(e, scope, *bound);
        }
        const Type receiver = bound && (bound->kind == Kind::CellRef || bound->shared_structure)
            ? check_name(target, scope, true)
            : check_expr(target, scope);
        require_value(receiver, e.args[0].pos, "method `." + e.text + "()`");
        const std::string& name = e.text;
        const bool shared_owner = is_arc(receiver);
        if (shared_owner && name == "clone" && !e.method_type_argument) {
            require_arity(e, ".clone", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::ArcClone;
            info.type = struct_type(*receiver.structure);
            return record(e, std::move(info));
        }
        const Type& target_type = arc_receiver_type(receiver);
        const Function* selected = receiver_method(target_type, name);
        if (e.method_type_argument && !selected)
            fail(e.pos, "E_NAME", type_text(receiver) + " has no generic method `." + name + "()`");
        if (receiver.kind == Kind::Number && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite"))
            return check_float_method(e, scope, receiver);
        if (receiver.kind == Kind::Struct && receiver.structure->vector_element &&
            (name == "len" || name == "push" || name == "remove" || name == "retain"))
            return check_vector_method(e, scope, receiver);
        if (receiver.kind == Kind::Channel && (name == "send" || name == "recv")) {
            return check_channel_method(e, scope);
        }
        if (receiver.kind == Kind::Atomic && (name == "load" || name == "store")) {
            return check_atomic_method(e, scope);
        }
        if (receiver.kind == Kind::Cell || receiver.kind == Kind::CellRef) {
            if (name == "get" || name == "set") return check_cell_method(e, scope);
            if (receiver.kind == Kind::CellRef)
                fail(e.pos, "E_TYPE", "a shared Cell reference supports only .get() and .set()");
        }
        if (selected) {
            const auto& decl = *target_type.structure->decl;
            if (decl.pos.file != e.pos.file) {
                if (!decl.exported || !selected->exported)
                    fail(e.pos, "E_MODULE_PRIVATE", "method `." + name + "()` is private to its defining module");
            }
            if (selected->type_bound && e.method_type_argument)
                fail(e.method_type_argument->pos, "E_TYPE", "a Fn method infers the callback type from its argument");
            if (selected->uses_receiver_type_parameter && e.method_type_argument)
                fail(e.method_type_argument->pos, "E_TYPE", "this method uses the receiver's type argument");
            if (selected->type_parameter && !selected->type_bound && !selected->uses_receiver_type_parameter && !e.method_type_argument)
                fail(e.pos, "E_TYPE", "generic method `." + name + "` requires an explicit type argument");
            if (!selected->type_parameter && e.method_type_argument)
                fail(e.method_type_argument->pos, "E_TYPE", "method `." + name + "()` does not take a type argument");
            if (selected->type_parameter && in_cell_)
                fail(e.pos, "E_TYPE", "call a generic method from a function in the loaded module");
            const Function& method = selected->type_bound ? specialize_callback_method(*selected, e, scope) :
                selected->uses_receiver_type_parameter ? specialize_method(*selected, *target_type.structure->type_argument, e.pos) :
                e.method_type_argument ? specialize_explicit_method(*selected, *e.method_type_argument, e.pos) : *selected;
            if (decl.pos.file != e.pos.file)
                require_imported_signature(method, e.pos, "." + name);
            if (shared_owner && (!method.borrowed_receiver() || method.mutable_receiver()))
                fail(e.pos, "E_BORROW", "an Arc payload supports only shared receiver methods");
            const auto invoke = [&](const Type& value) {
                const Type result = check_user_call(e, method, "." + name, scope, nullptr, &value);
                auto& checked = analysis_.exprs.at(&e);
                checked.arc_receiver = shared_owner;
                if (selected->type_parameter) checked.method_template = selected;
                if (shared_owner && (result.text_view || result.shared_structure || !result.text_loans.empty()))
                    fail(e.pos, "E_BORROW", "a borrow may not escape an Arc receiver method");
                return result;
            };
            if (!method.borrowed_receiver())
                return invoke(receiver);
            Type reference = target_type;
            reference.shared_structure = true;
            reference.exclusive_structure = method.mutable_receiver();
            if (reference.exclusive_structure) {
                const Expr& root = field_root(target);
                const auto* owner = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
                if (!owner || !(owner->is_mutable || owner->exclusive_structure))
                    fail(target.pos, "E_BORROW", "a mutable method receiver requires a named var or a mutable receiver field");
                if (in_contract_ && predicate_outer_->find(root.text) == owner)
                    fail(target.pos, "E_TYPE", "a contract or assert predicate cannot call a mutable method on an enclosing binding");
            }
            return invoke(reference);
        }
        if (receiver.shared_structure)
            fail(e.pos, "E_NAME", type_text(receiver) + " has no shared method `." + name + "()`");
        // 명시한 같은 문서용 픽스처에서 가져온 명목 타입과 선택한 함수만 대상이다.
        // 일반 메서드와 지역 타입은 기존 경로로 해석한다.
        if (program_.doc_prelude && receiver.kind == Kind::Struct &&
            receiver.structure->decl->pos.file == *program_.doc_prelude) {
            const auto* selected = modules::selected_member(program_.modules, e.pos.file, name);
            if (selected && selected->kind == LinkedExport::Kind::Function && selected->owner == *program_.doc_prelude) {
                const auto* fn = module_callee(e, name, nullptr);
                return check_user_call(e, *fn, "." + name, scope, nullptr, &receiver);
            }
        }
        const std::vector<Type> args = check_args(e, 1, scope);
        ExprInfo info;

        if (receiver.kind == Kind::Never) return record(e, receiver);
        if (name == "clone") {
            require_arity(e, "." + name, 0, args.size());
            if (receiver.kind == Kind::Text && receiver.owned_text)
                return check_owned_text_copy(e, receiver);
            if (is_owned(receiver)) fail(e.pos, "E_MOVE", "cannot clone move-only " + type_text(receiver));
            info.method = Method::Clone;
            info.type = receiver;
            return record(e, std::move(info));
        }

        if (name == "len" && receiver.kind == Kind::Array) {
            // 길이만 보고하므로 보호된 원소에도 허용된다.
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
                         type_text(other) + frame_change(other.frame, receiver.frame,
                             "; transform one point explicitly first", ", e.g. "));
            }
            require_assignable(receiver, other, e.args[1].pos, "argument of `.distance()`");
            info.method = Method::Distance;
            info.type = number_type(mm_, true);
            return record(e, std::move(info));
        }

        if (receiver.kind == Kind::Phi && name == "reveal") {
            require_arity(e, ".reveal", 1, args.size());
            require_assignable(simple_type(Kind::Text), args[0], e.args[1].pos, "audit reason for `.reveal()`");
            info.method = Method::PhiReveal;
            info.type = phi_inner(receiver);
            return record(e, std::move(info));
        }

        if (is_protected(receiver)) {
            fail(e.pos, "E_PHI",
                 type_text(receiver) + " has no method `." + name +
                     "()`; protected patient data cannot be extracted or inspected, only cloned");
        }
        if (name == "into") {
            require_arity(e, ".into", 0, args.size());
            if (receiver.kind == Kind::Text && !receiver.owned_text) {
                if (!expect || expect->kind != Kind::Text || !expect->owned_text)
                    fail(e.pos, "E_TYPE", ".into() on str needs an expected String type");
                return check_owned_text_copy(e, receiver);
            }
            if (!expect || expect->kind != Kind::Int64 || expect->quantity)
                fail(e.pos, "E_TYPE", ".into() needs an expected i64 type");
            if (!widens_to_i64(receiver.kind) || receiver.quantity)
                fail(e.pos, "E_TYPE", "cannot convert " + type_text(receiver) + " to i64 with .into() without losing values");
            info.type = *expect;
            info.method = Method::Into;
            return record(e, std::move(info));
        }
        fail(e.pos, "E_NAME", type_text(receiver) + " has no method `." + name + "()`");
    }

    Type check_vector_method(const Expr& e, const Scope& scope, const Type& vector) {
        ExprInfo info;
        if (e.text == "len") {
            require_arity(e, ".len", 0, e.args.size() - 1);
            info.method = Method::VecLen;
            info.type = simple_type(Kind::Int32);
            return record(e, std::move(info));
        }
        const bool remove = e.text == "remove";
        require_arity(e, "." + e.text, 1, e.args.size() - 1);
        const Expr& target = e.args.front();
        const Expr& root = field_root(target);
        const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
        if (vector_loan_) {
            const VectorLoan place = vector_place(target, scope);
            for (auto* loan = vector_loan_; loan; loan = loan->outer) {
                if (place.root == loan->root && place.fields == loan->fields)
                    fail(target.pos, "E_BORROW", "cannot change a Vec while it is borrowed for iteration");
            }
        }
        if (binding && binding->shared_structure && !binding->exclusive_structure) {
            if (e.text == "retain")
                fail(target.pos, "E_BORROW", "cannot retain Vec elements through a shared structure reference");
            fail(target.pos, "E_BORROW", remove ? "cannot remove from a Vec through a shared structure reference" :
                 "cannot push into a Vec through a shared structure parameter");
        }
        if (!binding || !(binding->is_mutable || binding->exclusive_structure))
            fail(target.pos, "E_TYPE", "Vec." + e.text + " requires a named var or a field of a named var");
        if (in_contract_ && predicate_outer_->find(root.text) == binding)
            fail(target.pos, "E_TYPE", "a contract or assert predicate cannot change an enclosing Vec");
        const Type& element = *vector.structure->vector_element;
        const auto& argument = e.args[1];
        note_drops(element, e.pos);
        if (e.text == "retain") {
            if (argument.kind != Expr::Kind::Closure || argument.closure_async || argument.params.size() != 1)
                fail(argument.pos, "E_TYPE", "Vec.retain requires a non-capturing closure with one parameter");
            const ClosureInfo& predicate = check_closure(argument, scope, &element);
            ExprInfo closure_info;
            closure_info.type = simple_type(Kind::Closure);
            closure_info.type.closure = &predicate;
            closure_info.closure = &predicate;
            record(argument, std::move(closure_info));
            note_call(predicate.body, e.pos);
            info.method = Method::VecRetain;
            info.closure = &predicate;
            info.predicate_call = in_contract_;
            return record(e, std::move(info));
        }
        if (remove) {
            const Type index = simple_type(Kind::Int32);
            require_signature_type(index, check_expected(argument, scope, index), argument.pos, "Vec.remove index");
            info.method = Method::VecRemove;
            info.type = element;
            return record(e, std::move(info));
        }
        const Type value = check_expected(argument, scope, element);
        require_storable_text(value, argument.pos);
        require_signature_type(element, value, argument.pos, "argument of `.push()`");
        if (element.kind == Kind::Number && value.quantity && !element.quantity)
            fail(argument.pos, "E_UNIT", "Vec element type must retain its dimensionless unit; declare Vec<f64[1]>");
        info.method = Method::VecPush;
        return record(e, std::move(info));
    }

    // -- 태스크와 채널 ---------------------------------------------------

    // `.await`, task::scope 및 spawn은 async fn의 본문에서만 쓸 수 있으며,
    // 계약이나 assert 술어, 소멸자에서는 절대 쓸 수 없다.
    void require_task_context(Position pos, const std::string& what) {
        if (in_contract_) {
            fail(pos, "E_TYPE", "a contract or assert predicate cannot use " + what);
        }
        const Function& fn = *current_function_;
        if (fn.parameter_default)
            fail(pos, "E_TYPE", "a parameter default expression cannot use " + what);
        if (!fn.name.empty() && fn.name.front() == '~') {
            fail(pos, "E_TYPE", "a destructor cannot use " + what);
        }
        if (!fn.is_async) {
            fail(pos, "E_TYPE",
                 what + " is only available in an async function; declare `async fn " + fn.name + "`");
        }
        note_task_effect();
    }

    // 피연산자는 즉시 소비되는 비동기 연산으로 검사한다.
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
        if (t.kind == Kind::Struct && t.structure->owned_future) {
            ExprInfo awaited;
            awaited.closure = t.structure->owned_future;
            awaited.callee = &awaited.closure->body;
            awaited.type = analysis_.signatures.at(awaited.callee).result;
            note_call(*awaited.callee, e.pos, "awaited async move block");
            return record(e, std::move(awaited));
        }
        if (t.kind != Kind::Never) {
            const ExprInfo& inner = analysis_.exprs.at(&operand);
            const bool awaitable =
                ((operand.kind == Expr::Kind::Call || operand.kind == Expr::Kind::Method) &&
                 inner.callee != nullptr && inner.callee->is_async) ||
                (operand.kind == Expr::Kind::Call &&
                 (inner.builtin == Builtin::SleepUntil || inner.builtin == Builtin::TaskSupervise)) ||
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
                     "`.await` applies only to an owned future, a call of an async function or method, a channel `.send(value)` or "
                     "`.recv()`, a scope's `.join_next()`, `time::sleep_until(deadline)`, `task::scope(...)` or "
                     "`task::timeout_at(...)`");
            }
        }
        return record(e, t);
    }

    // 직접 await되지 않으면 거부한다. 본문은 블록 하나여야 하며 결과는 void다.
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

    // task::scope 또는 task::timeout_at의 본문을 바깥 이름을 가리는 새
    // 바인더(타입 TaskScope) 아래에서 검사하며, 본문은 void이다.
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

    // `task::timeout_at(deadline, async |s| { ... }).await` => bool: 본문이 완료되면
    // true, 마감 시각이 먼저 지나면 false이다. 마감 시각은
    // 바인더가 생기기 전에 호출자의 스코프에서 검사되는 절대 i32 틱이며,
    // 그 범위는 평가할 때 검증한다.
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
        note_task_effect();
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
        require_positional(e, "." + e.text);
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
        if (inner.closure) fail(task.pos, "E_TYPE", inner.closure->body.local
                               ? "a local closure cannot be submitted as a task"
                               : "a local move closure cannot be submitted as a task");
        if (job) {
            if (!inner.callee || inner.callee->is_async || inner.type.kind != Kind::Int32 || inner.type.quantity)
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
        // 명시했거나 기본값으로 채운 슬롯에 같은 태스크 전달 규칙을 적용한다.
        const auto check_argument = [&](std::size_t param, Position at) {
            const Type& param_type = sig.params[param];
            const Kind leaf = leaf_type(param_type).kind;
            if (param_type.shared_structure) {
                if (job && !is_sync_type(param_type))
                    fail(at, "E_TYPE",
                         "a CPU job cannot share non-Sync type `" + type_text(param_type) + "` across threads");
                fail(at, "E_BORROW", "a child task cannot capture a shared structure reference");
            }
            if (job && leaf == Kind::CellRef)
                fail(at, "E_TYPE", "a CPU job cannot capture a shared Cell reference");
            if (job && inner.callee->params[param].type.name.find('&') != std::string::npos)
                fail(at, "E_TYPE", "a CPU job requires a value parameter; use str instead of &str");
            if (job && (leaf == Kind::Channel || leaf == Kind::Atomic))
                fail(at, "E_TYPE", "a CPU job cannot capture a shared " + type_text(param_type));
            if (job && !is_send_type(param_type))
                fail(at, "E_TYPE",
                     "cannot send non-Send type `" + type_text(param_type) + "` to a CPU job across threads");
            if (is_owned(param_type)) {
                fail(at, "E_MOVE",
                     "cannot pass move-only " + type_text(param_type) +
                         (job ? " to a CPU job in the reference executor" :
                                " to a spawned task; spawned tasks receive copies only"));
            }
        };
        for (std::size_t i = 0; i < task.args.size(); ++i) check_argument(inner.argument_slot(i), task.args[i].pos);
        for (const auto& argument : inner.default_arguments) check_argument(argument.first, task.pos);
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

    // CL-07: 네이티브 워커 스레드 경계에서의 Sync/Send 정적 판정이다.
    // Sync: 여러 스레드에서 공유 참조(&T)로 안전하게 읽을 수 있는 타입. Cell<i32>와 이를 포함한 복합 타입은 !Sync다.
    // Send: 소유권을 다른 스레드로 옮길 수 있는 타입. 참조/스코프/클로저와 !Sync를 감싼 Arc<T>는 !Send다.
    static bool is_sync_type(const Type& t, std::unordered_set<const StructInfo*>& seen) {
        if (t.element) return is_sync_type(*t.element, seen);
        if (t.kind == Kind::Cell || t.kind == Kind::CellRef || t.kind == Kind::TaskScope || t.kind == Kind::Closure)
            return false;
        if (t.kind == Kind::Struct && t.structure) {
            if (!seen.insert(t.structure).second) return true;
            if (t.structure->arc) {
                if (t.structure->fields.empty()) return true;
                const Type& payload = t.structure->fields.front();
                return is_send_type(payload, seen) && is_sync_type(payload, seen);
            }
            if (t.structure->vector_element) return is_sync_type(*t.structure->vector_element, seen);
            for (const auto& field : t.structure->fields)
                if (!is_sync_type(field, seen)) return false;
            for (const auto& variant : t.structure->variants)
                for (const auto& field : variant.fields)
                    if (!is_sync_type(field, seen)) return false;
        }
        return true;
    }

    static bool is_send_type(const Type& t, std::unordered_set<const StructInfo*>& seen) {
        if (t.shared_structure || t.exclusive_structure || t.text_view) return false;
        if (t.element) return is_send_type(*t.element, seen);
        if (t.kind == Kind::CellRef || t.kind == Kind::TaskScope || t.kind == Kind::Closure) return false;
        if (t.kind == Kind::Struct && t.structure) {
            if (!seen.insert(t.structure).second) return true;
            if (t.structure->arc) {
                if (t.structure->fields.empty()) return true;
                const Type& payload = t.structure->fields.front();
                std::unordered_set<const StructInfo*> sync_seen;
                return is_send_type(payload, seen) && is_sync_type(payload, sync_seen);
            }
            if (t.structure->vector_element) return is_send_type(*t.structure->vector_element, seen);
            for (const auto& field : t.structure->fields)
                if (!is_send_type(field, seen)) return false;
            for (const auto& variant : t.structure->variants)
                for (const auto& field : variant.fields)
                    if (!is_send_type(field, seen)) return false;
        }
        return true;
    }

    static bool is_sync_type(const Type& t) {
        std::unordered_set<const StructInfo*> seen;
        return is_sync_type(t, seen);
    }

    static bool is_send_type(const Type& t) {
        std::unordered_set<const StructInfo*> seen;
        return is_send_type(t, seen);
    }

    // 역참조로 읽을 수 있는 복사 타입이다. 03-safety의 Copy 가운데 시제품이 대여한 패턴에서 묶는 스칼라
    // (bool, i32, i64, f32, f64와 단위 수량)만 받는다. 범위 타입과 그 밖의 값은 아직 받지 않는다.
    static bool dereferenceable_copy(const Type& type) {
        if (type.shared_structure || type.text_view || type.owned_text || type.structure) return false;
        return type.kind == Kind::Bool || type.kind == Kind::Int32 || type.kind == Kind::Int64 ||
               type.kind == Kind::Float32 || type.kind == Kind::Number;
    }

    // `*name`은 대여한 패턴이 묶은 복사 가능한 스칼라만 읽는다. 결과는 그 바인딩의 타입(단위 포함)의 사본이다.
    // 복사할 수 없는 대여 값의 역참조는 대여에서 소유 값을 빼내므로 E_BORROW, 대여한 바인딩이지만 아직 받지 않는
    // 타입(u8 등 다른 정수, 범위 타입, str)은 지원 범위 밖이므로 E_TYPE, 참조가 아닌 값도 E_TYPE이다.
    Type check_dereference(const Expr& e, const Scope& scope) {
        static constexpr std::string_view supported = "bool, i32, i64, f32 or f64";
        const Expr& operand = e.args.front();
        const BindingType* bound = operand.kind == Expr::Kind::Name ? scope.find(operand.text) : nullptr;
        if (bound && bound->borrowed_copy) {
            Type value = check_name(operand, scope);
            return record(e, std::move(value));
        }
        const auto borrowed = [&](const std::string& what) {
            fail(e.pos, "E_BORROW", "cannot move " + what + " out of a shared borrow with `*`; only a " +
                 std::string(supported) + " value bound by a pattern on a borrowed value can be dereferenced");
        };
        if (bound && (bound->shared_structure || bound->text_view || bound->kind == Kind::Cell))
            borrowed("`" + operand.text + "` (" + (bound->borrowed_string ? std::string("String") : type_text(*bound)) + ")");
        if (bound && bound->borrowed_pattern)
            fail(e.pos, "E_TYPE", "dereferencing borrowed `" + operand.text + "` of type " + type_text(*bound) +
                 " is not supported yet; `*` reads only a " + std::string(supported) +
                 " binding of a pattern on a borrowed value");
        const Type value = check_expr(operand, scope);
        if (value.shared_structure || value.text_view) borrowed("a " + type_text(value));
        fail(e.pos, "E_TYPE", "cannot dereference a value of type " + type_text(value) +
             " that is not a reference; `*` applies to a " + std::string(supported) +
             " binding of a pattern on a borrowed value");
    }

    Type check_unary(const Expr& e, const Scope& scope, bool want_i32, const Type* expect = nullptr) {
        const std::string op = compact(e.text);
        if (op == "*") return check_dereference(e, scope);
        if (op == "&") {
            const Expr& operand = e.args.front();
            const Type value = check_expr(operand, scope);
            if (value.kind == Kind::PatientId)
                fail(e.pos, "E_BORROW", "a shared PatientId reference is only allowed as an argument for a shared parameter");
            if (value.kind == Kind::Struct)
                fail(e.pos, "E_BORROW", "a shared structure reference is only allowed as an argument for a shared parameter");
            if (value.kind == Kind::Cell && operand.kind != Expr::Kind::Name)
                fail(operand.pos, "E_TYPE", "a shared Cell reference needs a named Cell<i32> owner");
            if (!value.owned_text)
                fail(e.pos, "E_TYPE", "a shared Cell reference needs a local let binding or synchronous call argument");
            if (in_cell_) fail(e.pos, "E_BORROW", "a shared string borrow requires a function scope");
            if (operand.kind != Expr::Kind::Name)
                fail(e.pos, "E_LIFETIME", "a shared string reference needs a named String owner. Bind the String with let first");
            const Scope* owner = &scope;
            while (!owner->locals.contains(operand.text)) owner = owner->parent;
            Type reference = string_view_type();
            reference.text_loans.push_back({TextLoan::Origin::Local, scope_level(*owner),
                                            owner->locals.at(operand.text).position, operand.text});
            return record(e, std::move(reference));
        }
        if (e.args.size() != 1) {
            fail(e.pos, "E_TYPE", "malformed unary expression");
        }
        const Expr& operand = e.args[0];
        // 단항 마이너스만 정수 문맥을 리터럴 피연산자에 전달한다.
        const bool negate = op == "-";
        if (negate && want_i32 && is_bare_integer(operand)) {
            // INT32_MIN의 부호 없는 크기 자체는 i32 값이 아니다.
            return record_i32_literal(e, operand.text, true);
        }
        const Type t = check_expr(operand, scope, negate && want_i32, (negate || op == "+") ? expect : nullptr);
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
        if (t.kind != Kind::Number && t.kind != Kind::Float32 && t.kind != Kind::Int32 && t.kind != Kind::Int64) {
            fail(e.pos, "E_TYPE",
                 "unary `" + op + "` requires an f64 or i32 operand but got " + type_text(t));
        }
        // 아핀 척도 위의 점에는 덧셈 역원이 없다. 계산된 값으로서 -(10[Cel])은
        // 무엇의 -10 °C도 아니다. -40[Cel] 같은 음의 절대 리터럴만
        // 마이너스로 쓰며, `+`는 항등 연산이다.
        if (negate && is_point_quantity(t) && operand.kind != Expr::Kind::Number) {
            fail(e.pos, "E_UNIT",
                 "unary `-` cannot negate a computed " + type_text(t) +
                     " temperature point; write a negative point as a literal (e.g. -40[Cel]), "
                     "or subtract points to get a " + type_text(number_type(difference_unit(t.unit), true)) +
                     " difference and negate that");
        }
        if (negate && t.kind == Kind::Float32 && is_affine_unit(t.unit) && operand.kind != Expr::Kind::Number)
            fail(e.pos, "E_UNIT", "cannot negate a computed f32 temperature point");
        if (negate && (is_i32_quantity(t) || is_i64_quantity(t)) && is_affine_unit(t.unit))
            fail(e.pos, "E_UNIT", "cannot negate a computed integer temperature point");
        if (const auto special = explicit_f64_nonfinite(e); t.kind == Kind::Number && special) {
            ExprInfo info;
            info.type = t;
            info.explicit_nonfinite = true;
            info.constant_scalar = *special;
            return record(e, std::move(info));
        }
        return record(e, t);
    }

    Type check_assign(const Expr& e, const Scope& scope) {
        const Expr& target = e.args.front();
        const bool field = target.kind == Expr::Kind::Field;
        const bool indexed = target.kind == Expr::Kind::Index;
        const Expr& root = field_root(indexed ? target.args.front() : target);
        if (root.kind == Expr::Kind::Name) capture_contextual_none(root, scope);
        const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
        if (!binding && root.kind == Expr::Kind::Name && named_constant(root))
            fail(root.pos, "E_TYPE", "cannot assign to constant `" + root.text + "`");
        if (shared_structure_place(target, scope) && !(field && binding && binding->exclusive_structure))
            fail(target.pos, "E_BORROW", "cannot change a shared structure parameter");
        // 가변 참조를 통한 대입은 아직 범위 밖이다. `*`는 대여한 패턴의 스칼라를 읽기만 한다.
        if (target.kind == Expr::Kind::Unary && target.text == "*")
            fail(target.pos, "E_TYPE", "assignment through `*` is not supported; `*` only reads a bool, i32, i64, "
                 "f32 or f64 binding of a pattern on a borrowed value");
        if (!field && !indexed && (target.kind != Expr::Kind::Name || target.text.find("::") != std::string::npos))
            fail(target.pos, "E_TYPE", "assignment requires a named local declared with `var`");
        if (!field && !indexed && binding && binding->closure_capture)
            fail(target.pos, "E_TYPE", "reassignment of a captured binding is not supported");
        if (field && !(binding && (binding->exclusive_structure ||
                                 (binding->closure_capture && binding->is_mutable))))
            fail(target.pos, "E_TYPE", "field assignment requires a field of the &mut self receiver");
        if (indexed) {
            const Expr& seq_expr = target.args.front();
            const Type seq_type = check_expr(seq_expr, scope);
            if (!(seq_type.kind == Kind::Struct && seq_type.structure && seq_type.structure->vector_element))
                fail(target.pos, "E_TYPE", "indexed assignment requires a mutable Vec<T>");
            if (!binding || (!binding->is_mutable && !binding->exclusive_structure))
                fail(target.pos, "E_TYPE", "cannot assign to element of immutable Vec; declare it with `var`");
            if (in_contract_ && predicate_outer_->find(root.text) == binding)
                fail(target.pos, "E_TYPE", "a contract or assert predicate cannot assign to an enclosing binding");
        }
        const Type expected = !field && !indexed && e.text == "=" ? check_name(target, scope, false, nullptr, false) :
                                                                    check_expr(target, scope);
        if (!field && !indexed && !binding->is_mutable)
            fail(target.pos, "E_TYPE", "cannot assign to immutable binding `" + target.text + "`; declare it with `var`");
        if (in_contract_ && predicate_outer_->find(root.text) == binding)
            fail(target.pos, "E_TYPE", "a contract or assert predicate cannot assign to an enclosing binding");
        const Type actual = e.text == "=" ? check_expected(e.args[1], scope, expected) :
            check_binary(e, scope, expected.kind == Kind::Int32, e.text.substr(0, 1), &expected);
        if (!actual.text_loans.empty())
            fail(e.args[1].pos, "E_BORROW", "assign a borrowed string to an immutable let binding");
        const std::string label = indexed ? "indexed assignment" : "assignment to `" + target.text + "`";
        require_signature_type(expected, actual, e.pos, label);
        if (actual.kind == Kind::Number && actual.quantity && !expected.quantity)
            fail(e.pos, "E_UNIT", label + " would erase a dimensionless unit; declare the binding as f64[1]");
        if (field || indexed) note_drops(expected, e.pos);
        return record(e, actual.kind == Kind::Never ? actual : void_type());
    }

    Type check_binary(const Expr& e, const Scope& scope, bool want_i32, const std::string& op,
                      const Type* expect = nullptr) {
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
            // 발산하는 오른쪽 피연산자도 여전히 단락 평가 경로를 벗어난다.
            return record(e, left.kind == Kind::Never ? left : boolean);
        }
        const bool comparison = is_comparison(op);
        const bool equality = op == "==" || op == "!=";
        // `%`는 정수(i32/i64)에만 정의한다.
        const bool integer_context = (want_i32 || (op == "%" && (!expect || expect->kind != Kind::Int64))) && !comparison;
        const bool right_first = equality && option_literal_context(lhs, scope) > option_literal_context(rhs, scope);
        Type right;
        if (right_first) right = check_expr(rhs, scope);
        const Type* quantity_context = expect && (is_i32_quantity(*expect) || expect->kind == Kind::Float32 ||
                                                  expect->kind == Kind::Int64) ? expect : nullptr;
        Type left = right_first && is_option(right) ? check_expected(lhs, scope, right) :
            check_expr(lhs, scope, integer_context, quantity_context);
        if (!right_first)
            right = is_i32_quantity(left) || left.kind == Kind::Float32 || left.kind == Kind::Int64 || (comparison &&
                    (is_unsigned_integer(left.kind) || (equality && is_option(left))))
                ? check_expected(rhs, scope, left)
                : check_expr(rhs, scope, integer_context || left.kind == Kind::Int32, quantity_context);
        if (right.kind == Kind::Float32 && left.kind == Kind::Number &&
            (lhs.kind == Expr::Kind::Number || (lhs.kind == Expr::Kind::Unary &&
             (lhs.text == "+" || lhs.text == "-") && lhs.args.front().kind == Expr::Kind::Number)))
            left = check_expected(lhs, scope, right);
        if (is_i32_quantity(right) && left.kind == Kind::Number && integer_quantity_literal(lhs))
            left = check_expected(lhs, scope, right);
        if ((right.kind == Kind::Int64 || (comparison && is_unsigned_integer(right.kind))) &&
            left.kind == Kind::Number)
            left = check_expected(lhs, scope, right);
        if (!integer_context && left.kind == Kind::Number && right.kind == Kind::Int32 && !right.quantity &&
            is_integer_literal_tree(lhs)) {
            // 리터럴로만 된 왼쪽 피연산자는 타입이 있는 오른쪽 피연산자에서 i32를 받는다.
            // 이를 문맥 안에서 다시 검사하는 것은 선형이며 연쇄적으로 번지지 않는다.
            // 다시 하는 검사 자체가 정수 문맥이기 때문이다.
            left = check_expr(lhs, scope, true);
        }
        if (!comparison && op != "+" && op != "-" && op != "*" && op != "/" && op != "%") {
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
            if (equality && is_option(left) && is_option(right)) {
                // 동등성은 값을 관찰한다. 바깥 대여 방식과 페이로드의 타입은 별개다.
                left.shared_structure = left.exclusive_structure = false;
                right.shared_structure = right.exclusive_structure = false;
            }
            require_assignable(left, right, e.pos, "comparison `" + op + "`");
            if (!ordered_scalar(left.kind) && !(equality && equatable(left))) {
                fail(e.pos, "E_TYPE", "comparison `" + op + "` is not defined for " + type_text(left));
            }
            return record(e, simple_type(Kind::Bool));
        }

        // 설계는 실수와 단위 수량의 나머지를 정하지 않았다. 가장 보수적으로 단위 없는 i32 두 개만 받는다.
        // 정수 수량은 아래 i32 경로에서 E_UNIT으로 거부한다.
        if (op == "%" && !((left.kind == Kind::Int32 && right.kind == Kind::Int32) ||
                           (left.kind == Kind::Int64 && right.kind == Kind::Int64)))
            fail(e.pos, "E_TYPE", "operator `%` needs two i32 operands, got " + type_text(left) + " and " +
                 type_text(right) + "; the remainder is defined only for i32");
        if (left.kind == Kind::Float32 || right.kind == Kind::Float32) {
            if (left.kind != right.kind)
                fail(e.pos, "E_TYPE", "f32 arithmetic requires two f32 operands");
            if ((left.quantity && is_affine_unit(left.unit)) || (right.quantity && is_affine_unit(right.unit)))
                fail(e.pos, "E_UNIT", "arithmetic on f32 temperature points is not supported");
            if (op == "+" || op == "-") {
                require_assignable(left, right, e.pos, "operator `" + op + "`");
                return record(e, left);
            }
            Type result = number_type(combine_units(left.unit, right.unit, op == "/", e.pos), left.quantity || right.quantity);
            result.kind = Kind::Float32;
            return record(e, result);
        }
        if (left.kind == Kind::Int64 || right.kind == Kind::Int64) {
            if (left.kind != right.kind) {
                fail(e.pos, "E_TYPE",
                     "operator `" + op + "` needs two i64 operands for 64-bit integer arithmetic, got " +
                         type_text(left) + " and " + type_text(right));
            }
            if (left.quantity || right.quantity) {
                if (op != "+" && op != "-")
                    fail(e.pos, "E_UNIT", "integer quantities support addition and subtraction, not `" + op + "`");
                require_assignable(left, right, e.pos, "operator `" + op + "`");
                if (is_affine_unit(left.unit))
                    fail(e.pos, "E_UNIT", "arithmetic on integer temperature points is not supported");
            }
            return record(e, left);
        }
        if (left.kind == Kind::UInt32 || right.kind == Kind::UInt32)
            fail(e.pos, "E_TYPE", "u32 arithmetic is not supported outside a const initializer");
        if (is_unsigned_integer(left.kind) || is_unsigned_integer(right.kind))
            fail(e.pos, "E_TYPE", "u8/u16 arithmetic requires explicit widening, e.g. with `as i32`");

        if (left.kind == Kind::Int32 || right.kind == Kind::Int32) {
            if (left.kind != right.kind) {
                fail(e.pos, "E_TYPE",
                     "operator `" + op + "` needs two i32 operands for integer arithmetic, got " +
                         type_text(left) + " and " + type_text(right));
            }
            if (left.quantity || right.quantity) {
                if (op != "+" && op != "-")
                    fail(e.pos, "E_UNIT", "integer quantities support addition and subtraction, not `" + op + "`");
                require_assignable(left, right, e.pos, "operator `" + op + "`");
                if (is_affine_unit(left.unit))
                    fail(e.pos, "E_UNIT", "arithmetic on integer temperature points is not supported");
            }
            return record(e, left);
        }

        if (left.kind == Kind::Affine) {
            if (op == "*" && right.kind == Kind::Point) {
                if (right.frame.marker)
                    fail(e.pos, "E_SPACE", type_text(left) + " cannot transform " + type_text(right));
                if (right.frame != left.frame) {
                    // 내장 좌표계는 둘뿐이라 점은 이미 목적 좌표계에 있다. 안내하는 변환은 점의 좌표계에서
                    // 출발하므로 flip_xy가 자기 자신으로 가는 변환으로 거부하지 않는다.
                    const std::string already = right.frame == left.target ?
                        "the point is already in " + frame_name(left.target) + ", so drop the transform, or " :
                        std::string{};
                    fail(e.pos, "E_SPACE",
                         type_text(left) + " transforms points in " + frame_name(left.frame) +
                             " but the point is " + type_text(right) + "; " + already + "use `Affine::<" +
                             frame_name(right.frame) + "," + frame_name(left.frame) +
                             ">::flip_xy()` to convert it into " + frame_name(left.frame));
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
                         "; points from different frames must be transformed explicitly" +
                         (left.frame.marker || right.frame.marker ? std::string{} : ", e.g. with Affine::<From,To>::flip_xy()"));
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

        // 단위가 완전히 상쇄되더라도 어느 한 피연산자가 양이면 결과는 양이다
        // (mg/mg는 단순한 f64가 아니라 f64[1]이다).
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

    // 온도 점(아핀 단위: Cel 또는 [degF])이 관여하는 산술이다.
    // 두 피연산자는 모두 수이고 적어도 하나는 점이다. 허용되는 것은 다음뿐이다.
    //   P - P => P의 고유 간격 (Cel => K, [degF] => [degR])
    //   P + D, D + P, P - D => P, 여기서 D는 정확히 P의 고유 간격이다.
    // 그 밖의 점 합과 차는 거부한다. 양쪽 모두 P의 척도 위에 있으므로
    // 값은 일반 f64 `+`/`-`로 결합한다.
    // 두 온도 점의 덧셈과 눈금이 다른 점끼리의 연산은 E_UNIT으로 거부한다.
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

    // -- 배열 ---------------------------------------------------------------

    // 배열 원소 하나를 검사한다. `want`는 (문맥이나 앞선 원소에서 온) 기대 원소 타입이며,
    // 아무것도 이를 제약하지 않으면 null이다.
    Type check_element(const Expr& arg, const Scope& scope, const Type* want) {
        const Type t = want ? check_expected(arg, scope, *want) : check_expr(arg, scope);
        require_value(t, arg.pos, "an array element");
        require_storable_text(t, arg.pos);
        return t;
    }

    Type check_array(const Expr& e, const Scope& scope, const Type* expect) {
        const Type* want = expect && expect->kind == Kind::Array ? expect->element.get() : nullptr;
        if (e.args.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
            fail(e.pos, "E_TYPE", "array literal has too many elements");
        }
        // 반복은 논리적 길이와 관계없이 초기화식이 하나다.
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
                       element.kind == Kind::Number && t.kind == Kind::Int32 && !t.quantity) {
                // 뒤에 오는 i32는 앞선 i32 동료와 같은 문맥을 제공한다.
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
        // 한쪽이 일찍 반환되더라도 두 피연산자를 모두 검사한다. 공유 매개변수로 받은 Vec도 첨자로 읽을 수 있다.
        const Expr& target = e.args[0];
        const Type receiver = target.kind == Expr::Kind::Name && shared_structure_place(target, scope)
            ? check_name(target, scope, true) : check_expr(target, scope);
        const Type index = check_expr(e.args[1], scope, true);
        require_value(receiver, e.args[0].pos, "indexing");
        const bool vector = receiver.kind == Kind::Struct && receiver.structure->vector_element;
        if (receiver.kind != Kind::Never && receiver.kind != Kind::Array && !vector) {
            if (is_protected(receiver)) {
                fail(e.pos, "E_PHI",
                     "protected " + type_text(receiver) +
                         " cannot be indexed; patient data cannot be extracted or inspected");
            }
            fail(e.pos, "E_TYPE",
                 "cannot index " + type_text(receiver) + "; only arrays `[T;N]` and `Vec<T>` can be indexed");
        }
        require_assignable(simple_type(Kind::Int32), index, e.args[1].pos, vector ? "Vec index" : "array index");
        if (receiver.kind == Kind::Never || index.kind == Kind::Never) {
            return record(e, simple_type(Kind::Never));
        }
        // 배열과 같이 원소를 빌려 읽는다. 복사 가능한 원소만 값으로 꺼낼 수 있고, 이동 전용 원소의 이동은 이동 검사가 거부한다.
        return record(e, vector ? *receiver.structure->vector_element : *receiver.element);
    }

    Type check_cast(const Expr& e, const Scope& scope) {
        if (e.args.size() != 1) {
            fail(e.pos, "E_TYPE", "malformed cast expression");
        }
        // `as i32`는 리터럴 산술에 정수 문맥을 제공하고,
        // 배열 대상은 배열 리터럴의 기대 타입 문맥이 된다.
        const Type target = scoped_type(e.text, e.pos);
        const Expr& operand = e.args.front();
        const auto special = target.kind == Kind::Number && target.quantity
            ? explicit_f64_nonfinite(operand) : std::nullopt;
        if ((checking_constant_value_ || (current_function_ && current_function_->is_constexpr)) &&
            !is_i32_quantity(target) && !is_i64_quantity(target) && target.kind != Kind::Float32 &&
            e.text != "f64" && !special)
            fail(e.pos, "E_TYPE", "constexpr evaluation supports only integer unit casts and supported floating-point casts");
        const Type source = is_i64_quantity(target) && integer_quantity_literal(operand)
            ? *check_i64_literal(operand, target, false) : check_expected(operand, scope, target);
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
        if (source.kind == Kind::RangeValue || target.kind == Kind::RangeValue) {
            require_assignable(target, source, e.pos, "range type cast");
            return record(e, std::move(info));
        }
        if (source.kind == Kind::Float32 || target.kind == Kind::Float32) {
            // binary32의 유효 자릿수 24비트에는 u8과 u16의 모든 값이 들어간다.
            if (target.kind == Kind::Float32 && !target.quantity &&
                (source.kind == Kind::UInt8 || source.kind == Kind::UInt16))
                return record(e, std::move(info));
            if (source.kind == Kind::Float32 && (target.kind == Kind::Float32 || target.kind == Kind::Number)) {
                if (source.unit == target.unit && source.quantity == target.quantity)
                    return record(e, std::move(info));
                if (target.kind == Kind::Float32 && !source.quantity)
                    return record(e, std::move(info));
                fail(e.pos, "E_UNIT", "an f32 cast cannot remove or change a unit");
            }
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 " without losing values");
        }
        if (is_i64_quantity(source) || is_i64_quantity(target)) {
            if (!target.quantity)
                fail(e.pos, "E_UNIT", "cannot cast " + type_text(source) + " to " + type_text(target) +
                     "; an integer quantity cannot drop its unit");
            if (target.kind != Kind::Int64)
                fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                     " without losing values");
            if (source.kind != Kind::Int64)
                fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                     "; making an i64 quantity requires an i64 value or a unit-tagged integer literal");
            if (source.quantity) info.i64_scale = i64_unit_scale(source.unit, target.unit, e.pos);
            if (const auto literal = analysis_.exprs.at(&operand).i64_literal) {
                try { info.i64_literal = eval_i64_scale(*literal, info.i64_scale, e.pos); }
                catch (const Diagnostic& error) { fail(error.pos, "E_TYPE", error.message + " in constant expression"); }
            }
            return record(e, std::move(info));
        }
        if (is_i32_quantity(source) || is_i32_quantity(target)) {
            if (is_i32_quantity(source) && target.kind == Kind::Number && target.quantity && source.unit == target.unit)
                return record(e, std::move(info)); // i32의 모든 값이 같은 단위의 f64에 정확히 들어간다.
            if (!is_i32_quantity(target))
                fail(e.pos, "E_UNIT", "cannot cast " + type_text(source) + " to " + type_text(target) +
                     "; an integer quantity cannot drop or change its unit this way");
            if (source.kind != Kind::Int32)
                fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                     "; making an integer quantity requires an i32 value");
            if (source.quantity) info.i32_scale = i32_unit_scale(source.unit, target.unit, e.pos);
            if (i32_constant_tree(e.args.front())) {
                const auto input = fold_constant(e.args.front()).i32_literal;
                try { info.i32_literal = eval_i32_scale(*input, info.i32_scale, e.pos); }
                catch (const Diagnostic& error) { fail(error.pos, "E_TYPE", error.message + " in constant expression"); }
            }
            return record(e, std::move(info));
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

        if (is_terminology_code(source.kind) || is_terminology_code(target.kind)) {
            require_assignable(target, source, e.pos, "code cast");
            return record(e, std::move(info));
        }
        if (source.kind == Kind::Cell || target.kind == Kind::Cell) {
            require_assignable(target, source, e.pos, "Cell cast");
            return record(e, std::move(info));
        }
        if (source.kind == Kind::Range || target.kind == Kind::Range ||
            source.kind == Kind::Array || target.kind == Kind::Array ||
            source.kind == Kind::Struct || target.kind == Kind::Struct) {
            require_assignable(target, source, e.pos, "aggregate cast");
            info.type = join_types(target, source);
            return record(e, std::move(info));
        }

        if (source.kind == Kind::Int64 || target.kind == Kind::Int64) {
            if (target.kind == Kind::Int64 && widens_to_i64(source.kind))
                return record(e, std::move(info));
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 " without losing values");
        }

        if (is_unsigned_integer(source.kind) || is_unsigned_integer(target.kind)) {
            const bool unsigned_source = is_unsigned_integer(source.kind);
            if (source.kind == target.kind ||
                (source.kind == Kind::UInt8 && target.kind == Kind::UInt16) ||
                (unsigned_source && (target.kind == Kind::UInt32 || target.kind == Kind::Number ||
                                     (target.kind == Kind::Int32 && source.kind != Kind::UInt32))))
                return record(e, std::move(info));
            if (unsigned_source && !is_unsigned_integer(target.kind) && target.kind != Kind::Int32)
                fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target));
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 " without losing values");
        }

        if (target.kind == Kind::Int32) {
            if (source.kind == Kind::Int32) {
                return record(e, std::move(info)); // 항등 변환이다.
            }
            fail(e.pos, "E_TYPE",
                 "cannot cast " + type_text(source) +
                     " to i32; only integer literals and i32 values can be used as i32, "
                     "f64 values and quantities are never narrowed");
        }
        if (source.kind == Kind::Int32) {
            if (target.kind == Kind::Number) {
                // 정확한 확장이다. 그다음 f64[unit]이 지정된 단위를 붙인다.
                return record(e, std::move(info));
            }
            fail(e.pos, "E_TYPE", "cannot cast i32 to " + type_text(target));
        }

        if (source.kind == Kind::Point && target.kind == Kind::Point) {
            if (source.frame != target.frame) {
                fail(e.pos, "E_SPACE",
                     "`as` cannot relabel " + type_text(source) + " as " + type_text(target) +
                         frame_change(source.frame, target.frame, "; transform it explicitly", " with "));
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
            // 단순한 f64는 척도가 없으므로 `as`는 대상 단위를 그대로 붙인다.
            // 양(f64[1] 포함)은 정확하게 변환되며, 단위 라이브러리는
            // 차원 불일치나 표현할 수 없는 척도 계수를 보고한다.
            // 온도 점(Cel, [degF])은 정확한 척도와 오프셋으로
            // 다른 척도로 변환된다. 비율 양은 차원이 일치하더라도 `as`를 통해
            // 점이 되지 않는다. 그러려면 명시적인
            // Cel::from_absolute / DegF::from_absolute 생성자가 필요하다.
            if (source.quantity && !(source.unit == target.unit)) {
                const UnitConversion conversion = unit_conversion(source.unit, target.unit, e.pos);
                info.number = conversion.scale;
                info.offset = conversion.offset;
            }
            info.type.quantity = source.quantity || target.quantity;
            // 명시 특수값의 단위 표기만 비트를 그대로 보존한다. 일반 환산은 계속 검사한다.
            if (special && !source.quantity) {
                info.explicit_nonfinite = true;
                info.constant_scalar = *special;
            }
            return record(e, std::move(info));
        }

        if (source.kind == target.kind) {
            if (source.kind == Kind::Text) {
                require_text_representation(target, source, e.pos);
                info.type.text_loans = source.text_loans;
                info.type.owned_text = info.type.text_loans.empty() && (source.owned_text || target.owned_text);
            }
            return record(e, std::move(info)); // str as String처럼 내부 타입 종류가 같은 변환이다.
        }

        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target));
    }

    const Program& program_;
    mutable const MethodTypeBinding* type_binding_ = nullptr;
    bool structures_collected_ = false;
    mutable std::unordered_set<const Structure*> active_structure_instances_;
    std::map<std::string, const Constant*> constants_;
    std::map<const Constant*, ExprInfo> constant_values_;
    std::set<const Constant*> pending_constants_;
    struct ConstexprBody {
        const Function* function;
        std::size_t depth;
    };
    std::vector<ConstexprBody> constexpr_active_;
    std::map<const Function*, std::size_t> constexpr_depth_;
    bool checking_constant_value_ = false;
    const Function* current_function_ = nullptr;
    ClosureCaptureContext* closure_captures_ = nullptr;
    bool in_contract_ = false;
    int unsafe_depth_ = 0;
    std::unordered_map<std::string, Signature> extern_functions_;
    const Scope* predicate_outer_ = nullptr; // 실행 중인 술어가 관찰만 할 수 있는 바인딩이다.
    LoopBreaks* loop_break_ = nullptr; // break가 대상으로 하는 현재 루프다.
    Callers callers_;
    std::unordered_set<const Function*> writes_output_;
    bool uses_owned_ = false;
    FunctionSet live_io_effects_;
    std::unordered_set<const Function*> reads_input_; // io::read_line을 직접 호출하는 함수다.
    std::unordered_set<const Function*> task_effects_; // 태스크, 채널, 원자 변수 또는 시계에 대한 관찰 가능한 연산이다.
    struct RestrictedCall {
        Position pos;
        const Function* callee;
        const char* context;
        std::string display_name{};
    };
    std::unordered_set<const Function*> cell_writes_;
    std::vector<RestrictedCall> restricted_calls_;
    std::vector<Diagnostic> prefix_diagnostics_;
    std::unordered_map<const Statement*, BindingUse> binding_uses_;
    std::unordered_map<const Statement*, MoveQueries::CheckedValue> checked_vars_; // 다시 대입할 수 있는 검사 대상 선언이다.
    std::size_t local_body_recovery_limit_ = 0;
    bool sort_body_diagnostics_ = false;
    const Function* diagnostic_origin_ = nullptr; // 실패한 가장 안쪽의 선언 또는 본문이다.
    // 정의 지점 검사의 버리는 분석에서만 쓴다. 시험하는 선언과 다른 제네릭 메서드의 특수화가 실패하면
    // 그 오류는 그 메서드의 몫이므로 시험 결과를 판정하지 않는다.
    const Function* probe_root_ = nullptr;
    const Function* probe_body_ = nullptr; // 시험 특수화의 본문이다.
    bool probe_foreign_failure_ = false;
    enum class ProbePhase { Before, Statements, AfterStatements, Moves };
    ProbePhase probe_phase_ = ProbePhase::Before; // 시험 특수화 본문의 검사 단계다.
    std::size_t probe_statement_ = 0;             // 검사하다 실패한 최상위 문장의 번호다.
    const Expr* immediate_ = nullptr; // `.await` 또는 `.spawn(...)`이 소비하는 피연산자다.
    const Expr* discarded_call_ = nullptr; // `let _ =`가 바로 폐기하는 초기화 식이다.
    int scope_depth_ = 0;             // 현재 함수를 감싸는 task::scope 본문들이다.
    mutable const LocalTypes* local_types_ = nullptr;
    const LocalFunctions* local_functions_ = nullptr;
    std::unordered_map<const Statement*, const StructInfo*> local_declarations_;
    std::unordered_map<const Function*, Inference> inference_;
    std::unordered_map<const Function*, bool> text_bodies_;
    Analysis& analysis_;
    const MarkerIdentities* marker_identities_;
    const Analysis* compiled_cell_;
    FunctionSet checking_defaults_;
    bool uses_frozen_defaults_ = false;
    bool doc_omissions_ = false;
    bool in_cell_ = false;
    bool in_closure_ = false;
    Unit mm_;
};

// ---------------------------------------------------------------------------
// 인터프리터
// ---------------------------------------------------------------------------

struct Object;

struct Value {
    double number = 0.0;
    float number32 = 0.0f;
    std::int32_t integer = 0; // i32 값이며 절대 double을 거치지 않는다.
    std::uint8_t u8 = 0;
    std::uint16_t u16 = 0;
    std::uint32_t u32 = 0;
    std::int64_t i64 = 0;
    std::int32_t* cell_ref = nullptr; // 어휘적 대여는 소유 셀의 저장 위치를 넘지 않는다.
    I32Range range{};
    bool boolean = false;
    std::string text; // 일반 텍스트 또는 보호된 데이터의 (절대 표시되지 않는) 내용이다.
    std::array<double, 3> xyz{};
    // 소유 원소가 없는 배열의 원소로, 공유되고 불변이므로
    // 복사는 얕다. 반복 `[v; N]`은 단일 값 v를 저장하며,
    // 논리적 길이는 타입에 있다.
    std::shared_ptr<const std::vector<Value>> items;
    // 구조체 또는 소유 원소의 배열이다. 정확히 소유된 값만 객체를
    // 가진다. 소유권은 명시적이며(Object::owner), 공유 포인터는 대여와 낡은 등록을 위해
    // 저장소를 살려 둘 뿐 절대 해제하지 않는다.
    std::shared_ptr<Object> object;
    // 복사 가능한 태스크 핸들이다. 공유되므로 모든 보유자가 대상을 살려 둔다.
    std::shared_ptr<coop::Channel> channel;
    std::shared_ptr<coop::Group> group;
    std::shared_ptr<coop::AtomicI32> atomic; // 복사본과 복제본은 셀을 공유한다.
};

// 소유권이 이동하면 객체의 소유자 토큰을 바꾼다. 예전 정리 목록에 항목이 남아도 토큰이 맞는 소유자만 실제 해제를 수행한다.
struct Object {
    const StructInfo* structure = nullptr; // 소유 원소의 배열이면 null이다.
    std::vector<Value> slots;              // 선언 순서의 필드 또는 원소다.
    std::uint64_t owner = 0;               // 유일한 현재 소유자의 토큰이다.
    std::uint64_t children = 0;            // 슬롯에 보관된 객체들의 소유자 토큰이다.
    bool released = false;
    std::unique_ptr<live_io::Resource> resource;
    VectorRetainGap retain_gap{};
    std::shared_ptr<ArcStorage<std::shared_ptr<Object>>> arc{};
};

// 소유권을 등록할 때의 토큰을 보관한다. 소유자가 바뀌면 기존 토큰으로 객체를 해제할 수 없다.
struct Owned {
    std::shared_ptr<Object> object;
    std::uint64_t token = 0;
    bool live() const { return object && object->owner == token && !object->released; }
};

std::uint32_t unsigned_value(const Value& value, Kind kind) {
    if (kind == Kind::UInt8) return value.u8;
    if (kind == Kind::UInt16) return value.u16;
    return value.u32;
}

std::int64_t to_i64(const Value& value, Kind source) {
    if (source == Kind::Int64) return value.i64;
    if (source == Kind::Int32) return value.integer;
    return unsigned_value(value, source);
}

Value make_unsigned(std::uint32_t value, Kind kind) {
    Value result;
    if (kind == Kind::UInt8) result.u8 = static_cast<std::uint8_t>(value);
    else if (kind == Kind::UInt16) result.u16 = static_cast<std::uint16_t>(value);
    else result.u32 = value;
    return result;
}

using coop::Halt;

// 한 줄에 감사 이벤트 하나다. 백슬래시와 모든 제어 바이트를 이스케이프한다.
std::string display(const Value& value, const Type& type) {
    switch (type.kind) {
    case Kind::Float32:
        return format_float32(value.number32) + (type.unit.symbols.empty() ? "" : " " + unit_text(type.unit));
    case Kind::Number: {
        std::string s = format_number(value.number);
        if (!type.unit.symbols.empty()) {
            s += " " + unit_text(type.unit);
        }
        return s;
    }
    case Kind::Int32:
        return std::to_string(value.integer) + (type.unit.symbols.empty() ? "" : " " + unit_text(type.unit));
    case Kind::Int64:
        return std::to_string(value.i64) + (type.unit.symbols.empty() ? "" : " " + unit_text(type.unit));
    case Kind::UInt8: case Kind::UInt16: case Kind::UInt32:
        return std::to_string(unsigned_value(value, type.kind));
    case Kind::RangeValue:
        return display(value, type.structure->bounded_range->base);
    case Kind::Range:
        return value.range.text();
    case Kind::Bool:
        return value.boolean ? "true" : "false";
    case Kind::Text: case Kind::LoincCode: case Kind::SnomedCode: case Kind::Kcd8Code: case Kind::Kcd9Code:
        return value.text;
    case Kind::Point:
        return format_point(type_text(type), value.xyz);
    case Kind::Affine:
        return "Affine<" + frame_name(type.frame) + "," + frame_name(type.target) + ">::flip_xy";
    default:
        // 검사된 프로그램에서는 도달할 수 없다. 보호된 내용을 절대 드러내지 않는다.
        return "<redacted>";
    }
}

std::string console_value(const Value& value, const Type& type) {
    switch (type.kind) {
    case Kind::UInt8: case Kind::UInt16: case Kind::UInt32: case Kind::Int64: case Kind::RangeValue:
    case Kind::Number: case Kind::Float32: case Kind::Int32: case Kind::Range: case Kind::Bool: case Kind::Point: case Kind::Affine:
        return display(value, type);
    case Kind::Void: return {};
    case Kind::JobPriority: return "task::Priority::" + std::string(job_priority_names.at(value.integer));
    case Kind::Text: case Kind::Phi: case Kind::PatientId:
    case Kind::LoincCode: case Kind::SnomedCode: case Kind::Kcd8Code: case Kind::Kcd9Code:
        return "<masked>";
    default: return "<" + type_text(type) + ">"; // 불투명한 복합 값과 핸들이다.
    }
}

// 생성된 각 태스크는 인터프리터를 하나 소유한다. 스케줄러, 스트림,
// 콘솔 출력 정책만 공유한다. 생성 시 모든 인수가 Copy인지 검사한다.
class Interpreter {
public:
    struct Local {
        Local(Value initial, std::size_t registration = 0)
            : value(std::move(initial)), owner_slot(registration) {}
        Value value;
        std::size_t owner_slot; // 소유된 var는 어휘적 해제 순서에서 고정된 등록을 유지한다.
    };
    using Env = Bindings<Local, true>;
    Interpreter(const Analysis& analysis, std::istream& in, std::ostream& out, std::ostream& audit,
                coop::Scheduler& scheduler, bool mask_output = false)
        : analysis_(analysis), in_(in), out_(out), audit_(audit), scheduler_(scheduler), mask_output_(mask_output) {}

    static coop::Routine<int> task(const Analysis& analysis, std::istream& in, std::ostream& out, std::ostream& audit,
                                   coop::Scheduler& scheduler, const Function& fn,
                                   std::vector<Value> args, Position pos, bool mask_output = false) {
        Interpreter interpreter(analysis, in, out, audit, scheduler, mask_output);
        const Value result = interpreter.is_sync_fn(fn)
            ? interpreter.call_sync(fn, std::move(args), pos)
            : co_await interpreter.call(fn, std::move(args), pos);
        const auto& type = analysis.signatures.at(&fn).result;
        const int value = is_main_result(type) ? result.object->slots.front().integer : result.integer;
        interpreter.drain(0);
        co_return value;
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
    // 예외가 전파되는 동안 값의 소유 부분은 returns_에 보관된다.
    struct FunctionReturn { Value value; };
    enum class LoopJump { Break, Continue };

    const ExprInfo& info(const Expr& e) const { return analysis_.exprs.at(&e); }

    template<class Float>
    static Float finite(Float value, Position pos, const std::string& what) {
        if (!std::isfinite(value)) {
            fail(pos, "E_RUNTIME", "numeric overflow: " + what +
                 (std::is_same_v<Float, float> ? " is not a finite f32" : " is not a finite f64"));
        }
        return value;
    }

    // -- 소유권 ------------------------------------------------------------
    //
    // owned_는 소유 등록을 생성 순서대로 쌓아 두는 스택이다.
    // 함수 프레임, 블록, 문장은 시작할 때 스택의 현재 위치를 기록한다.
    // 해당 영역은 그 위치 위에 쌓인 등록을 소유하며 종료할 때 역순으로 해제한다.
    // 표현식이 만든 소유 값은 먼저 임시값으로 등록한다.
    // let 바인딩, 함수 호출, 반환, 배열, 구조체 필드로 값이 이동하면
    // 객체에 새 소유자 토큰을 부여한다. 이전 토큰으로는 객체를 해제할 수 없다.
    // 다른 객체 안에 저장한 객체의 수명은 이를 담은 객체가 관리한다.

    struct ScopedCount {
        int& count;
        explicit ScopedCount(int& c) : count(c) { ++count; }
        ~ScopedCount() { --count; }
        ScopedCount(const ScopedCount&) = delete;
        ScopedCount& operator=(const ScopedCount&) = delete;
    };

    // 이미 패닉을 정리하는 중에 새 패닉이 나면 별도의 종료 경로로 전환한다. 원래의 정리 절차에 다시 진입하지 않게 한다.
    static Halt double_panic(const Diagnostic& secondary) {
        return Halt{Diagnostic{secondary.pos, "E_RUNTIME",
                               "double panic while unwinding: " + secondary.message}};
    }

    std::uint64_t claim(Object& object) {
        object.owner = next_token_++;
        return object.owner;
    }

    // 소유 값을 현재 영역의 가장 새로운 임시값으로 등록한다.
    void adopt(const Value& v) {
        if (v.object) owned_.push_back(Owned{v.object, claim(*v.object)});
    }

    // 소유 값을 `mark` 위치, 즉 그 위 등록들의 아래에 등록하여
    // 그것들을 비울 때도 살아남게 한다. 활성 내부 영역이 없을 때만 쓴다.
    void adopt_at(std::size_t mark, const Value& v) {
        if (v.object) {
            owned_.insert(owned_.begin() + static_cast<std::ptrdiff_t>(mark),
                          Owned{v.object, claim(*v.object)});
        }
    }

    // 슬롯의 소유권을 가져가는 구조체나 소유 배열을 만든다.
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

    // 각 정리 단계를 순서대로 한 번씩 실행한다. 기존 패닉 밖에서 처음 일어난
    // 패닉이 주 패닉이 된다. 그러면 나머지 단계는 되감기로 실행되고,
    // 패닉이 전파된다. 되감기 중 패닉이 나면 모든 것이 중단된다.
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

    // 구조체는 대여한 self로 소멸자를 실행한 뒤 소유 필드를
    // 선언 역순으로 해제한다. 배열은 역순으로 해제한다.
    void release(Owned entry) {
        if (!entry.live()) return;
        Object& object = *entry.object;
        object.released = true;
        object.owner = 0;
        object.resource.reset();
        if (auto arc = std::exchange(object.arc, {}); arc && arc->release())
            release(Owned{arc->box, object.children});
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

    // 등록 역순으로 해제해 나중에 등록된 값이 먼저 정리된다.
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

    // 영역의 정상 종료다.
    void drain(std::size_t mark) {
        if (mark >= owned_.size()) return;
        release_all(take_from(mark));
    }

    // `mark`에서 시작하는 영역을 벗어나는 패닉에 대해 핸들러에서 호출된다.
    void unwind_scope(const Diagnostic& d, std::size_t mark) {
        if (unwinding_ > 0) throw double_panic(d);
        unwind_all(take_from(mark));
    }

    // -- 호출 ----------------------------------------------------------------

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

    // 피호출자는 모든 소유 인수의 소유권을 가져간다.
    coop::Routine<Value> call(const Function& fn, std::vector<Value> args, Position pos) {
        const Depth depth(depth_, fn, pos, cleanup_calls_ ? call_limit + cleanup_call_reserve : call_limit);
        const std::size_t frame = owned_.size();
        Env env;
        const auto& parameters = analysis_.signatures.at(&fn).params;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            if (!is_live_handle_borrow(fn.params[i].type.name) && !parameters[i].shared_structure)
                adopt(args[i]);
            env.locals.emplace(fn.params[i].name, std::move(args[i]));
        }
        co_return co_await invoke(fn, env, frame);
    }

    // 진행 중인 값 있는 break를 잠시 치워 두었다가 되돌린다. 소멸자는 break가 블록을 빠져나가며
    // 정리하는 도중에 실행될 수 있으므로, 그 안의 `loop`가 바깥 break의 값을 가져가거나 덮지 않게 한다.
    struct PendingBreak {
        Value& value;
        Owned& owner;
        Value saved_value;
        Owned saved_owner;
        PendingBreak(Value& v, Owned& o)
            : value(v), owner(o), saved_value(std::exchange(v, Value{})), saved_owner(std::exchange(o, Owned{})) {}
        ~PendingBreak() {
            value = std::move(saved_value);
            owner = std::move(saved_owner);
        }
        PendingBreak(const PendingBreak&) = delete;
        PendingBreak& operator=(const PendingBreak&) = delete;
    };

    // 대여한 self로 소멸자를 실행한다.
    void destroy(const Function& destructor, const std::shared_ptr<Object>& self) {
        const PendingBreak pending(break_value_, break_owner_);
        const ScopedCount cleanup_call(cleanup_calls_);
        const Depth depth(depth_, destructor, destructor.pos, call_limit + cleanup_call_reserve);
        const std::size_t frame = owned_.size();
        Env env;
        Value borrowed;
        borrowed.object = self;
        env.locals.emplace("self", std::move(borrowed));
        // 소멸자는 정적으로 동기적이므로 절대 중단되지 않는다.
        invoke_sync(destructor, env, frame);
    }

    // 결과는 본문 정리와 사후 조건 동안 매개변수 아래에서 보호되며,
    // 성공했을 때만 임시값으로 호출자에게 넘겨진다.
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
                const Type& result_type = analysis_.signatures.at(&fn).result;
                if (!result.object && is_unit_result(result_type))
                    result = make_variant(result_type.structure, 0, {});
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
                // 바인더는 보호된 결과를 대여한다.
                if (!clause.binding.empty()) predicate_scope.locals.emplace(clause.binding, result);
                if (!condition(clause.predicate, predicate_scope)) {
                    fail(clause.pos, "E_RUNTIME", "postcondition failed in `" + fn.name + "`");
                }
            }
            drain(frame + (result.object ? 1 : 0));
            co_return result;
        } catch (const coop::Cancelled&) {
            drain(frame); // 취소는 패닉을 시작하지 않고 매개변수를 해제한다.
            throw;
        } catch (const Diagnostic& d) {
            const Owned pending = std::exchange(returns_.back(), Owned{});
            unwind_scope(d, frame);
            if (pending.object) unwind_all({pending});
            throw;
        }
    }

    // 계약 술어는 독립된 문처럼 평가된다.
    // 계약 술어는 정적으로 동기적이므로 절대 중단되지 않는다.
    bool condition(const Expr& predicate, Env& env) {
        const std::size_t temps = owned_.size();
        const bool holds = eval_sync(predicate, env).boolean;
        drain(temps);
        return holds;
    }

    void bind(const Statement& st, Env& env, std::size_t mark, Value v) {
        adopt_at(mark, v);
        drain(mark + (v.object ? 1 : 0));
        env.locals.emplace(st.name, Local(std::move(v), mark));
    }

    // 문 임시값은 각 문의 끝에서 비워지고, 꼬리 임시값은
    // 블록의 지역 변수보다 먼저, 지역 변수는 가장 새로운 것부터 비워진다.
    coop::Routine<Value> eval_block(const std::vector<Statement>& statements, Env& env) {
        const std::size_t mark = owned_.size();
        try {
            Value result;
            for (const Statement& st : statements) {
                const std::size_t temps = owned_.size();
                switch (st.kind) {
                case Statement::Kind::LocalStructure:
                case Statement::Kind::LocalFunction:
                    break;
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
                case Statement::Kind::Return:
                    co_await eval_return(st.values, env);
                    break;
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

    // 소유권을 가져가지 않고 수신자를 평가한다. 바인딩, 필드,
    // 원소는 제자리에서 대여하고, 다른 표현식은 임시값을 낸다.
    coop::Routine<Value> borrow(const Expr& e, Env& env) {
        if (info(e).variant || info(e).constant || info(e).explicit_nonfinite) co_return co_await eval(e, env);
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

    [[noreturn]] void return_value(Value value) {
        if (value.object) returns_.back() = Owned{value.object, claim(*value.object)};
        throw FunctionReturn{std::move(value)};
    }

    coop::Routine<Value> eval_return(const std::vector<Expr>& values, Env& env) {
        Value value;
        if (!values.empty()) value = co_await eval(values.front(), env);
        return_value(std::move(value));
    }

    Value make_variant(const StructInfo* structure, std::int32_t tag, std::vector<Value> payload) {
        Value discriminator;
        discriminator.integer = tag;
        payload.insert(payload.begin(), discriminator);
        return own(structure, std::move(payload));
    }

    Value take_field(Value& slot) {
        if (!slot.object) return slot;
        Value moved = std::exchange(slot, Value{});
        adopt(moved);
        return moved;
    }

    Value take_first_payload(Value& carrier) {
        return take_field(carrier.object->slots.at(1));
    }

    [[noreturn]] void propagate_error(Value value, const StructInfo* target) {
        if (value.object->structure == target) return_value(std::move(value));
        Value error = std::exchange(value.object->slots.at(1), Value{});
        return_value(make_variant(target, 1, {std::move(error)}));
    }

    Value checked_byte(std::int32_t input, Position pos, const StructInfo* result) {
        if (input >= 0 && input <= std::numeric_limits<std::uint8_t>::max())
            return make_variant(result, 0, {make_unsigned(static_cast<std::uint8_t>(input), Kind::UInt8)});
        return out_of_range(pos, result);
    }

    Value out_of_range(Position pos, const StructInfo* result) {
        Value file, line, column;
        file.i64 = pos.file;
        line.i64 = pos.line;
        column.i64 = pos.column;
        return make_variant(result, 1, {make_variant(checked_error_type().structure, 0, {file, line, column})});
    }

    coop::Routine<Value> construct(const Expr& e, const ExprInfo& meta, Env& env) {
        std::vector<Value> values;
        const std::size_t explicit_count = e.args.size() - e.update_base.has_value();
        for (std::size_t i = 0; i < explicit_count; ++i) {
            Value value = co_await eval(e.args[i], env); // 부분 생성은 소스의 평가 순서를 유지한다.
            if (!meta.unit_result_argument) values.push_back(std::move(value));
        }
        // 이름이나 필드 경로의 기반 값은 제자리에서 읽는다. 옮기지 않은 필드는
        // 원본에 남고 임시 기반 값은 일반 임시값 수명 규칙으로 정리한다.
        Value base;
        if (e.update_base) base = co_await borrow(e.args.back(), env);
        const auto* structure = meta.type.structure;
        const std::size_t header = meta.variant ? 1 : 0;
        std::vector<Value> slots(header + values.size() + meta.inherited_fields.size());
        if (meta.variant) slots.front().integer = meta.variant->tag;
        for (std::size_t i = 0; i < values.size(); ++i)
            slots.at(header + meta.field_indices.at(i)) = std::move(values[i]);
        for (const auto index : meta.inherited_fields)
            slots.at(index) = take_field(base.object->slots.at(index));
        co_return own(structure, std::move(slots));
    }

    bool matches(const Pattern& p, const Value& subject) const {
        switch (p.kind) {
        case Pattern::Kind::Tuple:
        case Pattern::Kind::Wildcard: return true;
        case Pattern::Kind::String: return subject.text == p.literal;
        case Pattern::Kind::Binding:
            if (!p.contextual_none || !analysis_.pattern_variant(p)) return true;
            [[fallthrough]];
        case Pattern::Kind::Variant: {
            const auto& info = analysis_.patterns.at(&p);
            const auto& slots = subject.object->slots;
            if (slots.front().integer != info.variant->tag) return false;
            for (std::size_t i = 0; i < p.fields.size(); ++i)
                if (!matches(p.fields[i].pattern, slots.at(1 + info.fields[i]))) return false;
            return true;
        }
        case Pattern::Kind::Boolean: case Pattern::Kind::Integer: case Pattern::Kind::JobPriority: {
            const auto tag = p.kind == Pattern::Kind::Boolean ? subject.boolean : subject.integer;
            return p.lo <= tag && tag <= p.hi;
        }
        }
        return false;
    }

    const Pattern* selected(const std::vector<Pattern>& patterns, const Value& subject) const {
        for (const Pattern& p : patterns) if (matches(p, subject)) return &p;
        return nullptr;
    }

    // 투영된 소유자를 초기화식의 임시값 아래에 둔다. 가드는 대여만 한다.
    // 패턴 가드는 필드를 빌려 읽고, 선택한 분기가 소유권을 가져갈 때만 원래 슬롯을 비운다.
    std::size_t project(const Pattern& pattern, Value& subject, Env& env, std::size_t keep, bool borrow) {
        const auto entry = analysis_.patterns.find(&pattern);
        if (entry == analysis_.patterns.end()) return keep;
        for (const auto& b : entry->second.bindings) {
            Value* field = &subject;
            for (const auto& step : b.path) field = &field->object->slots.at(step.slot());
            env.locals.emplace(b.name, Local(*field, keep));
            if (!borrow && field->object) {
                adopt_at(keep++, *field);
                *field = Value{};
            }
        }
        return keep;
    }

    coop::Routine<Value> pattern_let(const Statement& st, Env& env, std::size_t mark) {
        Value subject = co_await eval(st.values.front(), env);
        if (const Pattern* p = selected(st.patterns, subject)) {
            drain(project(*p, subject, env, mark, false));
        } else {
            drain(mark); // 실패 블록에 들어가기 전에 일치하지 않은 값을 해제한다.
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

    // break가 끝낼 때까지 본문을 반복한다. 값 있는 break의 값은 본문의 임시값을 정리한 뒤
    // 이 식의 임시값으로 다시 등록한다. 정리 중의 패닉에서는 보관한 값도 언와인드한다.
    coop::Routine<Value> eval_loop(const Expr& e, Env& env) {
        const std::size_t mark = owned_.size();
        for (;;) {
            bool stop = false;
            try {
                co_await eval(e.args.front(), env);
            } catch (LoopJump jump) {
                drain(mark);
                stop = jump == LoopJump::Break;
            } catch (const Diagnostic&) {
                const Owned pending = std::exchange(break_owner_, Owned{});
                break_value_ = Value{};
                if (pending.object) unwind_all({pending});
                throw;
            }
            if (stop) break;
            drain(mark);
        }
        Value result = std::exchange(break_value_, Value{});
        const Owned pending = std::exchange(break_owner_, Owned{});
        if (pending.object) owned_.push_back(pending);
        co_return result;
    }

    coop::Routine<Value> eval_for_await(const Expr& e, Env& env) {
        const std::size_t base = owned_.size();
        Value producer = co_await eval(e.args.front(), env);
        adopt_at(base, producer);
        const std::size_t iteration = base + (producer.object ? 1 : 0);
        drain(iteration);
        const auto& patterns = e.arms.front().patterns;
        for (;;) {
            std::vector<Value> args{producer};
            Value carrier = co_await call(*info(e).callee, std::move(args), *e.for_await);
            if (carrier.object->slots.front().integer != 0) break;
            Value item = take_first_payload(carrier);
            const Pattern* pattern = selected(patterns, item);
            if (!pattern) throw std::logic_error("checked for pattern did not match");
            Env local{&env, {}};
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

    coop::Routine<Value> eval_for(const Expr& e, Env& env) {
        const std::size_t base = owned_.size();
        const Expr& iterable = e.args.front();
        const Type& type = info(iterable).type;
        const bool shared = type.shared_structure;
        Value sequence = co_await eval(iterable, env);
        if (!shared) adopt_at(base, sequence);
        const std::size_t iteration = base + (sequence.object && !shared ? 1 : 0);
        drain(iteration);
        const auto& patterns = e.arms.front().patterns;
        const bool range = type.kind == Kind::Range;
        if (shared) sequence.object->retain_gap.finish(sequence.object->slots);
        const std::int64_t past = range ? sequence.range.past : shared ?
            static_cast<std::int64_t>(sequence.object->slots.size()) : type.length;
        for (std::int64_t i = range ? sequence.range.first : 0; i < past; ++i) {
            Value item;
            if (range) {
                item.integer = static_cast<std::int32_t>(i);
            } else if (shared) {
                item = sequence.object->slots.at(i);
            } else if (sequence.object) {
                item = std::exchange(sequence.object->slots.at(i), Value{});
                adopt(item); // 패턴 투영이 끝날 때까지 버려진 필드도 소유한다.
            } else {
                item = sequence.items->at(sequence.items->size() == 1 ? 0 : i);
            }
            Env local{&env, {}};
            const Pattern* pattern = selected(patterns, item);
            if (!pattern) throw std::logic_error("checked for pattern did not match");
            drain(project(*pattern, item, local, iteration, shared));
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
        const bool shared = info(e.args.front()).type.shared_structure;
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
            project(*p, subject, local, owned_.size(), shared);
            Value result = co_await eval(e.args[arm.value], local);
            // 바인딩이 없는 arm에는 기존 match arm 임시값 수명을 유지한다.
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
        if (meta.unit_result_argument) co_return co_await eval(e.args.front(), env);
        if (meta.i64_literal) {
            Value v;
            v.i64 = *meta.i64_literal;
            co_return v;
        }
        if (meta.f32_literal) {
            Value v;
            v.number32 = *meta.f32_literal;
            co_return v;
        }
        if (meta.unsigned_literal) co_return make_unsigned(*meta.unsigned_literal, scalar_storage_kind(meta.type));
        if (meta.i32_literal) {
            Value v;
            v.integer = *meta.i32_literal;
            co_return v;
        }
        if (meta.constant || meta.explicit_nonfinite) {
            Value v;
            if (const auto* number = std::get_if<double>(&meta.constant_scalar)) v.number = *number;
            else if (const auto* number = std::get_if<float>(&meta.constant_scalar)) v.number32 = *number;
            else if (const auto* boolean = std::get_if<bool>(&meta.constant_scalar)) v.boolean = *boolean;
            else v.text = std::get<std::string>(meta.constant_scalar);
            co_return v;
        }
        switch (e.kind) {
        case Expr::Kind::Closure:
        case Expr::Kind::MoveClosure: {
            std::vector<Value> captures;
            captures.reserve(meta.closure->captures.size());
            for (const auto& capture : meta.closure->captures) {
                Value& current = env.find(capture.name)->value;
                captures.push_back(capture.owned ? take_field(current) : current);
            }
            co_return own(meta.type.structure, std::move(captures));
        }
        case Expr::Kind::AsyncMove: {
            std::vector<Value> captures;
            captures.reserve(meta.closure->captures.size());
            for (const auto& capture : meta.closure->captures) {
                Value& current = env.find(capture.name)->value;
                captures.push_back(capture.owned ? take_field(current) : current);
            }
            co_return own(meta.type.structure, std::move(captures));
        }
        case Expr::Kind::Unit:
            co_return Value{};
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
        case Expr::Kind::Loop: co_return co_await eval_loop(e, env);
        case Expr::Kind::For:
            if (e.for_await) co_return co_await eval_for_await(e, env);
            co_return co_await eval_for(e, env);
        case Expr::Kind::Range: {
            const Value first = co_await eval(e.args[0], env);
            const Value end = co_await eval(e.args[1], env);
            Value result;
            result.range = I32Range::bounded(first.integer, end.integer, is_inclusive_range(e.text));
            co_return result;
        }
        case Expr::Kind::Break:
            if (!e.args.empty()) {
                // return과 같이 값의 소유권을 따로 보관해, 빠져나가는 블록의 정리가 값을 해제하지 않게 한다.
                Value value = co_await eval(e.args.front(), env);
                if (value.object) break_owner_ = Owned{value.object, claim(*value.object)};
                break_value_ = std::move(value);
            }
            throw LoopJump::Break;
        case Expr::Kind::Return: co_return co_await eval_return(e.args, env);
        case Expr::Kind::Continue: throw LoopJump::Continue;
        case Expr::Kind::Block: {
            Env local{&env, {}};
            co_return co_await eval_block(e.body, local);
        }
        case Expr::Kind::Number: {
            Value v;
            if (meta.type.kind == Kind::Float32) v.number32 = finite(meta.number32, e.pos, "the numeric literal");
            else v.number = finite(meta.number, e.pos, "the numeric literal");
            co_return v;
        }
        case Expr::Kind::String: case Expr::Kind::CodeLiteral: {
            Value v;
            v.text = e.kind == Expr::Kind::String ? e.text : e.args.front().text;
            co_return v;
        }
        case Expr::Kind::Name: {
            Value v = co_await borrow(e, env);
            if (!meta.type.shared_structure) adopt(v); // 소유 값만 바인딩에서 이동해 나간다.
            co_return v;
        }
        case Expr::Kind::Field: {
            const Value receiver = co_await borrow(e.args[0], env);
            co_return take_field(receiver.object->slots.at(meta.field_index));
        }
        case Expr::Kind::Await: {
            if (meta.closure) {
                Value future = co_await eval(e.args[0], env);
                std::vector<Value> owned;
                owned.reserve(future.object->slots.size());
                for (Value& capture : future.object->slots) owned.push_back(take_field(capture));
                co_return co_await call(*meta.callee, std::move(owned), e.pos);
            }
            // 검사된 async 호출이나 메서드는 일반 평가 경로에서 실행된다.
            // 이를 await하는 것은 위임한 뒤 그 결과로 재개할 뿐이다.
            co_return co_await eval(e.args.at(0), env);
        }
        case Expr::Kind::Scope:
        case Expr::Kind::Timeout: {
            co_return co_await eval_scope(e, env);
        }
        case Expr::Kind::Construct: co_return co_await construct(e, meta, env);
        case Expr::Kind::Tuple: co_return co_await construct(e, meta, env);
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
            if (meta.callee) co_return co_await eval_call(e, meta, env);
            co_return co_await eval_method(e, meta, env);
        }
        case Expr::Kind::Propagate: {
            Value value = co_await eval(e.args.front(), env);
            auto& object = *value.object;
            if (object.slots.front().integer == 0) {
                if (meta.type.kind == Kind::Void) co_return Value{};
                co_return take_first_payload(value);
            }
            propagate_error(std::move(value), meta.propagation_result);
        }
        case Expr::Kind::OptionalChain: {
            Value receiver = co_await eval(e.args.front(), env);
            if (receiver.object->slots.front().integer != 0) {
                if (meta.propagation_result) propagate_error(std::move(receiver), meta.propagation_result);
                co_return make_variant(meta.type.structure, 1, {});
            }
            Env active{&env, {}};
            const Type& input = info(e.args.front()).type;
            if (is_option(input) || result_success_type(*input.structure).kind != Kind::Void)
                active.locals.emplace(std::string(), take_first_payload(receiver));
            else
                active.locals.emplace(std::string(), Value{});
            Value value = co_await eval(e.args.back(), active);
            if (meta.chain_wraps) co_return make_variant(meta.type.structure, 0, {std::move(value)});
            co_return value;
        }
        case Expr::Kind::ChainValue:
            co_return env.find(e.text)->value;
        case Expr::Kind::Coalesce: {
            Value optional = co_await eval(e.args.front(), env);
            if (optional.object->slots.front().integer == 0) co_return take_first_payload(optional);
            co_return co_await eval(e.args.back(), env);
        }
        case Expr::Kind::Unary: {
            if (e.text == "&") {
                if (meta.type.kind == Kind::Text) co_return co_await eval(e.args.front(), env);
                if (meta.type.shared_structure) co_return co_await borrow(e.args.front(), env);
                Value reference;
                auto& owner = env.find(e.args.front().text)->value;
                reference.cell_ref = owner.cell_ref ? owner.cell_ref : &owner.integer;
                co_return reference;
            }
            Value v = co_await eval(e.args[0], env);
            // `*`는 대여한 패턴이 묶은 복사 스칼라만 받으므로(check_dereference) 바인딩의 값이 곧 결과다.
            if (e.text == "*") co_return v;
            if (e.text == "!") {
                v.boolean = !v.boolean;
            } else if (e.text == "-") {
                if (meta.type.kind == Kind::Int32) {
                    v.integer = eval_i32('-', 0, v.integer, e.pos);
                } else if (meta.type.kind == Kind::Int64) {
                    v.i64 = eval_i64('-', 0, v.i64, e.pos);
                } else if (meta.type.kind == Kind::Float32) {
                    v.number32 = -v.number32;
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
            if (target.kind == Expr::Kind::Field) {
                const Value receiver = co_await borrow(target.args.front(), env);
                auto& parent = *receiver.object;
                if (next.object) next.object->owner = parent.children;
                const Value old = std::exchange(parent.slots.at(info(target).field_index), std::move(next));
                if (old.object) release(Owned{old.object, parent.children});
                co_return Value{};
            }
            if (target.kind == Expr::Kind::Index) {
                const Value receiver = co_await borrow(target.args.front(), env);
                const Value index = co_await eval(target.args[1], env);
                auto& parent = *receiver.object;
                parent.retain_gap.finish(parent.slots);
                if (index.integer < 0 || static_cast<std::size_t>(index.integer) >= parent.slots.size())
                    fail(target.pos, "E_RUNTIME", "Vec index out of bounds");
                if (next.object) next.object->owner = parent.children;
                const Value old = std::exchange(parent.slots[static_cast<std::size_t>(index.integer)], std::move(next));
                if (old.object) release(Owned{old.object, parent.children});
                co_return Value{};
            }
            Local& local = *env.find(target.text);
            if (next.object) {
                // 기존 소멸자가 성공할 때까지 RHS를 임시값으로 등록된 상태로 유지한다.
                // 자기 자신으로의 이동은 이미 기존 등록을 무효화했다.
                release(std::exchange(owned_.at(local.owner_slot), Owned{}));
                owned_.at(local.owner_slot) = Owned{next.object, claim(*next.object)};
            }
            local.value = std::move(next);
            co_return Value{};
        }
        case Expr::Kind::Cast: {
            Value v = co_await eval(e.args[0], env);
            const Kind source = info(e.args[0]).type.kind;
            if (source == Kind::Float32) {
                if (meta.type.kind == Kind::Number) v.number = v.number32;
                co_return v;
            }
            if (meta.i32_scale != 1) {
                v.integer = eval_i32_scale(v.integer, meta.i32_scale, e.pos);
                co_return v;
            }
            if (meta.type.kind == Kind::Int64) {
                v.i64 = eval_i64_scale(to_i64(v, source), meta.i64_scale, e.pos);
                co_return v;
            }
            if (is_unsigned_integer(source)) {
                const auto value = unsigned_value(v, source);
                if (is_unsigned_integer(meta.type.kind)) co_return make_unsigned(value, meta.type.kind);
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(value);
                if (meta.type.kind == Kind::Number) v.number = value;
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(value);
                co_return v;
            }
            if (source == Kind::Int32) {
                if (meta.type.kind == Kind::Number) {
                    v.number = static_cast<double>(v.integer); // 모든 i32에 대해 정확하다.
                }
                co_return v;
            }
            if (meta.type.kind == Kind::Number) {
                // 별도로 반올림한 곱셈 뒤에 아핀 오프셋을 더한다(결코 융합하지 않는다).
                v.number = finite(convert_unit_value(v.number, meta.number, meta.offset), e.pos,
                                  "the unit conversion result");
            }
            co_return v;
        }
        case Expr::Kind::Array:
        case Expr::Kind::Repeat: {
            // Repeat는 길이가 0이어도 평가할 인수가 하나 있다.
            std::vector<Value> elements;
            elements.reserve(e.args.size());
            for (const Expr& element : e.args) {
                Value value = co_await eval(element, env); // 왼쪽에서 오른쪽으로, 각각 한 번씩 평가한다.
                elements.push_back(std::move(value));
            }
            if (is_owned(meta.type)) {
                // [r; 1]은 r을 안으로 이동하고, [r; 0]은 r을 문장의 임시값으로 남긴다.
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

    // 마감 시한은 인라인 본문과 그 후손을 포괄하며, 합류에 쓴 시간도 포함한다.
    // 시간 초과는 그 후손의 정리가 끝난 뒤 호출자에게 반환된다.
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

    // 부모는 인수를 소스 순서대로 한 번 평가한다. 자식은
    // 스케줄러가 처음 폴링할 때 검사된 비동기 함수를 시작한다.
    coop::Routine<Value> eval_spawn(const Expr& e, Env& env) {
        const Value scope = co_await borrow(e.args[0], env);
        const Expr& call = e.args[1];
        const ExprInfo& checked = info(call);
        std::vector<Value> args(call.args.size() + checked.default_arguments.size());
        for (std::size_t i = 0; i < call.args.size(); ++i) {
            args[checked.argument_slot(i)] = co_await eval(call.args[i], env);
        }
        for (const auto& [slot, value] : checked.default_arguments) {
            Env declared;
            args[slot] = co_await eval(value->default_expression(), declared);
        }
        auto child = task(analysis_, in_, out_, audit_, scheduler_, *checked.callee, std::move(args), call.pos,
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
        const Type& sequence = info(e.args[0]).type;
        if (sequence.kind == Kind::Struct) {
            // Vec: retain이 남긴 빈 구간을 먼저 정리하고, 원소를 옮기지 않고 빌린다.
            auto& entries = receiver.object->slots;
            receiver.object->retain_gap.finish(entries);
            if (index.integer < 0 || static_cast<std::size_t>(index.integer) >= entries.size())
                fail(e.pos, "E_RUNTIME", std::string(vector_index_error));
            Value element = entries[static_cast<std::size_t>(index.integer)];
            co_return element;
        }
        const std::int32_t length = sequence.length;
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
        case Builtin::VecNew:
            co_return own(meta.type.structure, {});
        case Builtin::ArcNew: {
            Value payload = co_await eval(e.args.front(), env);
            Value box = own(meta.type.structure, {std::move(payload)});
            auto arc = std::make_shared<ArcStorage<std::shared_ptr<Object>>>(box.object);
            Value handle = own(meta.type.structure, {});
            // 상자의 소유자 토큰은 마지막 핸들을 정리할 때까지 공유한다.
            box.object->owner = handle.object->children;
            handle.object->arc = std::move(arc);
            co_return handle;
        }
        case Builtin::DurationFromSeconds: {
            const auto seconds = co_await eval(e.args[meta.argument_slot(0) == 0 ? 0 : 1], env);
            Value value;
            const auto error = round_duration_seconds(seconds.number, value.i64);
            if (error != DurationError::None)
                fail(e.pos, "E_RUNTIME", std::string(duration_error(error)));
            co_return value;
        }
        case Builtin::StringFrom:
            co_return co_await borrow(e.args.front(), env);
        case Builtin::BoundedRangeNew: {
            const Value input = co_await eval(e.args.front(), env);
            const auto& range = *result_success_type(*meta.type.structure).structure->bounded_range;
            const auto* floating = std::get_if<RangeBounds<float>>(&range.bounds);
            const bool valid = floating ? floating->contains(input.number32) :
                std::get<RangeBounds<std::int64_t>>(range.bounds).contains(to_i64(input, range.base.kind));
            if (valid) co_return make_variant(meta.type.structure, 0, {input});
            co_return out_of_range(e.pos, meta.type.structure);
        }
        case Builtin::CodeParse: {
            const Value input = co_await eval(e.args.front(), env);
            const std::int32_t system = e.text == "loinc::parse" ? 0 : e.text == "snomed::parse" ? 1 : 2;
            if (salus::native::is_valid_terminology_code(input.text, system)) {
                co_return make_variant(meta.type.structure, 0, {input});
            }
            co_return make_variant(meta.type.structure, 1,
                                   {make_variant(parse_error_type().structure, 0, {})});
        }
        case Builtin::BoundedRangeFromStr: {
            const Value input = co_await eval(e.args.front(), env);
            const auto& range = *result_success_type(*meta.type.structure).structure->bounded_range;
            std::int32_t scalar_kind = -1;
            switch (range.base.kind) {
            case Kind::UInt8: scalar_kind = 0; break;
            case Kind::UInt16: scalar_kind = 1; break;
            case Kind::UInt32: scalar_kind = 2; break;
            case Kind::Int32: scalar_kind = 3; break;
            case Kind::Int64: scalar_kind = 4; break;
            default: break;
            }
            const auto parsed = parse_decimal_scalar(input.text, scalar_kind);
            if (!parsed) {
                co_return make_variant(meta.type.structure, 1,
                                       {make_variant(parse_error_type().structure, 0, {})});
            }
            if (!std::get<RangeBounds<std::int64_t>>(range.bounds).contains(*parsed)) {
                co_return make_variant(meta.type.structure, 1,
                                       {make_variant(parse_error_type().structure, 1, {})});
            }
            Value scalar;
            switch (range.base.kind) {
            case Kind::UInt8: scalar.u8 = static_cast<std::uint8_t>(*parsed); break;
            case Kind::UInt16: scalar.u16 = static_cast<std::uint16_t>(*parsed); break;
            case Kind::UInt32: scalar.u32 = static_cast<std::uint32_t>(*parsed); break;
            case Kind::Int32: scalar.integer = static_cast<std::int32_t>(*parsed); break;
            case Kind::Int64: scalar.i64 = *parsed; break;
            default: break;
            }
            co_return make_variant(meta.type.structure, 0, {scalar});
        }
        case Builtin::TryFromU8: {
            const Value input = co_await eval(e.args.front(), env);
            co_return checked_byte(input.integer, e.pos, meta.type.structure);
        }
        case Builtin::LiveDrop: {
            const Value value = co_await eval(e.args[0], env);
            release(Owned{value.object, value.object->owner});
            co_return Value{};
        }
        case Builtin::LiveIo: {
            live_io::Scalars scalars{};
            live_io::Resources resources{};
            std::string text;
            std::string extra;
            bool has_text = false;
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                const Expr& arg = e.args[i];
                Value value;
                if (i < meta.borrowed_args.size() && meta.borrowed_args[i]) value = co_await borrow(arg, env);
                else value = co_await eval(arg, env);
                scalars[i] = value.integer;
                if (value.object) resources[i] = value.object->resource.get();
                if (info(arg).type.kind == Kind::Text) {
                    if (!has_text) { text = std::move(value.text); has_text = true; }
                    else extra = std::move(value.text);
                }
            }
            if (live_io::may_block(meta.live_op)) out_.flush();
            try {
                auto result = live_io::call(meta.live_op, scalars, resources, text, extra);
                if (result.resource) {
                    Value value = own(nullptr, {});
                    value.object->resource = std::move(result.resource);
                    co_return value;
                }
                Value value;
                value.integer = result.integer;
                if (result.has_i64) value.i64 = result.integer64;
                if (result.text) value.text = std::move(*result.text);
                co_return value;
            } catch (const live_io::Error& error) {
                fail(e.pos, "E_RUNTIME", error.what());
            } catch (const std::bad_alloc&) {
                fail(e.pos, "E_RUNTIME", "binary I/O allocation failed");
            }
        }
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
            out_.flush(); // 앞선 출력이 먼저 온다.
            audit_ << audit_line(mask_output_ ? "<masked>" : label.text);
            audit_.flush();
            co_return Value{};
        }
        case Builtin::DevBreakpointIf: {
            (void)co_await eval(e.args[0], env);
            co_return Value{};
        }
        case Builtin::DevTrace: {
            (void)co_await eval(e.args[0], env);
            co_return Value{};
        }
        case Builtin::TaskSupervise: {
            const Value max_v = co_await eval(e.args[0], env);
            const Value win_v = co_await eval(e.args[1], env);
            if (max_v.integer < 0) fail(e.pos, "E_RUNTIME", "supervisor max_restarts must be non-negative");
            if (win_v.integer < 0) fail(e.pos, "E_RUNTIME", "supervisor within_ticks must be non-negative");
            const Expr& child_expr = e.args[2];
            const ExprInfo& super_info = info(e);
            const Function* child_fn = super_info.callee;
            const Function* fail_fn = super_info.secondary_callee;
            std::vector<Value> child_args;
            child_args.reserve(child_expr.args.size());
            for (const Expr& a : child_expr.args) child_args.push_back(co_await eval(a, env));

            std::deque<std::int32_t> failures;
            std::int32_t attempt = 0;
            while (true) {
                ++attempt;
                bool failed = false;
                auto* prev_notifier = ast_panic_notifier;
                std::function<void()> current_notifier = [this, fail_fn, attempt, pos = e.pos]() {
                    Value arg;
                    arg.integer = attempt;
                    // 동기 실패 통지 콜백은 언와인드보다 먼저 실행된다(CL-76).
                    (void)call(*fail_fn, {arg}, pos).sync();
                };
                ast_panic_notifier = &current_notifier;
                try {
                    (void)co_await call(*child_fn, child_args, child_expr.pos);
                } catch (const Diagnostic&) {
                    failed = true;
                }
                ast_panic_notifier = prev_notifier;
                if (!failed) {
                    Value ok;
                    ok.boolean = true;
                    co_return ok;
                }
                const std::int32_t now = scheduler_.now();
                failures.push_back(now);
                while (!failures.empty() && (now - failures.front()) > win_v.integer) failures.pop_front();
                if (max_v.integer == 0 || static_cast<std::int32_t>(failures.size()) > max_v.integer) {
                    Value escalated;
                    escalated.boolean = false;
                    co_return escalated;
                }
            }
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
        case Builtin::CellNew:
            co_return co_await eval(e.args.front(), env);
        case Builtin::AtomicNew: {
            const Value initial = co_await eval(e.args.front(), env);
            Value v;
            v.atomic = std::make_shared<coop::AtomicI32>(initial.integer);
            co_return v;
        }
        case Builtin::ReadLine: {
            out_.flush(); // 블로킹하기 전에 프롬프트가 보이게 한다.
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
        case Builtin::TextTrim: {
            const Value value = co_await eval(e.args[0], env);
            Value v;
            v.text = std::string(text_trim(value.text));
            co_return v;
        }
        case Builtin::TextContains: {
            const Value value = co_await eval(e.args[0], env);
            const Value needle = co_await eval(e.args[1], env);
            Value v;
            v.boolean = text_contains(value.text, needle.text);
            co_return v;
        }
        case Builtin::TextStartsWith: {
            const Value value = co_await eval(e.args[0], env);
            const Value prefix = co_await eval(e.args[1], env);
            Value v;
            v.boolean = text_starts_with(value.text, prefix.text);
            co_return v;
        }
        case Builtin::TextEndsWith: {
            const Value value = co_await eval(e.args[0], env);
            const Value suffix = co_await eval(e.args[1], env);
            Value v;
            v.boolean = text_ends_with(value.text, suffix.text);
            co_return v;
        }
        case Builtin::TextReplace: {
            const Value value = co_await eval(e.args[0], env);
            const Value from = co_await eval(e.args[1], env);
            const Value to = co_await eval(e.args[2], env);
            Value v;
            v.text = text_replace(value.text, from.text, to.text);
            co_return v;
        }
        case Builtin::TextParseI32Ok: {
            const Value value = co_await eval(e.args[0], env);
            Value v;
            v.boolean = text_parse_int_ok(value.text, 3);
            co_return v;
        }
        case Builtin::TextParseI32: {
            const Value value = co_await eval(e.args[0], env);
            Value v;
            v.integer = static_cast<std::int32_t>(text_parse_int_value(value.text, 3));
            co_return v;
        }
        case Builtin::TextParseI64Ok: {
            const Value value = co_await eval(e.args[0], env);
            Value v;
            v.boolean = text_parse_int_ok(value.text, 4);
            co_return v;
        }
        case Builtin::TextParseI64: {
            const Value value = co_await eval(e.args[0], env);
            Value v;
            v.i64 = text_parse_int_value(value.text, 4);
            co_return v;
        }
        case Builtin::FromAbsolute: {
            Value v = co_await eval(e.args.front(), env); // 정확히 한 번 평가된다.
            v.number = finite(convert_unit_value(v.number, meta.number, meta.offset), e.pos,
                              "the unit conversion result");
            co_return v;
        }
        case Builtin::None:
            break;
        }
        if (meta.callee == nullptr) fail(e.pos, "E_RUNTIME", "missing checked callee");
        const bool consume = meta.closure && meta.closure->access == CaptureAccess::Consume;
        Value* environment = meta.closure && !meta.closure->captures.empty() ? &env.find(e.text)->value : nullptr;
        const auto captures = environment ? environment->object : nullptr;
        const std::size_t hidden = captures ? captures->slots.size() : 0;
        std::vector<Value> args(hidden + e.args.size() + meta.default_arguments.size());
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Expr& arg = e.args[i];
            Value value;
            const Type& type = info(arg).type;
            if ((i == 0 && meta.callee->borrowed_receiver()) || (type.kind == Kind::Closure && type.shared_structure) ||
                (i < meta.borrowed_args.size() && meta.borrowed_args[i])) value = co_await borrow(arg, env);
            else value = co_await eval(arg, env);
            if (i == 0 && meta.arc_receiver) {
                while (value.object->arc) {
                    Value payload = value.object->arc->box->slots.front();
                    value = std::move(payload);
                }
            }
            args[hidden + meta.argument_slot(i)] = std::move(value);
        }
        for (const auto& [slot, value] : meta.default_arguments) {
            Env declared;
            args[hidden + slot] = co_await eval(value->default_expression(), declared);
        }
        if (consume) take_field(*environment);
        const auto& signature = analysis_.signatures.at(meta.callee);
        for (std::size_t i = 0; i < hidden; ++i) {
            auto& captured = captures->slots[i];
            const Type& parameter = signature.params[i];
            if (parameter.kind == Kind::CellRef) {
                Value reference;
                reference.cell_ref = &captured.integer;
                args[i] = std::move(reference);
            } else {
                args[i] = consume && !parameter.shared_structure ? take_field(captured) : captured;
            }
        }
        if (meta.discarded_async_call) co_return Value{};
        co_return co_await call(*meta.callee, std::move(args), e.pos);
    }

    coop::Routine<Value> eval_method(const Expr& e, const ExprInfo& meta, Env& env) {
        if (meta.method == Method::Spawn || meta.method == Method::SpawnJob) {
            // 여기서 자식 호출을 평가하기 전에 가로챈다.
            co_return co_await eval_spawn(e, env);
        }
        Value receiver = co_await borrow(e.args[0], env); // 수신자는 빌려 쓰며 결코 이동하지 않는다.
        if (meta.method == Method::ArcClone) {
            Value clone = own(meta.type.structure, {});
            clone.object->children = receiver.object->children;
            clone.object->arc = receiver.object->arc;
            clone.object->arc->retain();
            co_return clone;
        }
        if (meta.builtin == Builtin::StringFrom) co_return receiver;
        if (meta.method == Method::VecRetain) {
            auto& object = *receiver.object;
            object.retain_gap.finish(object.slots);
            const auto& predicate = meta.closure->body;
            for (std::size_t i = 0; i < object.slots.size(); ++i) {
                std::vector<Value> input{object.slots[i]};
                const Value kept = co_await call(predicate, std::move(input), e.pos);
                if (kept.boolean) {
                    object.retain_gap.keep(object.slots, i);
                } else {
                    const std::size_t mark = owned_.size();
                    adopt(object.retain_gap.reject(object.slots, i));
                    drain(mark);
                }
            }
            object.retain_gap.finish(object.slots);
            co_return Value{};
        }
        std::vector<Value> args;
        for (std::size_t i = 1; i < e.args.size(); ++i) {
            Value value = co_await eval(e.args[i], env);
            args.push_back(std::move(value));
        }
        switch (meta.method) {
        case Method::FloatMin:
        case Method::FloatMax: {
            Value value;
            value.number = float_bound(receiver.number, args.front().number, meta.method == Method::FloatMin);
            co_return value;
        }
        case Method::FloatIsNan:
        case Method::FloatIsFinite: {
            Value value;
            value.boolean = meta.method == Method::FloatIsFinite ? std::isfinite(receiver.number) : std::isnan(receiver.number);
            co_return value;
        }
        case Method::VecLen: {
            receiver.object->retain_gap.finish(receiver.object->slots);
            Value length;
            length.integer = static_cast<std::int32_t>(receiver.object->slots.size());
            co_return length;
        }
        case Method::VecPush: {
            auto& entries = receiver.object->slots;
            receiver.object->retain_gap.finish(entries);
            if (entries.size() >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
                fail(e.pos, "E_RUNTIME", std::string(vector_growth_error));
            try { entries.push_back(std::move(args.front())); }
            catch (const std::bad_alloc&) { fail(e.pos, "E_RUNTIME", std::string(vector_growth_error)); }
            if (entries.back().object) entries.back().object->owner = receiver.object->children;
            co_return Value{};
        }
        case Method::VecRemove: {
            auto& entries = receiver.object->slots;
            receiver.object->retain_gap.finish(entries);
            const auto index = static_cast<std::size_t>(args.front().integer);
            if (index >= entries.size()) fail(e.pos, "E_RUNTIME", std::string(vector_index_error));
            const auto entry = entries.begin() + static_cast<std::ptrdiff_t>(index);
            Value value = std::move(*entry);
            entries.erase(entry);
            adopt(value);
            co_return value;
        }
        case Method::Into:
            receiver.i64 = to_i64(receiver, info(e.args[0]).type.kind);
            co_return receiver;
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
        case Method::CellGet: {
            Value result;
            result.integer = receiver.cell_ref ? *receiver.cell_ref : receiver.integer;
            co_return result;
        }
        case Method::CellSet:
            if (receiver.cell_ref) *receiver.cell_ref = args.front().integer;
            else env.find(e.args.front().text)->value.integer = args.front().integer;
            co_return Value{};
        case Method::AtomicLoad: {
            Value v;
            v.integer = co_await scheduler_.load(*receiver.atomic, e.pos);
            co_return v;
        }
        case Method::AtomicStore: {
            co_await scheduler_.store(*receiver.atomic, args.at(0).integer, e.pos);
            co_return Value{};
        }
        case Method::PhiReveal: {
            audit_ << "audit:" << args.at(0).text << '\n';
            co_return receiver;
        }
        case Method::Clone:
        case Method::None: case Method::ArcClone:
            break;
        case Method::Spawn: case Method::SpawnJob: case Method::VecRetain:
            // 별도 실행 경로에서 인수를 처리한다.
            break;
        }
        co_return receiver;
    }

    coop::Routine<Value> eval_binary(const Expr& e, Env& env, std::string op, Kind result) {
        const Type& operand_type = info(e.args[0]).type;
        if (is_option(operand_type)) {
            const Value left = co_await borrow(e.args[0], env);
            const Value right = co_await borrow(e.args[1], env);
            Value out;
            out.boolean = equal_options(operand_type, left, right) == (op == "==");
            co_return out;
        }
        const Value left = co_await eval(e.args[0], env);
        if (is_short_circuit(op)) {
            if ((op == "&&" && !left.boolean) || (op == "||" && left.boolean)) co_return left;
            co_return co_await eval(e.args[1], env);
        }
        const Value right = co_await eval(e.args[1], env);

        const Kind operand = scalar_storage_kind(operand_type);
        if (operand == Kind::Affine) {
            Value p;
            p.xyz = {-right.xyz[0], -right.xyz[1], right.xyz[2]};
            co_return p;
        }

        Value v;
        if (result == Kind::Bool) {
            v.boolean = compare_scalar(op, operand, left, right);
            co_return v;
        }
        if (result == Kind::Int32) {
            v.integer = eval_i32(op.front(), left.integer, right.integer, e.pos);
            co_return v;
        }
        if (result == Kind::Int64) {
            v.i64 = eval_i64(op.front(), left.i64, right.i64, e.pos);
            co_return v;
        }
        if (result == Kind::Float32) {
            if (op == "/" && right.number32 == 0.0f) fail(e.pos, "E_RUNTIME", "division by zero");
            v.number32 = finite(float32_arithmetic(op.front(), left.number32, right.number32), e.pos,
                                "the result of `" + op + "`");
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

    static bool compare_scalar(std::string_view op, Kind kind, const Value& left, const Value& right) {
        if (kind == Kind::Int32 || kind == Kind::JobPriority) return compare_numbers(op, left.integer, right.integer);
        if (kind == Kind::Int64) return compare_numbers(op, left.i64, right.i64);
        if (is_unsigned_integer(kind)) return compare_numbers(op, unsigned_value(left, kind), unsigned_value(right, kind));
        if (kind == Kind::Number) return compare_numbers(op, left.number, right.number);
        if (kind == Kind::Float32) return compare_numbers(op, left.number32, right.number32);
        const bool equal = kind == Kind::Bool ? left.boolean == right.boolean : left.text == right.text;
        return equal == (op == "==");
    }

    static bool equal_options(const Type& type, const Value& left, const Value& right) {
        const Type* payload = &type;
        const Value* a = &left;
        const Value* b = &right;
        while (is_option(*payload)) {
            const auto tag = a->object->slots.front().integer;
            if (tag != b->object->slots.front().integer) return false;
            if (tag != 0) return true;
            a = &a->object->slots.at(1);
            b = &b->object->slots.at(1);
            payload = &option_payload(*payload->structure);
        }
        return compare_scalar("==", scalar_storage_kind(*payload), *a, *b);
    }

    // -- 동기 AST 고속 경로(코루틴 프레임 힙 할당 제거) -----------------------

    bool is_sync_expr(const Expr& e, std::unordered_set<const Function*>& visiting) {
        switch (e.kind) {
        case Expr::Kind::Scope:
        case Expr::Kind::Timeout:
        case Expr::Kind::Await:
        case Expr::Kind::AsyncMove:
            return false;
        case Expr::Kind::For:
            if (e.for_await) return false;
            break;
        default:
            break;
        }
        const auto it = analysis_.exprs.find(&e);
        if (it != analysis_.exprs.end()) {
            const ExprInfo& meta = it->second;
            if (meta.builtin == Builtin::SleepUntil || meta.builtin == Builtin::TaskSupervise) return false;
            switch (meta.method) {
            case Method::Spawn:
            case Method::SpawnJob:
            case Method::ChannelSend:
            case Method::ChannelRecv:
            case Method::NextJob:
            case Method::AtomicLoad:
            case Method::AtomicStore:
            case Method::VecRetain:
                return false;
            default:
                break;
            }
            if (meta.callee != nullptr) {
                if (meta.callee->is_async) return false;
                if (!visiting.contains(meta.callee) && !is_sync_fn_impl(*meta.callee, visiting)) return false;
            }
        }
        for (const Expr& arg : e.args) {
            if (!is_sync_expr(arg, visiting)) return false;
        }
        for (const Statement& st : e.body) {
            if (!is_sync_stmt(st, visiting)) return false;
        }
        return true;
    }

    bool is_sync_stmt(const Statement& st, std::unordered_set<const Function*>& visiting) {
        for (const Expr& v : st.values) {
            if (!is_sync_expr(v, visiting)) return false;
        }
        return true;
    }

    bool is_sync_fn_impl(const Function& fn, std::unordered_set<const Function*>& visiting) {
        if (fn.is_async) return false;
        const auto cached = sync_fn_cache_.find(&fn);
        if (cached != sync_fn_cache_.end()) return cached->second;
        visiting.insert(&fn);
        bool ok = true;
        for (const Statement& st : fn.body) {
            if (!is_sync_stmt(st, visiting)) { ok = false; break; }
        }
        visiting.erase(&fn);
        sync_fn_cache_.emplace(&fn, ok);
        return ok;
    }

    bool is_sync_fn(const Function& fn) {
        if (fn.is_async) return false;
        const auto cached = sync_fn_cache_.find(&fn);
        if (cached != sync_fn_cache_.end()) return cached->second;
        std::unordered_set<const Function*> visiting;
        return is_sync_fn_impl(fn, visiting);
    }

    Value call_sync(const Function& fn, std::vector<Value> args, Position pos) {
        const Depth depth(depth_, fn, pos, cleanup_calls_ ? call_limit + cleanup_call_reserve : call_limit);
        const std::size_t frame = owned_.size();
        Env env;
        const auto& parameters = analysis_.signatures.at(&fn).params;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            if (!is_live_handle_borrow(fn.params[i].type.name) && !parameters[i].shared_structure)
                adopt(args[i]);
            env.locals.emplace(fn.params[i].name, std::move(args[i]));
        }
        return invoke_sync(fn, env, frame);
    }

    Value invoke_sync(const Function& fn, Env& env, std::size_t frame) {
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
                result = eval_block_sync(fn.body, body);
                const Type& result_type = analysis_.signatures.at(&fn).result;
                if (!result.object && is_unit_result(result_type))
                    result = make_variant(result_type.structure, 0, {});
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
                if (!clause.binding.empty()) predicate_scope.locals.emplace(clause.binding, result);
                if (!condition(clause.predicate, predicate_scope)) {
                    fail(clause.pos, "E_RUNTIME", "postcondition failed in `" + fn.name + "`");
                }
            }
            drain(frame + (result.object ? 1 : 0));
            return result;
        } catch (const coop::Cancelled&) {
            drain(frame);
            throw;
        } catch (const Diagnostic& d) {
            const Owned pending = std::exchange(returns_.back(), Owned{});
            unwind_scope(d, frame);
            if (pending.object) unwind_all({pending});
            throw;
        }
    }

    Value eval_block_sync(const std::vector<Statement>& statements, Env& env) {
        const std::size_t mark = owned_.size();
        try {
            Value result;
            for (const Statement& st : statements) {
                const std::size_t temps = owned_.size();
                switch (st.kind) {
                case Statement::Kind::LocalStructure:
                case Statement::Kind::LocalFunction:
                    break;
                case Statement::Kind::Let: {
                    Value v = eval_sync(st.values.front(), env);
                    bind(st, env, temps, std::move(v));
                    break;
                }
                case Statement::Kind::LetElse: {
                    Value subject = eval_sync(st.values.front(), env);
                    if (const Pattern* p = selected(st.patterns, subject)) {
                        drain(project(*p, subject, env, temps, false));
                    } else {
                        drain(temps);
                        eval_sync(st.values.at(1), env);
                        throw std::logic_error("checked let-else failure block returned");
                    }
                    break;
                }
                case Statement::Kind::Expression: {
                    eval_sync(st.values.front(), env);
                    drain(temps);
                    break;
                }
                case Statement::Kind::Return: {
                    Value value;
                    if (!st.values.empty()) value = eval_sync(st.values.front(), env);
                    return_value(std::move(value));
                }
                case Statement::Kind::Tail:
                    result = eval_sync(st.values.front(), env);
                    break;
                }
            }
            adopt_at(mark, result);
            drain(mark + (result.object ? 1 : 0));
            return result;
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

    Value borrow_sync(const Expr& e, Env& env) {
        const ExprInfo& meta = info(e);
        if (meta.variant || meta.constant || meta.explicit_nonfinite) return eval_sync(e, env);
        switch (e.kind) {
        case Expr::Kind::Name:
            if (const Local* local = env.find(e.text)) return local->value;
            fail(e.pos, "E_RUNTIME", "no value for checked binding `" + e.text + "`");
        case Expr::Kind::Field: {
            const Value receiver = borrow_sync(e.args[0], env);
            return receiver.object->slots.at(meta.field_index);
        }
        default:
            return eval_sync(e, env);
        }
    }

    Value eval_while_sync(const Expr& e, Env& env) {
        const std::size_t mark = owned_.size();
        const bool is_while_let = e.kind == Expr::Kind::WhileLet;
        for (;;) {
            try {
                Value subject = eval_sync(e.args.front(), env);
                if (is_while_let) {
                    Env local{&env, {}};
                    const Pattern* p = selected(e.arms.front().patterns, subject);
                    if (!p) { drain(mark); break; }
                    drain(project(*p, subject, local, mark, false));
                    eval_sync(e.args.back(), local);
                } else {
                    drain(mark);
                    if (!subject.boolean) break;
                    eval_sync(e.args.back(), env);
                }
            } catch (LoopJump jump) {
                drain(mark);
                if (jump == LoopJump::Break) break;
                continue;
            }
            drain(mark);
        }
        return Value{};
    }

    Value eval_for_sync(const Expr& e, Env& env) {
        const std::size_t base = owned_.size();
        const Expr& iterable = e.args.front();
        const Type& type = info(iterable).type;
        const bool shared = type.shared_structure;
        Value sequence = eval_sync(iterable, env);
        if (!shared) adopt_at(base, sequence);
        const std::size_t iteration = base + (sequence.object && !shared ? 1 : 0);
        drain(iteration);
        const auto& patterns = e.arms.front().patterns;
        const bool range = type.kind == Kind::Range;
        if (shared) sequence.object->retain_gap.finish(sequence.object->slots);
        const std::int64_t past = range ? sequence.range.past : shared ?
            static_cast<std::int64_t>(sequence.object->slots.size()) : type.length;
        // 단순 `for x in a..b` 루프는 반복마다 Env 해시맵을 재할당하지 않고 바인딩 슬롯을 재사용한다.
        const bool simple_range_binding = range && patterns.size() == 1 &&
            patterns.front().kind == Pattern::Kind::Binding && !patterns.front().contextual_none;
        if (simple_range_binding) {
            Env local{&env, {}};
            Local& iter_local = local.locals.emplace(patterns.front().path, Local(Value{}, iteration)).first->second;
            for (std::int64_t i = sequence.range.first; i < past; ++i) {
                iter_local.value.integer = static_cast<std::int32_t>(i);
                try {
                    eval_sync(e.args.back(), local);
                } catch (LoopJump jump) {
                    drain(iteration);
                    if (jump == LoopJump::Break) break;
                    continue;
                }
                drain(iteration);
            }
            drain(base);
            return Value{};
        }
        for (std::int64_t i = range ? sequence.range.first : 0; i < past; ++i) {
            Value item;
            if (range) {
                item.integer = static_cast<std::int32_t>(i);
            } else if (shared) {
                item = sequence.object->slots.at(static_cast<std::size_t>(i));
            } else if (sequence.object) {
                item = std::exchange(sequence.object->slots.at(static_cast<std::size_t>(i)), Value{});
                adopt(item);
            } else {
                item = sequence.items->at(sequence.items->size() == 1 ? 0 : static_cast<std::size_t>(i));
            }
            Env local{&env, {}};
            const Pattern* pattern = selected(patterns, item);
            if (!pattern) throw std::logic_error("checked for pattern did not match");
            drain(project(*pattern, item, local, iteration, shared));
            try {
                eval_sync(e.args.back(), local);
            } catch (LoopJump jump) {
                drain(iteration);
                if (jump == LoopJump::Break) break;
                continue;
            }
            drain(iteration);
        }
        drain(base);
        return Value{};
    }

    Value eval_match_sync(const Expr& e, Env& env) {
        const std::size_t head = owned_.size();
        Value subject = eval_sync(e.args.front(), env);
        const bool conditional = e.kind == Expr::Kind::IfLet;
        const bool shared = info(e.args.front()).type.shared_structure;
        for (const MatchArm& arm : e.arms) {
            const Pattern* p = selected(arm.patterns, subject);
            if (!p) continue;
            if (conditional && &arm == &e.arms.back()) drain(head);
            const auto pat_it = analysis_.patterns.find(p);
            const bool has_bindings = pat_it != analysis_.patterns.end() && !pat_it->second.bindings.empty();
            if (!arm.guard && !has_bindings) {
                Value result = eval_sync(e.args[arm.value], env);
                if (conditional) {
                    adopt_at(head, result);
                    drain(head + (result.object ? 1 : 0));
                }
                return result;
            }
            Env local{&env, {}};
            if (arm.guard) {
                project(*p, subject, local, owned_.size(), true);
                const Value guard = eval_sync(e.args[*arm.guard], local);
                if (!guard.boolean) continue;
            }
            const std::size_t mark = conditional ? head : owned_.size();
            project(*p, subject, local, owned_.size(), shared);
            Value result = eval_sync(e.args[arm.value], local);
            if (conditional || has_bindings) {
                adopt_at(mark, result);
                drain(mark + (result.object ? 1 : 0));
            }
            return result;
        }
        throw std::logic_error("checked exhaustive match has no matching arm");
    }

    Value eval_binary_sync(const Expr& e, Env& env, std::string_view op, Kind result) {
        const Type& operand_type = info(e.args[0]).type;
        if (is_option(operand_type)) {
            const Value left = borrow_sync(e.args[0], env);
            const Value right = borrow_sync(e.args[1], env);
            Value out;
            out.boolean = equal_options(operand_type, left, right) == (op == "==");
            return out;
        }
        const Value left = eval_sync(e.args[0], env);
        if (is_short_circuit(op)) {
            if ((op == "&&" && !left.boolean) || (op == "||" && left.boolean)) return left;
            return eval_sync(e.args[1], env);
        }
        const Value right = eval_sync(e.args[1], env);
        const Kind operand = scalar_storage_kind(operand_type);
        if (operand == Kind::Affine) {
            Value p;
            p.xyz = {-right.xyz[0], -right.xyz[1], right.xyz[2]};
            return p;
        }
        Value v;
        if (result == Kind::Bool) {
            v.boolean = compare_scalar(op, operand, left, right);
            return v;
        }
        if (result == Kind::Int32) {
            v.integer = eval_i32(op.front(), left.integer, right.integer, e.pos);
            return v;
        }
        if (result == Kind::Int64) {
            v.i64 = eval_i64(op.front(), left.i64, right.i64, e.pos);
            return v;
        }
        if (result == Kind::Float32) {
            if (op == "/" && right.number32 == 0.0f) fail(e.pos, "E_RUNTIME", "division by zero");
            v.number32 = finite(float32_arithmetic(op.front(), left.number32, right.number32), e.pos,
                                "the result of `" + std::string(op) + "`");
            return v;
        }
        if (op == "+") v.number = left.number + right.number;
        else if (op == "-") v.number = left.number - right.number;
        else if (op == "*") v.number = left.number * right.number;
        else {
            if (right.number == 0.0) fail(e.pos, "E_RUNTIME", "division by zero");
            v.number = left.number / right.number;
        }
        v.number = finite(v.number, e.pos, "the result of `" + std::string(op) + "`");
        return v;
    }

    Value eval_call_sync(const Expr& e, const ExprInfo& meta, Env& env) {
        if (meta.builtin == Builtin::CodeParse) {
            const Value input = eval_sync(e.args.front(), env);
            const std::int32_t system = e.text == "loinc::parse" ? 0 : e.text == "snomed::parse" ? 1 : 2;
            if (salus::native::is_valid_terminology_code(input.text, system)) {
                return make_variant(meta.type.structure, 0, {input});
            }
            return make_variant(meta.type.structure, 1,
                                {make_variant(parse_error_type().structure, 0, {})});
        }
        if (meta.builtin == Builtin::BoundedRangeFromStr) {
            const Value input = eval_sync(e.args.front(), env);
            const auto& range = *result_success_type(*meta.type.structure).structure->bounded_range;
            int scalar_kind = 3;
            switch (range.base.kind) {
            case Kind::UInt8: scalar_kind = 0; break;
            case Kind::UInt16: scalar_kind = 1; break;
            case Kind::UInt32: scalar_kind = 2; break;
            case Kind::Int32: scalar_kind = 3; break;
            case Kind::Int64: scalar_kind = 4; break;
            default: break;
            }
            const auto parsed = parse_decimal_scalar(input.text, scalar_kind);
            if (!parsed) {
                return make_variant(meta.type.structure, 1,
                                    {make_variant(parse_error_type().structure, 0, {})});
            }
            if (!std::get<RangeBounds<std::int64_t>>(range.bounds).contains(*parsed)) {
                return make_variant(meta.type.structure, 1,
                                    {make_variant(parse_error_type().structure, 1, {})});
            }
            Value scalar;
            switch (range.base.kind) {
            case Kind::UInt8: scalar.u8 = static_cast<std::uint8_t>(*parsed); break;
            case Kind::UInt16: scalar.u16 = static_cast<std::uint16_t>(*parsed); break;
            case Kind::UInt32: scalar.u32 = static_cast<std::uint32_t>(*parsed); break;
            case Kind::Int32: scalar.integer = static_cast<std::int32_t>(*parsed); break;
            case Kind::Int64: scalar.i64 = *parsed; break;
            default: break;
            }
            return make_variant(meta.type.structure, 0, {scalar});
        }
        if (meta.builtin == Builtin::None && meta.callee != nullptr && !meta.closure &&
            meta.default_arguments.empty() && !meta.arc_receiver && !meta.discarded_async_call) {
            std::vector<Value> args(e.args.size());
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                const Expr& arg = e.args[i];
                const Type& type = info(arg).type;
                if ((i == 0 && meta.callee->borrowed_receiver()) || (type.kind == Kind::Closure && type.shared_structure) ||
                    (i < meta.borrowed_args.size() && meta.borrowed_args[i])) {
                    args[meta.argument_slot(i)] = borrow_sync(arg, env);
                } else {
                    args[meta.argument_slot(i)] = eval_sync(arg, env);
                }
            }
            return call_sync(*meta.callee, std::move(args), e.pos);
        }
        return eval_call(e, meta, env).sync();
    }

    Value eval_sync(const Expr& e, Env& env) {
        const ExprInfo& meta = info(e);
        if (meta.variant) return eval(e, env).sync();
        if (meta.unit_result_argument) return eval_sync(e.args.front(), env);
        if (meta.i64_literal) { Value v; v.i64 = *meta.i64_literal; return v; }
        if (meta.f32_literal) { Value v; v.number32 = *meta.f32_literal; return v; }
        if (meta.unsigned_literal) return make_unsigned(*meta.unsigned_literal, scalar_storage_kind(meta.type));
        if (meta.i32_literal) { Value v; v.integer = *meta.i32_literal; return v; }
        if (meta.constant || meta.explicit_nonfinite) {
            Value v;
            if (const auto* number = std::get_if<double>(&meta.constant_scalar)) v.number = *number;
            else if (const auto* number = std::get_if<float>(&meta.constant_scalar)) v.number32 = *number;
            else if (const auto* boolean = std::get_if<bool>(&meta.constant_scalar)) v.boolean = *boolean;
            else v.text = std::get<std::string>(meta.constant_scalar);
            return v;
        }
        switch (e.kind) {
        case Expr::Kind::Unit:
            return Value{};
        case Expr::Kind::Boolean: {
            Value v;
            v.boolean = e.text == "true";
            return v;
        }
        case Expr::Kind::Number: {
            Value v;
            if (meta.type.kind == Kind::Float32) v.number32 = finite(meta.number32, e.pos, "the numeric literal");
            else v.number = finite(meta.number, e.pos, "the numeric literal");
            return v;
        }
        case Expr::Kind::String:
        case Expr::Kind::CodeLiteral: {
            Value v;
            v.text = e.kind == Expr::Kind::String ? e.text : e.args.front().text;
            return v;
        }
        case Expr::Kind::Name: {
            Value v = borrow_sync(e, env);
            if (!meta.type.shared_structure) adopt(v);
            return v;
        }
        case Expr::Kind::Field: {
            const Value receiver = borrow_sync(e.args[0], env);
            return take_field(receiver.object->slots.at(meta.field_index));
        }
        case Expr::Kind::If: {
            const Value test = eval_sync(e.args[0], env);
            if (test.boolean) return eval_sync(e.args[1], env);
            if (e.args.size() == 3) return eval_sync(e.args[2], env);
            return Value{};
        }
        case Expr::Kind::Match:
        case Expr::Kind::IfLet:
            return eval_match_sync(e, env);
        case Expr::Kind::While:
        case Expr::Kind::WhileLet:
            return eval_while_sync(e, env);
        case Expr::Kind::For:
            return eval_for_sync(e, env);
        case Expr::Kind::Range: {
            const Value first = eval_sync(e.args[0], env);
            const Value end = eval_sync(e.args[1], env);
            Value result;
            result.range = I32Range::bounded(first.integer, end.integer, is_inclusive_range(e.text));
            return result;
        }
        case Expr::Kind::Break:
            if (!e.args.empty()) {
                Value value = eval_sync(e.args.front(), env);
                if (value.object) break_owner_ = Owned{value.object, claim(*value.object)};
                break_value_ = std::move(value);
            }
            throw LoopJump::Break;
        case Expr::Kind::Continue:
            throw LoopJump::Continue;
        case Expr::Kind::Return: {
            Value value;
            if (!e.args.empty()) value = eval_sync(e.args.front(), env);
            return_value(std::move(value));
        }
        case Expr::Kind::Block: {
            bool needs_scope = false;
            for (const Statement& st : e.body) {
                if (st.kind == Statement::Kind::Let || st.kind == Statement::Kind::LetElse) {
                    needs_scope = true;
                    break;
                }
            }
            if (!needs_scope) return eval_block_sync(e.body, env);
            Env local{&env, {}};
            return eval_block_sync(e.body, local);
        }
        case Expr::Kind::Unary: {
            if (e.text == "&") {
                if (meta.type.kind == Kind::Text) return eval_sync(e.args.front(), env);
                if (meta.type.shared_structure) return borrow_sync(e.args.front(), env);
                Value reference;
                auto& owner = env.find(e.args.front().text)->value;
                reference.cell_ref = owner.cell_ref ? owner.cell_ref : &owner.integer;
                return reference;
            }
            Value v = eval_sync(e.args[0], env);
            if (e.text == "*") return v;
            if (e.text == "!") v.boolean = !v.boolean;
            else if (e.text == "-") {
                if (meta.type.kind == Kind::Int32) v.integer = eval_i32('-', 0, v.integer, e.pos);
                else if (meta.type.kind == Kind::Int64) v.i64 = eval_i64('-', 0, v.i64, e.pos);
                else if (meta.type.kind == Kind::Float32) v.number32 = -v.number32;
                else v.number = -v.number;
            }
            return v;
        }
        case Expr::Kind::Binary:
            return eval_binary_sync(e, env, e.text, meta.type.kind);
        case Expr::Kind::Assign: {
            const Expr& target = e.args.front();
            Value next;
            if (e.text == "=") next = eval_sync(e.args[1], env);
            else next = eval_binary_sync(e, env, std::string_view(e.text).substr(0, 1), info(target).type.kind);
            if (target.kind == Expr::Kind::Field) {
                const Value receiver = borrow_sync(target.args.front(), env);
                auto& parent = *receiver.object;
                if (next.object) next.object->owner = parent.children;
                const Value old = std::exchange(parent.slots.at(info(target).field_index), std::move(next));
                if (old.object) release(Owned{old.object, parent.children});
                return Value{};
            }
            if (target.kind == Expr::Kind::Index) {
                const Value receiver = borrow_sync(target.args.front(), env);
                const Value index = eval_sync(target.args[1], env);
                auto& parent = *receiver.object;
                parent.retain_gap.finish(parent.slots);
                if (index.integer < 0 || static_cast<std::size_t>(index.integer) >= parent.slots.size())
                    fail(target.pos, "E_RUNTIME", "Vec index out of bounds");
                if (next.object) next.object->owner = parent.children;
                const Value old = std::exchange(parent.slots[static_cast<std::size_t>(index.integer)], std::move(next));
                if (old.object) release(Owned{old.object, parent.children});
                return Value{};
            }
            Local& local = *env.find(target.text);
            if (next.object) {
                release(std::exchange(owned_.at(local.owner_slot), Owned{}));
                owned_.at(local.owner_slot) = Owned{next.object, claim(*next.object)};
            }
            local.value = std::move(next);
            return Value{};
        }
        case Expr::Kind::Cast: {
            Value v = eval_sync(e.args[0], env);
            const Kind source = info(e.args[0]).type.kind;
            if (source == Kind::Float32) {
                if (meta.type.kind == Kind::Number) v.number = v.number32;
                return v;
            }
            if (meta.i32_scale != 1) {
                v.integer = eval_i32_scale(v.integer, meta.i32_scale, e.pos);
                return v;
            }
            if (meta.type.kind == Kind::Int64) {
                v.i64 = eval_i64_scale(to_i64(v, source), meta.i64_scale, e.pos);
                return v;
            }
            if (is_unsigned_integer(source)) {
                const auto value = unsigned_value(v, source);
                if (is_unsigned_integer(meta.type.kind)) return make_unsigned(value, meta.type.kind);
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(value);
                if (meta.type.kind == Kind::Number) v.number = value;
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(value);
                return v;
            }
            if (source == Kind::Int32) {
                if (meta.type.kind == Kind::Number) v.number = static_cast<double>(v.integer);
                return v;
            }
            if (meta.type.kind == Kind::Number) {
                v.number = finite(convert_unit_value(v.number, meta.number, meta.offset), e.pos,
                                  "the unit conversion result");
            }
            return v;
        }
        case Expr::Kind::Call:
            return eval_call_sync(e, meta, env);
        default:
            return eval(e, env).sync();
        }
    }

    const Analysis& analysis_;
    std::istream& in_;
    std::ostream& out_;
    std::ostream& audit_;
    coop::Scheduler& scheduler_;
    bool mask_output_;
    std::uint64_t next_token_ = 1;
    int depth_ = 0;
    std::vector<Owned> owned_;   // 모든 활성 영역의 소유권 등록이며, 오래된 것부터 나열한다.
    std::vector<Owned> returns_; // 활성 호출마다: 반환 중인 소유 값이다.
    Value break_value_{};        // 가장 가까운 `loop`로 전파 중인 break 값이다.
    Owned break_owner_{};        // 그 값의 소유 부분이다. 빠져나가는 블록의 정리에서 제외된다.
    int unwinding_ = 0;         // 패닉이 되감기는 동안 0이 아니다.
    int cleanup_calls_ = 0;      // 현재 호출 스택에 있는 소멸자이다.
    std::unordered_map<const Function*, bool> sync_fn_cache_;
};

// 모듈 표현식 메타데이터는 모듈만큼 오래 유지된다. 콘솔 셀의
// 트리는 부분 타입 검사 후를 포함해 submit이 반환될 때까지만 유지된다.
struct CellMetadata {
    Analysis& analysis;
    const Statement& cell;
    const CellBindings& bindings;
    std::size_t module_markers;

    void erase(const Pattern& pattern) {
        analysis.patterns.erase(&pattern);
        for (const PatternField& field : pattern.fields) erase(field.pattern);
    }
    void erase(const Expr& e) {
        analysis.exprs.erase(&e);
        for (const MatchArm& arm : e.arms)
            for (const Pattern& pattern : arm.patterns) erase(pattern);
        for (const Expr& arg : e.args) erase(arg);
        for (const Statement& st : e.body) erase(st);
    }
    void erase(const Statement& st) {
        analysis.locals.erase(&st);
        for (const Pattern& pattern : st.patterns) erase(pattern);
        for (const Expr& value : st.values) erase(value);
    }
    static bool keeps_marker(const Type& type, const StructInfo* marker) {
        const Type& leaf = leaf_type(type);
        if (marker->coordinate_marker && (leaf.frame.marker == marker->coordinate_marker ||
                                          leaf.target.marker == marker->coordinate_marker))
            return true;
        if (leaf.structure == marker) return true;
        if (leaf.kind != Kind::Struct) return false;
        if (leaf.structure->type_argument) return keeps_marker(*leaf.structure->type_argument, marker);
        if (leaf.structure->vector_element) return keeps_marker(*leaf.structure->vector_element, marker);
        if (leaf.structure->tuple)
            return std::ranges::any_of(leaf.structure->fields, [&](const Type& field) { return keeps_marker(field, marker); });
        if (leaf.structure->arc) return keeps_marker(leaf.structure->fields.front(), marker);
        if (is_option(leaf)) return keeps_marker(option_payload(*leaf.structure), marker);
        if (!is_checked_result(leaf)) return false;
        return keeps_marker(result_success_type(*leaf.structure), marker) ||
               keeps_marker(result_error_type(*leaf.structure), marker);
    }
    ~CellMetadata() {
        erase(cell);
        auto& markers = analysis.local_structures;
        std::unordered_set<const StructInfo*> unused;
        for (auto marker = markers.begin() + module_markers; marker != markers.end(); ++marker) {
            const auto* info = &(*marker)->info;
            const bool bound = std::ranges::any_of(bindings.types.locals, [&](const auto& binding) {
                return keeps_marker(binding.second, info);
            });
            if (!bound) unused.insert(info);
        }
        // 중첩 Result가 다른 Result를 가리킬 수 있어 삭제 대상을 먼저 모두 모은다.
        std::unordered_set<const StructInfo*> expired;
        auto collect_expired = [&](const auto& table) {
            for (const auto& entry : table) {
                const StructInfo& info = entry.second.info;
                if (std::ranges::any_of(unused, [&](const StructInfo* marker) {
                        return keeps_marker(struct_type(info), marker);
                    }))
                    expired.insert(&info);
            }
        };
        collect_expired(analysis.explicit_results);
        collect_expired(analysis.options);
        collect_expired(analysis.arcs);
        collect_expired(analysis.tuples);
        collect_expired(analysis.vectors);
        for (const auto& [_, instances] : analysis.structure_instances)
            for (const auto& entry : instances) {
                const StructInfo& info = entry.second;
                if (std::ranges::any_of(unused, [&](const StructInfo* marker) {
                        return keeps_marker(struct_type(info), marker);
                    }))
                    expired.insert(&info);
            }
        const auto is_expired = [&](const auto& entry) { return expired.contains(&entry.second.info); };
        std::erase_if(analysis.explicit_results, is_expired);
        std::erase_if(analysis.options, is_expired);
        std::erase_if(analysis.arcs, is_expired);
        std::erase_if(analysis.tuples, is_expired);
        std::erase_if(analysis.vectors, is_expired);
        for (auto& [_, instances] : analysis.structure_instances)
            std::erase_if(instances, [&](const auto& entry) { return expired.contains(&entry.second); });
        std::erase_if(markers, [&](const auto& marker) {
            return unused.contains(&marker->info);
        });
    }
};

} // namespace

// 생성 시 모듈을 Library 모드로 검사하고, 콘솔은 비동기 <repl> 함수로 등록한다.
struct ReplSession::Impl {
    Program module;
    detail::Analysis analysis;
    Function console;
    Checker checker;
    coop::Scheduler scheduler;
    std::ostream& audit;
    Interpreter interpreter;
    detail::CellBindings bindings;
    Interpreter::Env values;
    std::size_t module_markers = 0;

    Impl(Program program, std::istream& in, std::ostream& out, std::ostream& errors)
        : module(std::move(program)), checker(module, analysis), scheduler(RunOptions{}), audit(errors),
          interpreter(analysis, in, out, errors, scheduler, true) {
        checker.check_module(ModuleCheck::Library);
        module_markers = analysis.local_structures.size();
        console.name = "<repl>";
        console.is_async = true;
        analysis.signatures.emplace(&console, detail::Signature{{}, void_type()});
    }

    void clear_bindings() {
        values.locals.clear();
        bindings = {};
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
    CellMetadata metadata{s.analysis, cell, s.bindings, s.module_markers};
    auto types = s.bindings.types;
    const auto type = s.checker.check_cell(cell, types, s.console);
    auto moves = check_cell_moves(cell, s.bindings.moves, s.checker.move_queries());
    if (type_only) return type_text(type);

    std::string result;
    try {
        s.scheduler.run(s.interpreter.run_cell(cell, s.values, result), cell.pos, s.scheduler.now());
    } catch (const Diagnostic&) {
        // 이중 패닉은 루트가 재개되기 전에 모든 태스크를 멈출 수 있다. 그
        // 남은 등록은 언어의 정지 규칙에 따라 버려진다.
        s.interpreter.abandon_after_panic();
        s.clear_bindings();
        throw;
    }
    s.bindings.types = std::move(types);
    s.bindings.moves = std::move(moves);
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
    return detail::binding_ownership(impl_->bindings, name);
}

std::string detail::binding_ownership(const CellBindings& bindings, std::string_view name) {
    const std::string key(name);
    const auto* type = bindings.types.find(key);
    if (!type) fail({}, "E_NAME", "unknown binding");
    const auto& paths = bindings.moves.at(key);
    const char* status = paths.contains(std::vector<std::string>{}) ? "moved" :
                         !paths.empty() ? "partially moved" : is_owned(*type) ? "owned" : "copy";
    return key + " : " + type_text(*type) + " (" + status + ")";
}

void ReplSession::set_trace(bool enabled) {
    impl_->scheduler.set_trace(enabled ? &impl_->audit : nullptr);
}

void ReplSession::close() {
    Impl& s = *impl_;
    s.clear_bindings(); // 등록은 비워질 때까지 모든 살아 있는 소유 값을 유지한다.
    if (s.interpreter.has_registrations())
        s.scheduler.run(s.interpreter.close_cell_scope(), {}, s.scheduler.now());
}

// 시드 함수와, 그중 하나를 전이적으로 호출할 수 있는 모든 함수이다.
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

detail::BuiltinEnum::BuiltinEnum(std::string name, std::vector<std::pair<std::string, std::vector<Type>>> members,
                                 StructInfo::ResultKind result_kind) {
    decl.name = std::move(name);
    decl.exported = true;
    auto& variants = decl.variants.emplace();
    variants.reserve(members.size());
    for (auto& [member, fields] : members) {
        EnumVariant& variant = variants.emplace_back();
        variant.name.name = member;
        variant.form = fields.empty() ? VariantForm::Unit : VariantForm::Tuple;
        variant.fields.resize(fields.size());
        const auto tag = static_cast<std::int32_t>(info.variants.size());
        info.variant_indices.emplace(member, tag);
        VariantInfo& layout = info.variants.emplace_back();
        layout.decl = &variant;
        layout.tag = tag;
        layout.fields = std::move(fields);
        for (const auto& field : layout.fields)
            if (field.structure) info.depth = std::max(info.depth, field.structure->depth + 1);
    }
    info.decl = &decl;
    info.state = StructInfo::State::Ready;
    info.result_kind = result_kind;
}

detail::Type detail::checked_error_type() {
    const Type coordinate = simple_type(Kind::Int64);
    static const BuiltinEnum error("Error", {{"OutOfRange", {coordinate, coordinate, coordinate}}});
    return struct_type(error.info);
}

detail::Type detail::parse_error_type() {
    static const BuiltinEnum error("ParseError", {{"InvalidScalar", {}}, {"OutOfRange", {}}});
    return struct_type(error.info);
}

detail::Type detail::checked_result_type(bool has_byte) {
    static const BuiltinEnum unit("Result<void>", {{"Ok", {}}, {"Err", {checked_error_type()}}}, StructInfo::ResultKind::Concrete);
    static const BuiltinEnum byte("Result<u8>", {{"Ok", {simple_type(Kind::UInt8)}}, {"Err", {checked_error_type()}}},
                                  StructInfo::ResultKind::Concrete);
    return struct_type(has_byte ? byte.info : unit.info);
}

bool detail::is_checked_result(const Type& type) {
    return type.kind == Kind::Struct && type.structure->result_kind != StructInfo::ResultKind::None;
}

bool detail::is_option(const Type& type) {
    return type.kind == Kind::Struct && type.structure->optional;
}

const detail::Type& detail::option_payload(const StructInfo& option) {
    return option.variants.front().fields.front();
}

bool detail::is_unit_result(const Type& type) {
    return is_checked_result(type) && type.structure->result_kind == StructInfo::ResultKind::Concrete &&
        type.structure->variants.front().fields.empty();
}

bool detail::is_main_result(const Type& type) {
    return type.kind == Kind::Struct && type.structure == checked_result_type(false).structure;
}

const detail::Type& detail::result_success_type(const StructInfo& result) {
    static const Type unit;
    const auto& fields = result.variants.front().fields;
    return fields.empty() ? unit : fields.front();
}

const detail::Type& detail::result_error_type(const StructInfo& result) {
    return result.variants.at(1).fields.front();
}

std::size_t detail::GenericEnumHash::operator()(const GenericEnumKey& key) const {
    std::size_t hash = std::hash<std::string>{}(key.payload_type);
    for (const void* identity : std::array<const void*, 4>{key.payload_nominal, key.payload_frame,
                                                            key.payload_target, key.error_nominal})
        hash = hash * 31 + std::hash<const void*>{}(identity);
    return hash;
}

std::size_t detail::TupleHash::operator()(const std::vector<GenericEnumKey>& key) const {
    std::size_t hash = key.size();
    for (const auto& field : key) hash = hash * 31 + GenericEnumHash{}(field);
    return hash;
}

detail::Analysis detail::analyze(const Program& program, bool require_main, Callers* callers, Effects* effects,
                                 const MarkerIdentities* markers) {
    Analysis analysis;
    Checker(program, analysis, markers).check_module(require_main ? ModuleCheck::Program : ModuleCheck::Library,
                                                     callers, nullptr, 1, effects);
    return analysis;
}

detail::Analysis detail::analyze_repl_cell(const Program& program, const Effects& effects, const Function& cell,
                                          CellBindings& staged, FunctionSet* required_pure, const MarkerIdentities* markers,
                                          const Analysis* compiled_cell) {
    Analysis analysis;
    Checker checker(program, analysis, markers, compiled_cell);
    checker.prepare_cell_signatures();
    auto& signature = analysis.signatures.emplace(&cell, Signature{{}, void_type()}).first->second;
    for (const auto& param : cell.params) signature.params.push_back(staged.types.locals.at(param.name));
    const auto& statement = cell.body.front();
    const Type result = checker.check_cell(statement, staged.types, cell, &effects);
    if (statement.kind != Statement::Kind::Let) signature.result = result;
    staged.moves = check_cell_moves(statement, staged.moves, checker.move_queries());
    if (required_pure) *required_pure = checker.required_pure(effects);
    return analysis;
}

std::vector<const Expr*> detail::cell_expressions(const Statement& cell, const Analysis& analysis) {
    std::vector<const Expr*> pending, result;
    std::unordered_set<const Expr*> visited;
    for (const Expr& value : cell.values) pending.push_back(&value);
    while (!pending.empty()) {
        const Expr* e = pending.back();
        pending.pop_back();
        if (!visited.insert(e).second) continue;
        if (const auto checked = analysis.exprs.find(e); checked != analysis.exprs.end()) {
            result.push_back(e);
            for (const auto& argument : checked->second.default_arguments)
                pending.push_back(&argument.second->default_expression());
        }
        for (const Expr& child : e->args) pending.push_back(&child);
        for (const Statement& st : e->body)
            for (const Expr& value : st.values) pending.push_back(&value);
    }
    return result;
}

void detail::collect_diagnostics(const Program& program, bool require_main, std::size_t limit,
                                 std::vector<Diagnostic>& diagnostics, bool doc_omissions) {
    Analysis analysis;
    try {
        const auto mode = doc_omissions ? ModuleCheck::DocLibrary :
            require_main ? ModuleCheck::Program : ModuleCheck::Library;
        Checker(program, analysis).check_module(mode, nullptr, &diagnostics, limit);
    } catch (const Diagnostic& diagnostic) {
        // 선언 또는 모듈 전체의 효과 검사는 본문별로 복구할 수 없다.
        diagnostics.push_back(diagnostic);
    }
}

bool detail::analyze_document(const Program& program, Analysis& analysis) {
    try { Checker(program, analysis).check_module(ModuleCheck::Editor); }
    catch (const Diagnostic&) { return false; } // 잘못된 선언도 여전히 구문상의 위치를 가진다.
    return true;
}

std::string detail::type_spelling(const Type& type) {
    return type_text(type);
}

std::string detail::type_identity(const Type& type) {
    if (type.kind == Kind::Closure) {
        const auto& fn = type.closure->body;
        return std::to_string(fn.pos.file) + ":" + fn.name;
    }
    if (is_option(type)) return "Option<" + type_identity(option_payload(*type.structure)) + ">";
    if (is_checked_result(type)) {
        return "Result<" + type_identity(result_success_type(*type.structure)) + "," +
               type_identity(result_error_type(*type.structure)) + ">";
    }
    if (type.kind == Kind::Array)
        return "[" + type_identity(*type.element) + ";" + std::to_string(type.length) + "]";
    if (type.kind == Kind::RangeValue) {
        const Structure& decl = *type.structure->decl;
        return "range:" + scoped_name(decl.pos.file, decl.name) + "@" + position_text(decl.pos);
    }
    if (type.kind == Kind::Struct) {
        const StructInfo& structure = *type.structure;
        if (&structure == checked_error_type().structure) return "builtin:Error";
        if (&structure == parse_error_type().structure) return "builtin:ParseError";
        if (structure.owned_future) {
            const auto& closure = *structure.owned_future;
            std::string identity = "future:" + scoped_name(structure.decl->pos.file, structure.decl->name) + "(";
            for (std::size_t i = 0; i < structure.fields.size(); ++i)
                identity += closure.captures[i].name + ":" + type_identity(structure.fields[i]) + ",";
            return identity + ")->" + type_identity(closure.future_result);
        }
        if (structure.tuple) {
            std::string identity = "(";
            for (const auto& field : structure.fields) identity += type_identity(field) + ",";
            return identity + ")";
        }
        if (structure.vector_element) return "Vec<" + type_identity(*structure.vector_element) + ">";
        if (structure.arc) return "Arc<" + type_identity(structure.fields.front()) + ">";
        if (structure.coordinate_marker) return "struct:" + structure.coordinate_marker->qualified_name;
        const auto nominal = "nominal:" + scoped_name(structure.decl->pos.file, structure.decl->name);
        return structure.type_argument ? nominal + "<" + type_identity(*structure.type_argument) + ">" : nominal;
    }
    if (type.kind == Kind::Point && type.frame.marker)
        return "Point3<" + type.frame.marker->qualified_name + ">";
    if (type.owned_text) return "String";
    return type_text(type);
}

void check(const Program& program, bool require_main) {
    detail::analyze(program, require_main);
}

// 완전한 정적 검사를 스스로 수행하므로 호출자는 먼저 check()를 호출하면 안 된다.
// 잘못된 프로그램은 어떤 출력도 만들기 전에 거부된다.
void execute(const Program& checked_program, std::ostream& out, std::ostream& audit,
             RunOptions options) {
    detail::execute_checked(detail::analyze(checked_program), out, audit, options);
}

EntryOutcome detail::execute_checked(const Analysis& analysis, std::ostream& out, std::ostream& audit,
                                     const RunOptions& options) {
    if (analysis.live_io && (options.tape || options.choices))
        fail(analysis.main->pos, "E_RUNTIME", "binary I/O is unavailable in recording, replay or schedule exploration");
    coop::Scheduler scheduler(options);
    const Function& main = *analysis.main;
    auto& in = options.input ? *options.input : std::cin;
    const int result = scheduler.run(Interpreter::task(analysis, in, out, audit, scheduler, main, {}, main.pos), main.pos);
    const auto& type = analysis.signatures.at(&main).result;
    const EntryOutcome outcome{is_main_result(type) ? EntryKind::Checked :
        type.kind == Kind::Int32 ? EntryKind::I32 : EntryKind::Unit, result};
    if (options.result_trace || outcome.status()) out.flush();
    report_entry_outcome(outcome, audit, options.result_trace);
    return outcome;
}

void execute(const Program& checked_program, std::ostream& out, std::ostream& audit) {
    execute(checked_program, out, audit, RunOptions{});
}

void execute(const Program& checked_program, std::ostream& out) {
    execute(checked_program, out, std::cerr);
}

} // namespace salus
