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

// ---------------------------------------------------------------------------
// 타입
// ---------------------------------------------------------------------------

Type struct_type(const StructInfo& structure) {
    if (const Type* aliased = structure.aliased_type()) return *aliased;
    Type t;
    t.kind = structure.decl->range_type ? Kind::RangeValue : Kind::Struct;
    t.structure = &structure;
    return t;
}

bool is_enum(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure->decl->variants.has_value();
}

bool is_arc(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure->is_arc();
}

const Type& arc_receiver_type(const Type& receiver) {
    const Type* type = &receiver.referent();
    while (is_arc(*type)) type = &type->referent().structure->fields.front();
    return *type;
}

bool is_box(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure && r.structure->is_box();
}

const Type& box_payload(const Type& type) {
    return type.referent().structure->fields.front();
}

bool is_mutex(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure->sync_kind() == SyncKind::Mutex;
}

bool is_rwlock(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure->sync_kind() == SyncKind::RwLock;
}

bool is_sync_guard(const Type& type) {
    const Type& r = type.referent();
    if (r.kind != Kind::Struct) return false;
    const auto kind = r.structure->sync_kind();
    return kind == SyncKind::MutexGuard ||
           kind == SyncKind::RwLockReadGuard ||
           kind == SyncKind::RwLockWriteGuard;
}

const Type& sync_payload(const Type& type) {
    return *type.referent().structure->sync_payload();
}

Type channel_type(Type element) {
    Type t = simple_type(Kind::Channel);
    if (element.kind != Kind::Int32 || element.quantity || !element.unit.symbols.empty())
        t.element = std::make_shared<const Type>(std::move(element));
    return t;
}

Type channel_element(const Type& channel) {
    const Type& r = channel.referent();
    return r.element ? *r.element : simple_type(Kind::Int32);
}

Type cell_type(Type element) {
    Type t = simple_type(Kind::Cell);
    if (element.kind != Kind::Int32 || element.quantity || !element.unit.symbols.empty())
        t.element = std::make_shared<const Type>(std::move(element));
    return t;
}

Type cell_ref_type(Type element) {
    return ref_type(cell_type(std::move(element)), Mutability::Shared);
}

Type cell_element(const Type& cell) {
    const Type& r = cell.referent();
    return r.element ? *r.element : simple_type(Kind::Int32);
}

bool is_storable_element(const Type& type) {
    const Type& leaf = leaf_type(type);
    if (leaf.kind == Kind::Void || leaf.kind == Kind::Never ||
        leaf.kind == Kind::TaskScope || leaf.kind == Kind::Closure ||
        leaf.is_borrowed() || is_sync_guard(leaf)) {
        return false;
    }
    if (leaf.kind == Kind::Phi) return !leaf.element || is_storable_element(*leaf.element);
    if (leaf.kind == Kind::Secret) return true;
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
    if (leaf.kind == Kind::Ref) {
        return !leaf.is_cell_ref() && !leaf.is_str_ref() && leaf.element && is_owned(*leaf.element);
    }
    return leaf.owned_text || leaf.kind == Kind::Phi || leaf.kind == Kind::Secret ||
        leaf.kind == Kind::PatientId || leaf.kind == Kind::Struct || leaf.kind == Kind::Cell ||
        leaf.kind == Kind::Closure || is_live_handle(leaf.kind);
}

namespace {

bool is_copy_type_impl(const Type& type, std::unordered_set<const StructInfo*>& seen) {
    if (type.owned_text) return false;
    switch (type.kind) {
    case Kind::Void:
    case Kind::Never:
    case Kind::TaskScope:
    case Kind::Closure:
    case Kind::Cell:
    case Kind::Phi:
    case Kind::Secret:
    case Kind::PatientId:
    case Kind::Slice:
        return false;
    case Kind::Bytes:
    case Kind::TcpListener:
    case Kind::TcpStream:
    case Kind::Terminal:
    case Kind::StrMap:
        return false;
    case Kind::Ref:
        return type.is_str_ref() || (!type.is_mut() && !type.is_cell_ref());
    case Kind::Text:
    case Kind::LoincCode:
    case Kind::SnomedCode:
    case Kind::Kcd8Code:
    case Kind::Kcd9Code:
    case Kind::Bool:
    case Kind::Char:
    case Kind::Int8:
    case Kind::Int16:
    case Kind::Int32:
    case Kind::Int64:
    case Kind::UInt8:
    case Kind::UInt16:
    case Kind::UInt32:
    case Kind::UInt64:
    case Kind::USize:
    case Kind::Float32:
    case Kind::Number:
    case Kind::IntVar:
    case Kind::FloatVar:
    case Kind::JobPriority:
    case Kind::RoundingMode:
    case Kind::Range:
    case Kind::RangeValue:
    case Kind::Point:
    case Kind::Affine:
    case Kind::RawPtr:
    case Kind::FnPtr:
    case Kind::Atomic:
    case Kind::Channel:
        return true;
    case Kind::Array:
        return type.element && is_copy_type_impl(*type.element, seen);
    case Kind::Struct: {
        const StructInfo* s = type.structure;
        if (!s || (s->decl && s->decl->destructor) || s->is_vector() || s->is_arc() || s->is_box() ||
            s->is_sync() || s->owned_future()) {
            return false;
        }
        if (!seen.insert(s).second) return true;
        for (const Type& f : s->fields) {
            if (!is_copy_type_impl(f, seen)) return false;
        }
        for (const auto& v : s->variants) {
            for (const Type& f : v.fields) {
                if (!is_copy_type_impl(f, seen)) return false;
            }
        }
        return true;
    }
    }
    return false;
}

} // namespace

