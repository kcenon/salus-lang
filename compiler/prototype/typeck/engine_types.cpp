#include "engine_internal.hpp"
#include "float_bounds.hpp"
#include "modules.hpp"
#include "spatial.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <utility>

namespace salus::engine_detail {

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
    if (spelling.empty() || spelling.front() == '(' || spelling.front() == '[' ||
        spelling.front() == '*' || spelling.front() == '&') {
        return false;
    }
    const auto open = spelling.find('<');
    if (open == std::string::npos) {
        return false;
    }
    for (std::size_t i = 0; i < open; ++i) {
        if (spelling[i] == '(' || spelling[i] == '[') {
            return false;
        }
    }
    int angle_depth = 0;
    int paren_depth = 0;
    int bracket_depth = 0;
    std::size_t close = std::string::npos;
    for (std::size_t i = open; i < spelling.size(); ++i) {
        const char ch = spelling[i];
        if (ch == '(') {
            ++paren_depth;
        } else if (ch == ')') {
            if (--paren_depth < 0) return false;
        } else if (ch == '[') {
            ++bracket_depth;
        } else if (ch == ']') {
            if (--bracket_depth < 0) return false;
        } else if (paren_depth == 0 && bracket_depth == 0) {
            if (ch == '<') {
                ++angle_depth;
            } else if (ch == '>') {
                if (--angle_depth == 0) {
                    close = i;
                    break;
                }
            }
        }
    }
    if (close == std::string::npos || paren_depth != 0 || bracket_depth != 0) {
        return false;
    }
    base = spelling.substr(0, open);
    if (base.size() >= 2 && base.compare(base.size() - 2, 2, "::") == 0) {
        base.erase(base.size() - 2);
    }
    params.clear();
    const std::string_view inside = std::string_view(spelling).substr(open + 1, close - open - 1);
    const auto trim_ws = [](std::string_view sv) {
        while (!sv.empty() && is_space(sv.front())) sv.remove_prefix(1);
        while (!sv.empty() && is_space(sv.back())) sv.remove_suffix(1);
        return std::string(sv);
    };
    int a_depth = 0;
    int p_depth = 0;
    int b_depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < inside.size(); ++i) {
        const char ch = inside[i];
        if (ch == '<') ++a_depth;
        else if (ch == '>' && a_depth > 0) --a_depth;
        else if (ch == '(') ++p_depth;
        else if (ch == ')' && p_depth > 0) --p_depth;
        else if (ch == '[') ++b_depth;
        else if (ch == ']' && b_depth > 0) --b_depth;
        else if (ch == ',' && a_depth == 0 && p_depth == 0 && b_depth == 0) {
            params.push_back(trim_ws(inside.substr(start, i - start)));
            start = i + 1;
        }
    }
    params.push_back(trim_ws(inside.substr(start)));
    rest = spelling.substr(close + 1);
    return true;
}

// ---------------------------------------------------------------------------
// 타입
// ---------------------------------------------------------------------------