bool is_copy_type(const Type& type) {
    std::unordered_set<const StructInfo*> seen;
    return is_copy_type_impl(type, seen);
}

bool is_raw_ptr_data_type_impl(const Type& type, std::unordered_set<const StructInfo*>& active,
                               std::unordered_set<const StructInfo*>& verified) {
    if (type.owned_text || type.is_borrowed_value() || is_protected(type)) return false;
    switch (type.kind) {
    case Kind::Bool:
    case Kind::Char:
    case Kind::Int8:
    case Kind::Int16:
    case Kind::Int32:
    case Kind::Int64:
    case Kind::UInt8:
    case Kind::UInt16:
    case Kind::UInt32:
    case Kind::UInt64:
    case Kind::USize:
    case Kind::Float32:
    case Kind::Number:
    case Kind::IntVar:
    case Kind::FloatVar:
    case Kind::RawPtr:
    case Kind::FnPtr:
        return true;
    case Kind::Array:
        return type.element && is_raw_ptr_data_type_impl(*type.element, active, verified);
    case Kind::Struct: {
        const StructInfo* s = type.structure;
        if (!s || s->is_vector() || s->is_arc() || s->is_box() || s->is_sync() || s->owned_future() ||
            (s->decl && s->decl->destructor) || !s->variants.empty()) {
            return false;
        }
        if (verified.contains(s)) return true;
        if (!active.insert(s).second) return false;
        for (const Type& f : s->fields) {
            if (!is_raw_ptr_data_type_impl(f, active, verified)) {
                active.erase(s);
                return false;
            }
        }
        active.erase(s);
        verified.insert(s);
        return true;
    }
    default:
        return false;
    }
}

bool is_raw_ptr_data_type(const Type& type) {
    std::unordered_set<const StructInfo*> active;
    std::unordered_set<const StructInfo*> verified;
    return is_raw_ptr_data_type_impl(type, active, verified);
}

Type ref_type(Type inner, Mutability mut) {
    std::vector<TextLoan> loans = std::move(inner.text_loans);
    inner.text_loans.clear();
    Type t;
    t.kind = Kind::Ref;
    t.mutability = mut;
    t.element = std::make_shared<const Type>(std::move(inner));
    t.text_loans = std::move(loans);
    return t;
}

Type fn_ptr_type(std::vector<Type> params, Type result) {
    Type t;
    t.kind = Kind::FnPtr;
    t.fn_sig = std::make_shared<const FnPtrSig>(FnPtrSig{std::move(params), std::move(result)});
    return t;
}

Type with_borrow(Type type, Mutability mut) {
    if (type.kind == Kind::Ref || type.kind == Kind::Slice) {
        type.mutability = mut;
        type.type_id = {};
        return type;
    }
    return ref_type(std::move(type), mut);
}

Type strip_borrow(Type type) {
    if (type.kind == Kind::Ref && type.element) {
        Type stripped = *type.element;
        stripped.text_loans = std::move(type.text_loans);
        return stripped;
    }
    return type;
}

Type raw_ptr_type(Type pointee, bool is_mut) {
    Type t;
    t.kind = Kind::RawPtr;
    t.mutability = is_mut ? Mutability::Mutable : Mutability::Shared;
    t.element = std::make_shared<const Type>(std::move(pointee));
    return t;
}

Type slice_type(Type element, bool is_mut) {
    Type t;
    t.kind = Kind::Slice;
    t.mutability = is_mut ? Mutability::Mutable : Mutability::Shared;
    t.element = std::make_shared<const Type>(std::move(element));
    return t;
}

Type phi_type(Type inner) {
    Type t;
    t.kind = Kind::Phi;
    if (!inner.is_text() || inner.owned_text || inner.is_str_ref())
        t.element = std::make_shared<const Type>(std::move(inner));
    return t;
}

Type phi_inner(const Type& phi) {
    const Type& r = phi.referent();
    if (r.element) return *r.element;
    return simple_type(Kind::Text);
}

Type secret_type(Type inner) {
    Type t;
    t.kind = Kind::Secret;
    t.element = std::make_shared<const Type>(std::move(inner));
    return t;
}

Type secret_inner(const Type& secret) {
    const Type& r = secret.referent();
    if (r.element) return *r.element;
    return simple_type(Kind::Text);
}

bool is_allowed_secret_payload(const Type& inner) {
    if (inner.is_borrowed() || inner.quantity) return false;
    if (inner.kind == Kind::Text || inner.kind == Kind::Bytes) return true;
    if (is_signed_integer(inner.kind) || is_unsigned_integer(inner.kind)) return true;
    if (inner.kind == Kind::Array && inner.element && inner.element->kind == Kind::UInt8 &&
        !inner.element->quantity && inner.length >= 0) {
        return true;
    }
    return false;
}

namespace {

bool contains_secret_impl(const Type& t, std::unordered_set<const StructInfo*>& seen) {
    const Type& r = leaf_type(t).referent();
    if (r.kind == Kind::Secret) return true;
    if ((r.kind == Kind::Phi || r.kind == Kind::RawPtr || r.kind == Kind::Slice ||
         r.kind == Kind::Cell || r.kind == Kind::Channel) && r.element) {
        return contains_secret_impl(*r.element, seen);
    }
    if (r.kind == Kind::Struct && r.structure) {
        const StructInfo* s = r.structure;
        if (!seen.insert(s).second) return false;
        for (const Type& f : s->fields) {
            if (contains_secret_impl(f, seen)) return true;
        }
        for (const auto& v : s->variants) {
            for (const Type& f : v.fields) {
                if (contains_secret_impl(f, seen)) return true;
            }
        }
        if (const Type* elem = s->vector_element()) {
            if (contains_secret_impl(*elem, seen)) return true;
        }
        if (const Type* payload = s->sync_payload()) {
            if (contains_secret_impl(*payload, seen)) return true;
        }
        if (const Type* aliased = s->aliased_type()) {
            if (contains_secret_impl(*aliased, seen)) return true;
        }
    }
    return false;
}

} // namespace