Type struct_type(const StructInfo& structure) {
    if (structure.aliased_type) return *structure.aliased_type;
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

bool is_mutex(const Type& type) {
    return type.kind == Kind::Struct && type.structure->sync_kind == StructInfo::SyncKind::Mutex;
}

bool is_rwlock(const Type& type) {
    return type.kind == Kind::Struct && type.structure->sync_kind == StructInfo::SyncKind::RwLock;
}

bool is_sync_guard(const Type& type) {
    if (type.kind != Kind::Struct) return false;
    const auto kind = type.structure->sync_kind;
    return kind == StructInfo::SyncKind::MutexGuard ||
           kind == StructInfo::SyncKind::RwLockReadGuard ||
           kind == StructInfo::SyncKind::RwLockWriteGuard;
}

const Type& sync_payload(const Type& type) {
    return *type.structure->sync_payload;
}

Type channel_type(Type element) {
    Type t = simple_type(Kind::Channel);
    if (element.kind != Kind::Int32 || element.quantity || !element.unit.symbols.empty())
        t.element = std::make_shared<const Type>(std::move(element));
    return t;
}

Type channel_element(const Type& channel) {
    return channel.element ? *channel.element : simple_type(Kind::Int32);
}

Type cell_type(Type element) {
    Type t = simple_type(Kind::Cell);
    if (element.kind != Kind::Int32 || element.quantity || !element.unit.symbols.empty())
        t.element = std::make_shared<const Type>(std::move(element));
    return t;
}

Type cell_ref_type(Type element) {
    Type t = simple_type(Kind::CellRef);
    if (element.kind != Kind::Int32 || element.quantity || !element.unit.symbols.empty())
        t.element = std::make_shared<const Type>(std::move(element));
    return t;
}

Type cell_element(const Type& cell) {
    return cell.element ? *cell.element : simple_type(Kind::Int32);
}

bool is_storable_element(const Type& type) {
    const Type& leaf = leaf_type(type);
    if (leaf.kind == Kind::Void || leaf.kind == Kind::Never ||
        leaf.kind == Kind::TaskScope || leaf.kind == Kind::CellRef ||
        leaf.kind == Kind::Closure || leaf.kind == Kind::Slice || leaf.text_view ||
        leaf.shared_structure || leaf.exclusive_structure ||
        is_sync_guard(leaf)) {
        return false;
    }
    if (leaf.kind == Kind::Phi) return !leaf.element || is_storable_element(*leaf.element);
    return true;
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
    return leaf.owned_text || leaf.kind == Kind::Phi || leaf.kind == Kind::PatientId ||
        leaf.kind == Kind::Struct || leaf.kind == Kind::Cell || leaf.kind == Kind::Closure ||
        is_live_handle(leaf.kind);
}

Type raw_ptr_type(Type pointee, bool is_mut) {
    Type t;
    t.kind = Kind::RawPtr;
    t.mutable_ptr = is_mut;
    t.element = std::make_shared<const Type>(std::move(pointee));
    return t;
}

Type slice_type(Type element, bool is_mut) {
    Type t;
    t.kind = Kind::Slice;
    t.mutable_slice = is_mut;
    t.shared_structure = true;
    t.exclusive_structure = is_mut;
    t.element = std::make_shared<const Type>(std::move(element));
    return t;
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
    return kind == Kind::UInt8 || kind == Kind::UInt16 || kind == Kind::UInt32 || kind == Kind::UInt64 ||
        kind == Kind::USize;
}

bool is_signed_integer(Kind kind) {
    return kind == Kind::Int8 || kind == Kind::Int16 || kind == Kind::Int32 || kind == Kind::Int64;
}

bool ordered_scalar(Kind kind) {
    return is_signed_integer(kind) || kind == Kind::Number || kind == Kind::Float32 ||
        is_unsigned_integer(kind) || kind == Kind::Char;
}

bool equatable(const Type& type) {
    if (is_option(type)) return equatable(option_payload(*type.structure));
    if (is_checked_result(type)) {
        const Type& ok = result_success_type(*type.structure);
        const Type& err = result_error_type(*type.structure);
        return (ok.kind == Kind::Void || equatable(ok)) && equatable(err);
    }
    if (is_unit_enum(type)) return true;
    return ordered_scalar(type.kind) || type.kind == Kind::Bool ||
        type.kind == Kind::Text || is_terminology_code(type.kind) || type.kind == Kind::JobPriority ||
        type.kind == Kind::RoundingMode || type.kind == Kind::RangeValue || type.kind == Kind::RawPtr;
}

bool widens_to_i64(Kind kind) {
    return kind == Kind::Int8 || kind == Kind::Int16 || kind == Kind::Int32 || kind == Kind::Int64 ||
        kind == Kind::UInt8 || kind == Kind::UInt16 || kind == Kind::UInt32;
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
    return t.kind == Kind::Array || t.kind == Kind::Int8 || t.kind == Kind::Int16 ||
        t.kind == Kind::Int64 || t.kind == Kind::Float32 ||
        is_unsigned_integer(t.kind) || is_i32_quantity(t) ||
        (t.kind == Kind::Text && t.owned_text) || is_checked_result(t) || is_option(t) || is_arc(t) ||
        t.kind == Kind::Channel || t.kind == Kind::Cell || is_mutex(t) || is_rwlock(t) ||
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
    case Kind::Phi: {
        const Type ia = phi_inner(a);
        const Type ib = phi_inner(b);
        return same_type(ia, ib) && leaf_type(ia).quantity == leaf_type(ib).quantity &&
            leaf_type(ia).owned_text == leaf_type(ib).owned_text;
    }
    case Kind::Channel: {
        const Type ea = channel_element(a);
        const Type eb = channel_element(b);
        return same_type(ea, eb) && leaf_type(ea).quantity == leaf_type(eb).quantity &&
            leaf_type(ea).owned_text == leaf_type(eb).owned_text;
    }
    case Kind::Cell:
    case Kind::CellRef: {
        const Type ea = cell_element(a);
        const Type eb = cell_element(b);
        return same_type(ea, eb) && leaf_type(ea).quantity == leaf_type(eb).quantity &&
            leaf_type(ea).owned_text == leaf_type(eb).owned_text;
    }
    case Kind::RawPtr:
        return a.mutable_ptr == b.mutable_ptr && a.element && b.element && same_type(*a.element, *b.element);
    case Kind::Slice:
        return a.mutable_slice == b.mutable_slice && a.element && b.element &&
            same_type(*a.element, *b.element) &&
            leaf_type(*a.element).quantity == leaf_type(*b.element).quantity &&
            leaf_type(*a.element).owned_text == leaf_type(*b.element).owned_text &&
            leaf_type(*a.element).text_view == leaf_type(*b.element).text_view;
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
    if (a.kind == Kind::Slice) {
        if (a.mutable_slice != b.mutable_slice) {
            a.mutable_slice = false;
            a.exclusive_structure = false;
        }
        if (a.element && b.element && a.element != b.element) {
            a.element = std::make_shared<const Type>(join_types(*a.element, *b.element));
        }
    }
    return a;
}

bool is_protected(const Type& t) {
    const Type& leaf = leaf_type(t);
    if ((leaf.kind == Kind::RawPtr || leaf.kind == Kind::Slice) && leaf.element) return is_protected(*leaf.element);
    if ((leaf.kind == Kind::Cell || leaf.kind == Kind::CellRef || leaf.kind == Kind::Channel) && leaf.element)
        return is_protected(*leaf.element);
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
    case Kind::Int8: return "i8";
    case Kind::Int16: return "i16";
    case Kind::UInt8: return "u8";
    case Kind::UInt16: return "u16";
    case Kind::UInt32: return "u32";
    case Kind::UInt64: return "u64";
    case Kind::USize: return "usize";
    case Kind::Char: return "char";
    case Kind::Cell: return "Cell<" + payload_spelling(cell_element(t)) + ">";
    case Kind::CellRef: return "&Cell<" + payload_spelling(cell_element(t)) + ">";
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
    case Kind::RoundingMode:
        return "RoundingMode";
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
        return (t.shared_structure ? "&Phi<" : "Phi<") +
               (t.element ? payload_spelling(*t.element) : std::string("str")) + ">";
    case Kind::RawPtr:
        return std::string(t.mutable_ptr ? "*mut " : "*const ") +
            (t.element ? type_text(*t.element) : std::string("void"));
    case Kind::PatientId:
        return t.shared_structure ? "&PatientId" : "PatientId";
    case Kind::Array:
        return "[" + type_text(*t.element) + "; " + std::to_string(t.length) + "]";
    case Kind::Slice:
        return std::string(t.mutable_slice ? "&mut [" : "&[") + type_text(*t.element) + "]";
    case Kind::Struct: {
        const std::string prefix = t.exclusive_structure ? "&mut " : t.shared_structure ? "&" : "";
        if (t.structure->coordinate_marker && t.structure->coordinate_marker->local)
            return prefix + t.structure->coordinate_marker->qualified_name;
        // 가져온 모듈의 타입은 정의 모듈의 전체 이름을 붙인다. 이름이 같은 다른 선언과 진단에서 구별된다.
        const auto& structure = *t.structure;
        std::string spelling = prefix + (structure.module.empty() ? structure.decl->name
                                       : structure.module + "::" + structure.decl->name);
        if (structure.type_argument) {
            spelling += "<";
            const auto args = structure.all_type_arguments();
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (i) spelling += ", ";
                spelling += payload_spelling(args[i]);
            }
            spelling += ">";
        }
        return spelling;
    }
    case Kind::Channel:
        return "Channel<" + payload_spelling(channel_element(t)) + ">";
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
Frame parse_frame(const std::string& name, Position pos, const NamedType& named) {
    if (const auto* declaration = named(name, pos, TypeLookup::CoordinateFrame)) {
        if (declaration->aliased_type) {
            const Type& target = *declaration->aliased_type;
            if (target.kind != Kind::Struct || !target.structure) {
                fail(pos, "E_TYPE", "`" + name + "` is not a coordinate marker; declare it as `struct " +
                     declaration->decl->name + ";`");
            }
            declaration = target.structure;
        }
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
                const MethodTypeBinding* binding, int rank) {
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
        if (leaf_type(element).kind == Kind::Slice) {
            fail(pos, "E_TYPE", "an array cannot store slice references `" + type_text(element) + "`");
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
        const bool is_mut = raw.starts_with("*mut ");
        const std::size_t prefix = is_mut ? 5 : 7;
        Type pointee = parse_type(raw.substr(prefix), pos, named, binding, rank);
        if (leaf_type(pointee).kind == Kind::Slice) {
            fail(pos, "E_TYPE", "a raw pointer cannot point to a slice type `" + type_text(pointee) + "`");
        }
        if (is_protected(pointee)) {
            fail(pos, "E_PHI", "protected type `" + type_text(pointee) + "` cannot be used behind a raw pointer");
        }
        return raw_ptr_type(std::move(pointee), is_mut);
    }

    if (is_slice_type(raw)) {
        const bool is_mut = is_mutable_slice_type(raw);
        const std::size_t prefix = is_mut ? 6 : 2;
        Type element = parse_type(raw.substr(prefix, raw.size() - prefix - 1), pos, named, binding, rank);
        if (!is_storable_element(element)) {
            fail(pos, "E_TYPE", "unsupported slice element type `" + type_text(element) + "`");
        }
        return slice_type(std::move(element), is_mut);
    }
    if (is_shared_cell_reference(raw))
        fail(pos, "E_TYPE", "&Cell<i32> is only allowed as a local let binding or synchronous parameter");
    if (is_live_handle_borrow(raw))
        fail(pos, "E_TYPE", "a resource borrow is only allowed as a synchronous parameter");
    if (is_shared_structure_parameter(raw))
        fail(pos, "E_TYPE", "a shared structure reference is only allowed as a function or method parameter");
    const std::string s = compact(raw);
    if (binding) {
        if (const Type* bound = binding->find(s)) return *bound;
    }
    const std::string name = raw.find('<') != raw.npos || raw.starts_with('(') ? std::string(raw) : s;
    if (const StructInfo* info = named(name, pos, TypeLookup::Ordinary)) {
        if (info->decl->type_parameter && !info->type_argument) {
            const std::size_t need = info->decl->all_type_parameters().size();
            fail(pos, "E_TYPE",
                 "generic struct `" + name + "` requires " +
                     (need == 1 ? std::string("one type argument")
                                : std::to_string(need) + " type arguments"));
        }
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
    if (s == "i8") return simple_type(Kind::Int8);
    if (s == "i16") return simple_type(Kind::Int16);
    if (s == "u8") return simple_type(Kind::UInt8);
    if (s == "u16") return simple_type(Kind::UInt16);
    if (s == "u32") return simple_type(Kind::UInt32);
    if (s == "u64") return simple_type(Kind::UInt64);
    if (s == "usize") return simple_type(Kind::USize);
    if (s == "char") return simple_type(Kind::Char);
    if (s.starts_with("Cell<") && s.ends_with('>')) {
        const auto open = raw.find('<');
        const auto close = raw.rfind('>');
        if (open == raw.npos || close == raw.npos || close <= open)
            fail(pos, "E_TYPE", "`Cell` needs its element type; write Cell<i32>");
        Type element = parse_type(raw.substr(open + 1, close - open - 1), pos, named, binding, rank);
        if (!is_storable_element(element))
            fail(pos, "E_TYPE", "unsupported cell type `" + s + "`; Cell requires a storable value type");
        return cell_type(std::move(element));
    }
    if (s == "Cell" || s.starts_with("Cell<")) {
        fail(pos, "E_TYPE", "`Cell` needs its element type; write Cell<i32>");
    }
    if (const auto kind = live_handle_type(s)) return simple_type(*kind);
    if (s == "task::Priority") return simple_type(Kind::JobPriority);
    if (s == "RoundingMode") return simple_type(Kind::RoundingMode);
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
        const auto open = raw.find('<');
        const auto close = raw.rfind('>');
        if (open == raw.npos || close == raw.npos || close <= open)
            fail(pos, "E_TYPE", "`Channel` needs its element type; write Channel<i32>");
        Type element = parse_type(raw.substr(open + 1, close - open - 1), pos, named, binding, rank);
        if (!is_storable_element(element))
            fail(pos, "E_TYPE", "unsupported channel type `" + s + "`; Channel requires a storable value type");
        return channel_type(std::move(element));
    }
    if (s == "Channel" || s.starts_with("Channel<")) {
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
            if (params[0] == "str" || params[0] == "&str") {
                return simple_type(Kind::Phi);
            }
            Type inner = parse_type(params[0], pos, named, binding, rank);
            if (inner.kind == Kind::Void) fail(pos, "E_TYPE", "Phi<T> cannot wrap void");
            if (inner.kind == Kind::Phi) fail(pos, "E_TYPE", "nested Phi<Phi<...>> is not allowed");
            if (inner.kind == Kind::Slice || inner.shared_structure || inner.exclusive_structure) {
                fail(pos, "E_TYPE", "Phi<T> cannot wrap a borrowed or slice type");
            }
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
         "`; supported types are f64, f64[unit], i8, i16, i32, i32[unit], i64, u8, u16, u32, u64, usize, bool, char, str, &str, String, void, "
             "Point3<Frame>, Affine<From,To>, Phi<str>, PatientId, Channel<i32>, AtomicI32, arrays [T;N] and declared structs or enums");
}

// 진법 정수의 모든 자릿수를 한 번에 반올림한다. 2진수도 정확한 16진
// 철자로 옮긴 뒤 지수 0을 붙이며, 로캘에 의존하는 소수점은 쓰지 않는다.
bool is_bare_integer(const Expr& e) {
    return e.kind == Expr::Kind::Number && e.unit.empty() && is_integer_literal(e.text);
}

namespace {

bool loop_has_break(const Expr& loop_expr) {
    bool found = false;
    auto visit = [&](auto& self, const Expr& node) -> void {
        if (found) return;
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
            found = true;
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
    for (const Expr& arg : loop_expr.args) visit(visit, arg);
    return found;
}

template <bool MayMode>
bool diverges_expr_impl(const Expr& e);

template <bool MayMode>
bool loop_has_non_diverging_break_impl(const Expr& loop_expr) {
    bool found = false;
    auto visit = [&](auto& self, const Expr& node) -> void {
        if (found) return;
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
            if (node.args.empty() || !diverges_expr_impl<MayMode>(node.args.front())) {
                found = true;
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
    for (const Expr& arg : loop_expr.args) visit(visit, arg);
    return found;
}

bool is_irrefutable_pattern(const Pattern& p) {
    if (p.kind == Pattern::Kind::Wildcard) return true;
    if (p.kind == Pattern::Kind::Binding && !p.contextual_none) return true;
    if (p.kind == Pattern::Kind::Tuple) {
        return std::ranges::all_of(p.fields, [](const PatternField& f) {
            return is_irrefutable_pattern(f.pattern);
        });
    }
    return false;
}

template <bool MayMode>
bool diverges_expr_impl(const Expr& e) {
    using K = Expr::Kind;
    switch (e.kind) {
    case K::Return:
    case K::Break:
    case K::Continue:
        return true;
    case K::Block:
        return std::ranges::any_of(e.body, [](const Statement& st) {
            return st.kind == Statement::Kind::Return ||
                   ((st.kind == Statement::Kind::Expression || st.kind == Statement::Kind::Tail ||
                     st.kind == Statement::Kind::Let || st.kind == Statement::Kind::LetElse) &&
                    !st.values.empty() && diverges_expr_impl<MayMode>(st.values.front()));
        });
    case K::Call:
        return (e.text == "assert" && e.args.size() == 1 &&
                e.args.front().kind == K::Boolean && e.args.front().text == "false") ||
               std::ranges::any_of(e.args, diverges_expr_impl<MayMode>);
    case K::If:
        return (!e.args.empty() && diverges_expr_impl<MayMode>(e.args[0])) ||
               (e.args.size() == 3 && diverges_expr_impl<MayMode>(e.args[1]) &&
                diverges_expr_impl<MayMode>(e.args[2]));
    case K::Match:
    case K::IfLet:
        return (!e.args.empty() && diverges_expr_impl<MayMode>(e.args.front())) ||
               (!e.implicit_else && !e.arms.empty() &&
                std::ranges::all_of(e.arms, [&](const MatchArm& arm) {
                    return arm.value < e.args.size() &&
                           diverges_expr_impl<MayMode>(e.args[arm.value]);
                }));
    case K::Loop:
        return !e.args.empty() && !loop_has_non_diverging_break_impl<MayMode>(e);
    case K::While:
        return e.args.size() == 2 &&
               ((e.args.front().kind == K::Boolean && e.args.front().text == "true") ||
                diverges_expr_impl<MayMode>(e.args.front())) &&
               !loop_has_break(e);
    case K::WhileLet:
        return e.args.size() == 2 &&
               (MayMode || diverges_expr_impl<MayMode>(e.args.front()) ||
                (!e.arms.empty() &&
                 std::ranges::any_of(e.arms.front().patterns, is_irrefutable_pattern))) &&
               !loop_has_break(e);
    case K::For:
    case K::Timeout:
    case K::Coalesce:
    case K::OptionalChain:
        return !e.args.empty() && diverges_expr_impl<MayMode>(e.args.front());
    case K::Assign:
        return e.args.size() >= 2 && diverges_expr_impl<MayMode>(e.args[1]);
    case K::Binary:
        return !e.args.empty() &&
               (diverges_expr_impl<MayMode>(e.args.front()) ||
                (!is_short_circuit(e.text) && e.args.size() >= 2 &&
                 diverges_expr_impl<MayMode>(e.args[1])));
    case K::Unary:
    case K::Cast:
    case K::Field:
    case K::Index:
    case K::Method:
    case K::Format:
    case K::Construct:
    case K::Tuple:
    case K::Array:
    case K::Repeat:
    case K::Range:
    case K::Await:
    case K::Propagate:
        return std::ranges::any_of(e.args, diverges_expr_impl<MayMode>);
    default:
        return false;
    }
}

} // namespace

bool may_diverge_expr(const Expr& e) {
    return diverges_expr_impl<true>(e);
}

bool is_diverging_expr(const Expr& e) {
    return diverges_expr_impl<false>(e);
}

// 리터럴 결과는 상대 피연산자의 정수 문맥에서 다시 검사할 수 있다.
// 이름, 호출 또는 캐스트는 자기 타입을 스스로 확정한다.
bool is_integer_literal_tree(const Expr& e) {
    if (e.kind == Expr::Kind::Unary) {
        return (e.text == "-" || e.text == "+" || e.text == "~") && !e.args.empty() &&
               is_integer_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary && !is_comparison(e.text) && !is_short_circuit(e.text)) {
        return e.args.size() == 2 && is_integer_literal_tree(e.args[0]) && is_integer_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.body.empty() && e.body.back().kind == Statement::Kind::Tail) {
        return !e.body.back().values.empty() && is_integer_literal_tree(e.body.back().values.front());
    }
    if (e.kind == Expr::Kind::Loop) {
        return loop_breaks_match(
            e, [](const Expr& v) { return is_integer_literal_tree(v); },
            [](const Expr& v) { return is_diverging_expr(v); });
    }
    if (e.kind == Expr::Kind::If && e.args.size() == 3) {
        const bool a = is_integer_literal_tree(e.args[1]);
        const bool b = is_integer_literal_tree(e.args[2]);
        return (a && b) || (a && is_diverging_expr(e.args[2])) || (is_diverging_expr(e.args[1]) && b);
    }
    if (e.kind == Expr::Kind::Match || e.kind == Expr::Kind::IfLet) {
        if (e.implicit_else || e.arms.empty()) return false;
        bool any_lit = false;
        for (const MatchArm& arm : e.arms) {
            if (arm.value >= e.args.size()) return false;
            const Expr& val = e.args[arm.value];
            if (is_integer_literal_tree(val)) any_lit = true;
            else if (!is_diverging_expr(val)) return false;
        }
        return any_lit;
    }
    return is_bare_integer(e);
}

bool is_float_literal_tree(const Expr& e) {
    if (e.kind == Expr::Kind::Unary) {
        return (e.text == "-" || e.text == "+") && !e.args.empty() &&
               is_float_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary &&
        (e.text == "+" || e.text == "-" || e.text == "*" || e.text == "/")) {
        return e.args.size() == 2 && is_float_literal_tree(e.args[0]) && is_float_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.body.empty() && e.body.back().kind == Statement::Kind::Tail) {
        return !e.body.back().values.empty() && is_float_literal_tree(e.body.back().values.front());
    }
    if (e.kind == Expr::Kind::Loop) {
        return loop_breaks_match(
            e, [](const Expr& v) { return is_float_literal_tree(v); },
            [](const Expr& v) { return is_diverging_expr(v); });
    }
    if (e.kind == Expr::Kind::If && e.args.size() == 3) {
        const bool a = is_float_literal_tree(e.args[1]);
        const bool b = is_float_literal_tree(e.args[2]);
        return (a && b) || (a && is_diverging_expr(e.args[2])) || (is_diverging_expr(e.args[1]) && b);
    }
    if (e.kind == Expr::Kind::Match || e.kind == Expr::Kind::IfLet) {
        if (e.implicit_else || e.arms.empty()) return false;
        bool any_lit = false;
        for (const MatchArm& arm : e.arms) {
            if (arm.value >= e.args.size()) return false;
            const Expr& val = e.args[arm.value];
            if (is_float_literal_tree(val)) any_lit = true;
            else if (!is_diverging_expr(val)) return false;
        }
        return any_lit;
    }
    return e.kind == Expr::Kind::Number;
}

bool may_be_retypable_literal_tree(const Expr& e) {
    if (e.kind == Expr::Kind::Unary) {
        return (e.text == "-" || e.text == "+" || e.text == "~") && !e.args.empty() &&
               may_be_retypable_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary && !is_comparison(e.text) && !is_short_circuit(e.text)) {
        return e.args.size() == 2 && may_be_retypable_literal_tree(e.args[0]) &&
               may_be_retypable_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.body.empty() && e.body.back().kind == Statement::Kind::Tail) {
        return !e.body.back().values.empty() &&
               may_be_retypable_literal_tree(e.body.back().values.front());
    }
    if (e.kind == Expr::Kind::Loop) {
        bool has_bad = false;
        bool any_lit = false;
        auto visit = [&](auto& self, const Expr& node) -> void {
            if (has_bad) return;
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
                    has_bad = true;
                    return;
                }
                if (may_be_retypable_literal_tree(node.args.front())) {
                    any_lit = true;
                } else if (!may_diverge_expr(node.args.front())) {
                    has_bad = true;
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
        if (!e.args.empty()) visit(visit, e.args.front());
        return !has_bad && any_lit;
    }
    if (e.kind == Expr::Kind::If && e.args.size() == 3) {
        const bool then_lit = may_be_retypable_literal_tree(e.args[1]);
        const bool else_lit = may_be_retypable_literal_tree(e.args[2]);
        if (!then_lit && !else_lit) return false;
        return (then_lit || may_diverge_expr(e.args[1])) &&
               (else_lit || may_diverge_expr(e.args[2]));
    }
    if (e.kind == Expr::Kind::Match || e.kind == Expr::Kind::IfLet) {
        if (e.implicit_else || e.arms.empty()) return false;
        bool any_lit = false;
        const bool all_ok = std::ranges::all_of(e.arms, [&](const MatchArm& arm) {
            if (arm.value >= e.args.size()) return false;
            if (may_be_retypable_literal_tree(e.args[arm.value])) {
                any_lit = true;
                return true;
            }
            return may_diverge_expr(e.args[arm.value]);
        });
        return all_ok && any_lit;
    }
    return e.kind == Expr::Kind::Number;
}

bool is_pure_integer_literal_tree(const Expr& e) {
    if (e.kind == Expr::Kind::Unary) {
        return (e.text == "-" || e.text == "+" || e.text == "~") && !e.args.empty() &&
               is_pure_integer_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary && !is_comparison(e.text) && !is_short_circuit(e.text)) {
        return e.args.size() == 2 && is_pure_integer_literal_tree(e.args[0]) &&
               is_pure_integer_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.is_unsafe && e.body.size() == 1 &&
        e.body.back().kind == Statement::Kind::Tail) {
        return e.body.back().values.size() == 1 &&
               is_pure_integer_literal_tree(e.body.back().values.front());
    }
    return is_bare_integer(e);
}

bool is_pure_float_literal_tree(const Expr& e) {
    if (e.kind == Expr::Kind::Unary) {
        return (e.text == "-" || e.text == "+") && !e.args.empty() &&
               is_pure_float_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary &&
        (e.text == "+" || e.text == "-" || e.text == "*" || e.text == "/")) {
        return e.args.size() == 2 && is_pure_float_literal_tree(e.args[0]) &&
               is_pure_float_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.is_unsafe && e.body.size() == 1 &&
        e.body.back().kind == Statement::Kind::Tail) {
        return e.body.back().values.size() == 1 &&
               is_pure_float_literal_tree(e.body.back().values.front());
    }
    return e.kind == Expr::Kind::Number;
}

} // namespace salus::engine_detail