bool contains_secret(const Type& type) {
    std::unordered_set<const StructInfo*> seen;
    return contains_secret_impl(type, seen);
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
    return ref_type(simple_type(Kind::Text), Mutability::Shared);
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
        is_unsigned_integer(kind) || kind == Kind::Char ||
        kind == Kind::IntVar || kind == Kind::FloatVar;
}

bool equatable(const Type& type) {
    const Type& r = type.referent();
    if (is_option(r)) return equatable(option_payload(*r.structure));
    if (is_checked_result(r)) {
        const Type& ok = result_success_type(*r.structure);
        const Type& err = result_error_type(*r.structure);
        return (ok.kind == Kind::Void || equatable(ok)) && equatable(err);
    }
    if (is_unit_enum(r)) return true;
    return ordered_scalar(r.kind) || r.kind == Kind::Bool ||
        r.kind == Kind::Text || is_terminology_code(r.kind) || r.kind == Kind::JobPriority ||
        r.kind == Kind::RoundingMode || r.kind == Kind::RangeValue || r.kind == Kind::RawPtr ||
        r.kind == Kind::FnPtr;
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

bool same_type(const Type& a, const Type& b) {
    if (!(a.is_borrowed_value() || b.is_borrowed_value()) && a.is_text() && b.is_text()) {
        return true;
    }
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case Kind::IntVar:
    case Kind::FloatVar:
        return a.infer_var != 0 && a.infer_var == b.infer_var &&
            a.quantity == b.quantity && a.unit == b.unit;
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
    case Kind::Ref:
        return a.mutability == b.mutability && a.element && b.element && same_type(*a.element, *b.element) &&
            leaf_type(*a.element).quantity == leaf_type(*b.element).quantity &&
            leaf_type(*a.element).owned_text == leaf_type(*b.element).owned_text &&
            leaf_type(*a.element).is_str_ref() == leaf_type(*b.element).is_str_ref();
    case Kind::FnPtr: {
        if (!a.fn_sig || !b.fn_sig || a.fn_sig->params.size() != b.fn_sig->params.size()) return false;
        const auto same_sig_ty = [](const Type& x, const Type& y) {
            return same_type(x, y) && leaf_type(x).quantity == leaf_type(y).quantity &&
                leaf_type(x).owned_text == leaf_type(y).owned_text &&
                leaf_type(x).is_str_ref() == leaf_type(y).is_str_ref();
        };
        if (!same_sig_ty(a.fn_sig->result, b.fn_sig->result)) return false;
        for (std::size_t i = 0; i < a.fn_sig->params.size(); ++i) {
            if (!same_sig_ty(a.fn_sig->params[i], b.fn_sig->params[i])) return false;
        }
        return true;
    }
    case Kind::Phi: {
        const Type ia = phi_inner(a);
        const Type ib = phi_inner(b);
        return same_type(ia, ib) && leaf_type(ia).quantity == leaf_type(ib).quantity &&
            leaf_type(ia).owned_text == leaf_type(ib).owned_text;
    }
    case Kind::Secret: {
        const Type ia = secret_inner(a);
        const Type ib = secret_inner(b);
        return same_type(ia, ib) && leaf_type(ia).quantity == leaf_type(ib).quantity &&
            leaf_type(ia).owned_text == leaf_type(ib).owned_text;
    }
    case Kind::Channel: {
        const Type ea = channel_element(a);
        const Type eb = channel_element(b);
        return same_type(ea, eb) && leaf_type(ea).quantity == leaf_type(eb).quantity &&
            leaf_type(ea).owned_text == leaf_type(eb).owned_text;
    }
    case Kind::Cell: {
        const Type ea = cell_element(a);
        const Type eb = cell_element(b);
        return same_type(ea, eb) && leaf_type(ea).quantity == leaf_type(eb).quantity &&
            leaf_type(ea).owned_text == leaf_type(eb).owned_text;
    }
    case Kind::RawPtr:
        return a.mutability == b.mutability && a.element && b.element && same_type(*a.element, *b.element);
    case Kind::Slice:
        return a.mutability == b.mutability && a.element && b.element &&
            same_type(*a.element, *b.element) &&
            leaf_type(*a.element).quantity == leaf_type(*b.element).quantity &&
            leaf_type(*a.element).owned_text == leaf_type(*b.element).owned_text &&
            leaf_type(*a.element).is_str_ref() == leaf_type(*b.element).is_str_ref();
    case Kind::PatientId:
        return true;
    case Kind::Closure:
        return a.closure == b.closure;
    case Kind::RangeValue:
        return a.structure == b.structure;
    case Kind::Struct:
        if (a.structure == b.structure) return true;
        if (a.structure->is_tuple() || b.structure->is_tuple()) {
            return a.structure->is_tuple() && b.structure->is_tuple() &&
                std::ranges::equal(a.structure->fields, b.structure->fields, [](const Type& x, const Type& y) {
                    return same_type(x, y) && leaf_type(x).quantity == leaf_type(y).quantity &&
                        leaf_type(x).owned_text == leaf_type(y).owned_text;
                });
        }
        if (!(is_option(a) && is_option(b))) {
            if (!a.structure->is_concrete_result() ||
                !b.structure->is_concrete_result()) return false;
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
    if (!(a.is_borrowed_value() || b.is_borrowed_value()) && a.is_text() && b.is_text()) {
        const bool either_ref = a.is_str_ref() || b.is_str_ref();
        const bool either_owned = a.is_owned_text() || b.is_owned_text();
        std::vector<TextLoan> loans = std::move(a.text_loans);
        merge_text_loans(loans, b.text_loans);
        if (either_ref && !either_owned) {
            Type res = string_view_type();
            res.text_loans = std::move(loans);
            return res;
        }
        Type res = simple_type(Kind::Text);
        res.owned_text = either_owned;
        res.text_loans = std::move(loans);
        return res;
    }
    if (a.kind != b.kind) return a; // 다른 분기는 조기에 반환할 수 있다.
    if (a.kind == Kind::Number) a.quantity = a.quantity || b.quantity;
    if (a.kind == Kind::Array && a.element != b.element) {
        a.element = std::make_shared<const Type>(join_types(*a.element, *b.element));
        a.type_id = {};
    }
    if (a.kind == Kind::Ref) {
        if (a.mutability != b.mutability) a.mutability = Mutability::Shared;
        if (a.element && b.element && a.element != b.element) {
            a.element = std::make_shared<const Type>(join_types(*a.element, *b.element));
        }
        merge_text_loans(a.text_loans, b.text_loans);
        a.type_id = {};
    }
    if (a.kind == Kind::Slice) {
        if (a.mutability != b.mutability) {
            a.mutability = Mutability::Shared;
        }
        if (a.element && b.element && a.element != b.element) {
            a.element = std::make_shared<const Type>(join_types(*a.element, *b.element));
        }
        a.type_id = {};
    }
    return a;
}

bool is_protected(const Type& t) {
    const Type& leaf = leaf_type(t).referent();
    if ((leaf.kind == Kind::RawPtr || leaf.kind == Kind::Slice) && leaf.element) return is_protected(*leaf.element);
    if ((leaf.kind == Kind::Cell || leaf.kind == Kind::Channel) && leaf.element)
        return is_protected(*leaf.element);
    if (leaf.kind == Kind::Struct) return leaf.structure->protected_fields;
    return leaf.kind == Kind::Phi || leaf.kind == Kind::Secret || leaf.kind == Kind::PatientId;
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
    case Kind::IntVar:
        return t.quantity ? "f64[" + unit_text(t.unit) + "]" : "i32";
    case Kind::FloatVar:
        return t.quantity ? "f64[" + unit_text(t.unit) + "]" : "f64";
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
    case Kind::Closure: return t.closure && t.closure->body.local ? "closure" : "move closure";
    case Kind::Ref: {
        if (t.is_str_ref()) return "str";
        if (t.element && t.element->kind == Kind::Closure) return type_text(*t.element);
        return std::string(t.is_mut() ? "&mut " : "&") +
            (t.element ? payload_spelling(*t.element) : std::string("void"));
    }
    case Kind::FnPtr: {
        std::string out = "fn(";
        if (t.fn_sig) {
            for (std::size_t i = 0; i < t.fn_sig->params.size(); ++i) {
                if (i) out += ", ";
                out += payload_spelling(t.fn_sig->params[i]);
            }
        }
        out += ")";
        if (t.fn_sig && t.fn_sig->result.kind != Kind::Void) {
            out += " -> " + payload_spelling(t.fn_sig->result);
        }
        return out;
    }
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
        return "Phi<" + (t.element ? payload_spelling(*t.element) : std::string("str")) + ">";
    case Kind::Secret:
        return "Secret<" + payload_spelling(secret_inner(t)) + ">";
    case Kind::RawPtr:
        return std::string(t.is_mutable_ptr() ? "*mut " : "*const ") +
            (t.element ? type_text(*t.element) : std::string("void"));
    case Kind::PatientId:
        return "PatientId";
    case Kind::Array:
        return "[" + type_text(*t.element) + "; " + std::to_string(t.length) + "]";
    case Kind::Slice:
        return std::string(t.is_mutable_slice() ? "&mut [" : "&[") + type_text(*t.element) + "]";
    case Kind::Struct: {
        if (const auto* marker = t.structure->coordinate_marker_ptr(); marker && marker->local)
            return marker->qualified_name;
        // 가져온 모듈의 타입은 정의 모듈의 전체 이름을 붙인다. 이름이 같은 다른 선언과 진단에서 구별된다.
        const auto& structure = *t.structure;
        std::string spelling = structure.module.empty() ? structure.decl->name
                                       : structure.module + "::" + structure.decl->name;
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
        if (const Type* aliased = declaration->aliased_type()) {
            const Type& target = *aliased;
            if (target.kind != Kind::Struct || !target.structure) {
                fail(pos, "E_TYPE", "`" + name + "` is not a coordinate marker; declare it as `struct " +
                     declaration->decl->name + ";`");
            }
            declaration = target.structure;
        }
        if (const auto std_frame = declaration->standard_frame()) return *std_frame;
        const auto marker = declaration->coordinate_marker();
        if (!marker)
            fail(pos, "E_TYPE", "`" + name + "` is not a coordinate marker; declare it as `struct " +
                 declaration->decl->name + ";`");
        return Frame(marker);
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

TypeExpr type_expr_from_type(const Type& t, Position pos) {
    switch (t.kind) {
    case Kind::Void:
        return TypeExpr::unit_type(pos);
    case Kind::Never:
        return TypeExpr::named(pos, "never");
    case Kind::Number:
        return (t.quantity || !t.unit.symbols.empty())
            ? TypeExpr::quantity(pos, "f64", unit_text(t.unit))
            : TypeExpr::named(pos, "f64");
    case Kind::Float32:
        return t.quantity ? TypeExpr::quantity(pos, "f32", unit_text(t.unit)) : TypeExpr::named(pos, "f32");
    case Kind::Int32:
        return t.quantity ? TypeExpr::quantity(pos, "i32", unit_text(t.unit)) : TypeExpr::named(pos, "i32");
    case Kind::Int64:
        return t.quantity ? TypeExpr::quantity(pos, "i64", unit_text(t.unit)) : TypeExpr::named(pos, "i64");
    case Kind::Range:
        return TypeExpr::generic(pos, "Range", {TypeExpr::named(pos, "i32")});
    case Kind::LoincCode:
        return TypeExpr::generic(pos, "Code", {TypeExpr::named(pos, "Loinc")});
    case Kind::SnomedCode:
        return TypeExpr::generic(pos, "Code", {TypeExpr::named(pos, "Snomed")});
    case Kind::Kcd8Code:
        return TypeExpr::generic(pos, "Code", {TypeExpr::generic(pos, "Kcd", {TypeExpr::named(pos, "8")})});
    case Kind::Kcd9Code:
        return TypeExpr::generic(pos, "Code", {TypeExpr::generic(pos, "Kcd", {TypeExpr::named(pos, "9")})});
    case Kind::Point:
        return TypeExpr::generic(pos, "Point3", {TypeExpr::named(pos, frame_name(t.frame))});
    case Kind::Affine:
        return TypeExpr::generic(pos, "Affine", {
            TypeExpr::named(pos, frame_name(t.frame)),
            TypeExpr::named(pos, frame_name(t.target)),
        });
    case Kind::Text:
        return t.owned_text ? TypeExpr::named(pos, "String") : TypeExpr::named(pos, "str");
    case Kind::Phi: {
        TypeExpr inner = t.element ? type_expr_from_type(*t.element, pos) : TypeExpr::named(pos, "str");
        return TypeExpr::generic(pos, "Phi", {std::move(inner)});
    }
    case Kind::Secret: {
        TypeExpr inner = type_expr_from_type(secret_inner(t), pos);
        return TypeExpr::generic(pos, "Secret", {std::move(inner)});
    }
    case Kind::PatientId:
        return TypeExpr::named(pos, "PatientId");
    case Kind::Cell:
        return TypeExpr::generic(pos, "Cell", {type_expr_from_type(cell_element(t), pos)});
    case Kind::Ref:
        return TypeExpr::ref(
            pos, t.element ? type_expr_from_type(*t.element, pos) : TypeExpr::unit_type(pos), t.is_mut());
    case Kind::FnPtr: {
        std::vector<TypeExpr> params;
        if (t.fn_sig) {
            params.reserve(t.fn_sig->params.size());
            for (const Type& p : t.fn_sig->params) params.push_back(type_expr_from_type(p, pos));
        }
        TypeExpr ret = (t.fn_sig && t.fn_sig->result.kind != Kind::Void)
            ? type_expr_from_type(t.fn_sig->result, pos)
            : TypeExpr::unit_type(pos);
        return TypeExpr::fn_ptr(pos, std::move(params), std::move(ret));
    }
    case Kind::Channel:
        return TypeExpr::generic(pos, "Channel", {type_expr_from_type(channel_element(t), pos)});
    case Kind::RawPtr:
        return TypeExpr::raw_ptr(
            pos, t.element ? type_expr_from_type(*t.element, pos) : TypeExpr::unit_type(pos), t.is_mutable_ptr());
    case Kind::Slice:
        return TypeExpr::slice(
            pos, t.element ? type_expr_from_type(*t.element, pos) : TypeExpr::unit_type(pos), t.is_mutable_slice());
    case Kind::Array:
        return TypeExpr::array(pos, type_expr_from_type(*t.element, pos), std::to_string(t.length));
    case Kind::Struct: {
        if (!t.structure) return TypeExpr::named(pos, type_text(t));
        const StructInfo& info = *t.structure;
        if (info.is_tuple()) {
            std::vector<TypeExpr> elems;
            elems.reserve(info.fields.size());
            for (const Type& f : info.fields) elems.push_back(type_expr_from_type(f, pos));
            return TypeExpr::tuple(pos, std::move(elems));
        }
        if (info.is_option()) {
            return TypeExpr::generic(pos, "Option", {type_expr_from_type(option_payload(info), pos)});
        }
        if (info.is_concrete_result()) {
            const Type& err = result_error_type(info);
            std::vector<TypeExpr> args;
            args.push_back(type_expr_from_type(result_success_type(info), pos));
            if (err.structure != checked_error_type().structure) {
                args.push_back(type_expr_from_type(err, pos));
            }
            return TypeExpr::generic(pos, "Result", std::move(args));
        }
        if (const Type* vec_elem = info.vector_element()) {
            return TypeExpr::generic(pos, "Vec", {type_expr_from_type(*vec_elem, pos)});
        }
        if (info.is_arc()) {
            return TypeExpr::generic(pos, "Arc", {type_expr_from_type(info.fields.front(), pos)});
        }
        if (info.is_box()) {
            return TypeExpr::generic(pos, "Box", {type_expr_from_type(info.fields.front(), pos)});
        }
        if (info.sync_kind() != SyncKind::None && info.sync_payload()) {
            const char* wrapper = "Mutex";
            switch (info.sync_kind()) {
            case SyncKind::Mutex: wrapper = "Mutex"; break;
            case SyncKind::MutexGuard: wrapper = "MutexGuard"; break;
            case SyncKind::RwLock: wrapper = "RwLock"; break;
            case SyncKind::RwLockReadGuard: wrapper = "RwLockReadGuard"; break;
            case SyncKind::RwLockWriteGuard: wrapper = "RwLockWriteGuard"; break;
            case SyncKind::None: break;
            }
            return TypeExpr::generic(pos, wrapper, {type_expr_from_type(*info.sync_payload(), pos)});
        }
        if (const auto* marker = info.coordinate_marker_ptr(); marker && marker->local) {
            return TypeExpr::named(pos, marker->qualified_name);
        }
        std::string base = info.module.empty() ? info.decl->name : info.module + "::" + info.decl->name;
        if (info.type_argument) {
            const auto raw_args = info.all_type_arguments();
            std::vector<TypeExpr> args;
            args.reserve(raw_args.size());
            for (const Type& arg : raw_args) args.push_back(type_expr_from_type(arg, pos));
            return TypeExpr::generic(pos, std::move(base), std::move(args));
        }
        return TypeExpr::named(pos, std::move(base));
    }
    default:
        return TypeExpr::named(pos, type_text(t));
    }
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

} // namespace salus::engine_detail

namespace salus::detail {
namespace {

void mix_hash(std::size_t& seed, std::size_t value) noexcept {
    seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
}

std::size_t hash_unit(const Unit& unit) {
    std::size_t h = unit.symbols.size();
    for (const auto& [sym, power] : unit.symbols) {
        mix_hash(h, std::hash<std::string>{}(sym));
        mix_hash(h, std::hash<int>{}(power));
    }
    return h;
}

std::size_t hash_frame(const Frame& frame) {
    if (frame.marker) {
        if (frame.marker->local) return std::hash<const void*>{}(frame.marker.get());
        return std::hash<std::string>{}(frame.marker->qualified_name);
    }
    return static_cast<std::size_t>(frame.builtin);
}

bool uses_unit_fields(Kind k) noexcept {
    return k == Kind::Number || k == Kind::Float32 || k == Kind::Int32 || k == Kind::Int64 ||
           k == Kind::Int8 || k == Kind::Int16 || k == Kind::UInt8 || k == Kind::UInt16 ||
           k == Kind::UInt32 || k == Kind::UInt64 || k == Kind::USize;
}

} // namespace

std::size_t TypeIdTupleHash::operator()(const std::vector<TypeId>& ids) const noexcept {
    std::size_t h = ids.size();
    for (TypeId id : ids) mix_hash(h, TypeIdHash{}(id));
    return h;
}

bool TypeNode::operator==(const TypeNode& other) const {
    if (ctor != other.ctor) return false;
    switch (ctor) {
    case TypeCtor::Prim:
        if (prim != other.prim) return false;
        if (uses_unit_fields(prim)) return quantity == other.quantity && unit == other.unit;
        if (prim == Kind::Text) return owned_text == other.owned_text;
        if (prim == Kind::Point) return frame == other.frame;
        if (prim == Kind::Affine) return frame == other.frame && target == other.target;
        return true;
    case TypeCtor::Ref:
    case TypeCtor::Slice:
    case TypeCtor::RawPtr:
        return mutability == other.mutability && inner == other.inner;
    case TypeCtor::Array:
        return length == other.length && inner == other.inner;
    case TypeCtor::Tuple:
        return args == other.args;
    case TypeCtor::FnPtr:
        return inner == other.inner && args == other.args;
    case TypeCtor::Nominal:
        return is_range_value == other.is_range_value && nominal == other.nominal && args == other.args;
    case TypeCtor::BuiltinWrapper:
        if (wrapper != other.wrapper || is_inferred_result != other.is_inferred_result || args != other.args) {
            return false;
        }
        if (wrapper == BuiltinWrapperKind::OwnedFuture || is_inferred_result) {
            return nominal == other.nominal;
        }
        return true;
    case TypeCtor::Closure:
        return closure == other.closure;
    }
    return false;
}

std::size_t TypeNodeHash::operator()(const TypeNode& node) const {
    std::size_t h = static_cast<std::size_t>(node.ctor);
    switch (node.ctor) {
    case TypeCtor::Prim:
        mix_hash(h, static_cast<std::size_t>(node.prim));
        if (uses_unit_fields(node.prim)) {
            mix_hash(h, node.quantity ? 1u : 0u);
            mix_hash(h, hash_unit(node.unit));
        } else if (node.prim == Kind::Text) {
            mix_hash(h, node.owned_text ? 1u : 0u);
        } else if (node.prim == Kind::Point) {
            mix_hash(h, hash_frame(node.frame));
        } else if (node.prim == Kind::Affine) {
            mix_hash(h, hash_frame(node.frame));
            mix_hash(h, hash_frame(node.target));
        }
        return h;
    case TypeCtor::Ref:
    case TypeCtor::Slice:
    case TypeCtor::RawPtr:
        mix_hash(h, static_cast<std::size_t>(node.mutability));
        mix_hash(h, TypeIdHash{}(node.inner));
        return h;
    case TypeCtor::Array:
        mix_hash(h, TypeIdHash{}(node.inner));
        mix_hash(h, static_cast<std::size_t>(node.length));
        return h;
    case TypeCtor::Tuple:
        mix_hash(h, TypeIdTupleHash{}(node.args));
        return h;
    case TypeCtor::FnPtr:
        mix_hash(h, TypeIdTupleHash{}(node.args));
        mix_hash(h, TypeIdHash{}(node.inner));
        return h;
    case TypeCtor::Nominal:
        mix_hash(h, node.is_range_value ? 1u : 0u);
        mix_hash(h, std::hash<const void*>{}(node.nominal));
        mix_hash(h, TypeIdTupleHash{}(node.args));
        return h;
    case TypeCtor::BuiltinWrapper:
        mix_hash(h, static_cast<std::size_t>(node.wrapper));
        mix_hash(h, node.is_inferred_result ? 1u : 0u);
        mix_hash(h, TypeIdTupleHash{}(node.args));
        if (node.wrapper == BuiltinWrapperKind::OwnedFuture || node.is_inferred_result) {
            mix_hash(h, std::hash<const void*>{}(node.nominal));
        }
        return h;
    case TypeCtor::Closure:
        mix_hash(h, std::hash<const void*>{}(node.closure));
        return h;
    }
    return h;
}

TypeId TypeInterner::intern(TypeNode node) {
    if (const auto it = index_.find(node); it != index_.end()) {
        return it->second;
    }
    const TypeId id{static_cast<std::uint32_t>(nodes_.size() + 1)};
    nodes_.push_back(std::move(node));
    index_.emplace(nodes_.back(), id);
    return id;
}

void TypeInterner::truncate(std::size_t prev_size) {
    if (prev_size >= nodes_.size()) return;
    for (std::size_t i = prev_size; i < nodes_.size(); ++i) {
        index_.erase(nodes_[i]);
    }
    nodes_.resize(prev_size);
}

TypeId TypeInterner::prim(Kind kind, const Unit& unit, bool quantity, bool owned_text,
                          Frame frame, Frame target) {
    TypeNode node;
    node.ctor = TypeCtor::Prim;
    node.prim = kind;
    if (uses_unit_fields(kind)) {
        node.unit = unit;
        node.quantity = quantity;
    } else if (kind == Kind::Text) {
        node.owned_text = owned_text;
    } else if (kind == Kind::Point) {
        node.frame = std::move(frame);
    } else if (kind == Kind::Affine) {
        node.frame = std::move(frame);
        node.target = std::move(target);
    }
    return intern(std::move(node));
}

TypeId TypeInterner::ref(Mutability mutability, TypeId inner) {
    TypeNode node;
    node.ctor = TypeCtor::Ref;
    node.mutability = mutability;
    node.inner = inner;
    return intern(std::move(node));
}

TypeId TypeInterner::slice(Mutability mutability, TypeId inner) {
    TypeNode node;
    node.ctor = TypeCtor::Slice;
    node.mutability = mutability;
    node.inner = inner;
    return intern(std::move(node));
}

TypeId TypeInterner::raw_ptr(Mutability mutability, TypeId inner) {
    TypeNode node;
    node.ctor = TypeCtor::RawPtr;
    node.mutability = mutability;
    node.inner = inner;
    return intern(std::move(node));
}

TypeId TypeInterner::array(TypeId elem, std::int32_t length, int rank) {
    TypeNode node;
    node.ctor = TypeCtor::Array;
    node.inner = elem;
    node.length = length;
    node.rank = rank;
    return intern(std::move(node));
}

TypeId TypeInterner::tuple(std::vector<TypeId> elems, const StructInfo* nominal_info) {
    TypeNode node;
    node.ctor = TypeCtor::Tuple;
    node.args = std::move(elems);
    node.nominal = nominal_info;
    return intern(std::move(node));
}

TypeId TypeInterner::fn_ptr(std::vector<TypeId> params, TypeId result) {
    TypeNode node;
    node.ctor = TypeCtor::FnPtr;
    node.args = std::move(params);
    node.inner = result;
    return intern(std::move(node));
}

TypeId TypeInterner::nominal(const StructInfo* info, std::vector<TypeId> args, bool is_range_value) {
    TypeNode node;
    node.ctor = TypeCtor::Nominal;
    node.nominal = info;
    node.args = std::move(args);
    node.is_range_value = is_range_value;
    return intern(std::move(node));
}

TypeId TypeInterner::builtin_wrapper(BuiltinWrapperKind kind, std::vector<TypeId> args,
                                     const StructInfo* nominal_info, bool is_inferred_result) {
    TypeNode node;
    node.ctor = TypeCtor::BuiltinWrapper;
    node.wrapper = kind;
    node.args = std::move(args);
    node.nominal = nominal_info;
    node.is_inferred_result = is_inferred_result;
    return intern(std::move(node));
}

TypeId TypeInterner::closure(const ClosureInfo* info) {
    TypeNode node;
    node.ctor = TypeCtor::Closure;
    node.closure = info;
    return intern(std::move(node));
}

namespace {

bool contains_numeric_var(const Type& type, std::unordered_set<const StructInfo*>* seen = nullptr) {
    if (type.is_numeric_var()) return true;
    if (type.type_id.valid()) return false;
    if (type.element && contains_numeric_var(*type.element, seen)) return true;
    if (type.kind == Kind::FnPtr && type.fn_sig) {
        if (contains_numeric_var(type.fn_sig->result, seen)) return true;
        for (const Type& p : type.fn_sig->params) {
            if (contains_numeric_var(p, seen)) return true;
        }
        return false;
    }
    if (type.kind != Kind::Struct && type.kind != Kind::Closure && type.kind != Kind::RangeValue)
        return false;
    if (!type.structure) return false;
    std::unordered_set<const StructInfo*> local_seen;
    if (!seen) seen = &local_seen;
    if (!seen->insert(type.structure).second) return false;
    const StructInfo& info = *type.structure;
    for (const Type& f : info.fields) {
        if (contains_numeric_var(f, seen)) return true;
    }
    if (const Type* vec_elem = info.vector_element()) {
        if (contains_numeric_var(*vec_elem, seen)) return true;
    }
    if (const Type* sync = info.sync_payload()) {
        if (contains_numeric_var(*sync, seen)) return true;
    }
    if (const ClosureInfo* future = info.owned_future()) {
        if (contains_numeric_var(future->future_result, seen)) return true;
    }
    if (info.type_argument) {
        for (const Type& a : info.all_type_arguments()) {
            if (contains_numeric_var(a, seen)) return true;
        }
    }
    for (const auto& v : info.variants) {
        for (const Type& f : v.fields) {
            if (contains_numeric_var(f, seen)) return true;
        }
    }
    return false;
}

TypeId intern_resolved_type(TypeInterner& self, const Type& type) {
    if (type.type_id.valid() && self.get(type.type_id) != nullptr) return type.type_id;
    switch (type.kind) {
    case Kind::Ref: {
        const TypeId elem = type.element ? intern_resolved_type(self, *type.element) : self.prim(Kind::Void);
        return self.ref(type.mutability, elem);
    }
    case Kind::FnPtr: {
        std::vector<TypeId> params;
        TypeId res = self.prim(Kind::Void);
        if (type.fn_sig) {
            params.reserve(type.fn_sig->params.size());
            for (const Type& p : type.fn_sig->params) params.push_back(intern_resolved_type(self, p));
            res = intern_resolved_type(self, type.fn_sig->result);
        }
        return self.fn_ptr(std::move(params), res);
    }
    case Kind::Slice: {
        const TypeId elem = type.element ? intern_resolved_type(self, *type.element) : self.prim(Kind::Void);
        return self.slice(type.mutability, elem);
    }
    case Kind::RawPtr: {
        const TypeId elem = type.element ? intern_resolved_type(self, *type.element) : self.prim(Kind::Void);
        return self.raw_ptr(type.mutability, elem);
    }
    case Kind::Array: {
        const TypeId elem = type.element ? intern_resolved_type(self, *type.element) : self.prim(Kind::Void);
        return self.array(elem, type.length, type.rank);
    }
    case Kind::Phi:
        return self.builtin_wrapper(BuiltinWrapperKind::Phi,
                                    {intern_resolved_type(self, engine_detail::phi_inner(type))});
    case Kind::Secret:
        return self.builtin_wrapper(BuiltinWrapperKind::Secret,
                                    {intern_resolved_type(self, engine_detail::secret_inner(type))});
    case Kind::Channel:
        return self.builtin_wrapper(BuiltinWrapperKind::Channel,
                                    {intern_resolved_type(self, engine_detail::channel_element(type))});
    case Kind::Cell:
        return self.builtin_wrapper(BuiltinWrapperKind::Cell,
                                    {intern_resolved_type(self, engine_detail::cell_element(type))});
    case Kind::Closure:
        return self.closure(type.closure);
    case Kind::RangeValue:
        return self.nominal(type.structure, {}, true);
    case Kind::Struct: {
        if (!type.structure) return self.nominal(nullptr);
        const StructInfo& info = *type.structure;
        if (info.is_tuple()) {
            std::vector<TypeId> elems;
            elems.reserve(info.fields.size());
            for (const Type& f : info.fields) elems.push_back(intern_resolved_type(self, f));
            return self.tuple(std::move(elems), type.structure);
        }
        if (info.is_option() && !info.variants.empty() && !info.variants.front().fields.empty()) {
            return self.builtin_wrapper(BuiltinWrapperKind::Option,
                                        {intern_resolved_type(self, option_payload(info))}, type.structure);
        }
        if (info.is_result() && info.variants.size() >= 2) {
            return self.builtin_wrapper(BuiltinWrapperKind::Result,
                                        {intern_resolved_type(self, result_success_type(info)),
                                         intern_resolved_type(self, result_error_type(info))},
                                        type.structure, info.is_inferred_result());
        }
        if (const Type* vec_elem = info.vector_element()) {
            return self.builtin_wrapper(BuiltinWrapperKind::Vec,
                                        {intern_resolved_type(self, *vec_elem)}, type.structure);
        }
        if (info.is_arc() && !info.fields.empty()) {
            return self.builtin_wrapper(BuiltinWrapperKind::Arc,
                                        {intern_resolved_type(self, info.fields.front())}, type.structure);
        }
        if (info.is_box() && !info.fields.empty()) {
            return self.builtin_wrapper(BuiltinWrapperKind::Box,
                                        {intern_resolved_type(self, info.fields.front())}, type.structure);
        }
        if (info.sync_kind() != SyncKind::None && info.sync_payload()) {
            BuiltinWrapperKind wk = BuiltinWrapperKind::Mutex;
            switch (info.sync_kind()) {
            case SyncKind::Mutex: wk = BuiltinWrapperKind::Mutex; break;
            case SyncKind::MutexGuard: wk = BuiltinWrapperKind::MutexGuard; break;
            case SyncKind::RwLock: wk = BuiltinWrapperKind::RwLock; break;
            case SyncKind::RwLockReadGuard: wk = BuiltinWrapperKind::RwLockReadGuard; break;
            case SyncKind::RwLockWriteGuard: wk = BuiltinWrapperKind::RwLockWriteGuard; break;
            case SyncKind::None: break;
            }
            return self.builtin_wrapper(wk, {intern_resolved_type(self, *info.sync_payload())}, type.structure);
        }
        if (const ClosureInfo* future = info.owned_future()) {
            std::vector<TypeId> caps;
            caps.reserve(info.fields.size() + 1);
            for (const Type& f : info.fields) caps.push_back(intern_resolved_type(self, f));
            caps.push_back(intern_resolved_type(self, future->future_result));
            return self.builtin_wrapper(BuiltinWrapperKind::OwnedFuture, std::move(caps), type.structure);
        }
        std::vector<TypeId> args;
        if (info.type_argument) {
            const auto raw_args = info.all_type_arguments();
            args.reserve(raw_args.size());
            for (const Type& a : raw_args) args.push_back(intern_resolved_type(self, a));
        }
        return self.nominal(type.structure, std::move(args), false);
    }
    default:
        return self.prim(type.kind, type.unit, type.quantity, type.owned_text, type.frame, type.target);
    }
}

} // namespace

TypeId TypeInterner::intern_type(const Type& type) {
    if (type.type_id.valid() && get(type.type_id) != nullptr) return type.type_id;
    if (contains_numeric_var(type)) return {};
    return intern_resolved_type(*this, type);
}

} // namespace salus::detail
