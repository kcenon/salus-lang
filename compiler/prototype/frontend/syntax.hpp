#pragma once

#include "trace_links.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace salus {

namespace coop {
class ScheduleRun;
class ScheduleTape;
inline constexpr std::size_t kJobLimit = 256; // 스코프별 미수집 작업과 네이티브 풀의 미처리 작업.
}
namespace replay { struct Fingerprint; }

enum class JobPriority : std::int32_t { Low, Normal, High };
inline constexpr std::array<std::string_view, 3> job_priority_names{"Low", "Normal", "High"};
using WorkerPriorities = std::vector<std::vector<JobPriority>>; // 네이티브 작업자마다 허용 등급을 순서대로 담은 목록 하나를 둔다.

inline std::optional<JobPriority> job_priority_named(std::string_view variant) {
    for (std::size_t i = 0; i < job_priority_names.size(); ++i)
        if (variant == job_priority_names[i]) return static_cast<JobPriority>(i);
    return std::nullopt;
}

inline constexpr int call_limit = 256; // AST/MIR/REPL frame limit including the entry frame.
inline constexpr int cleanup_call_reserve = 32; // Reserved cleanup frames for destructors and their callees.
inline constexpr std::size_t kMaxUnboxedStackBytes = 8192u; // Unboxed aggregate stack budget matching Class C warn-stack-size.
inline constexpr std::string_view vector_growth_error = "cannot grow Vec";
inline constexpr std::string_view vector_index_error = "Vec index out of bounds";
inline constexpr std::string_view slice_index_error = "slice index out of bounds";

// 진단과 관측에 쓰는 소스의 행·열이다. 편집기의 UTF-16 위치로 바꾸는 일은 편집기와 통신하는 경계에서 한다.
// file은 연결한 프로그램 안의 소스 번호다. 0은 시작 소스이고, 단일 파일 프로그램의 위치는 모두 0이다.
struct Position {
    int line = 1;
    int column = 1;
    std::uint32_t file = 0;
    auto operator<=>(const Position&) const = default;
};

struct Diagnostic {
    Position pos;
    std::string code;
    std::string message;
    bool unused_binding = false;
};

// Built-in live handle names. Checking these as local qualifiers avoids ambiguity with
// builtin namespaces such as `io::println`.
inline bool is_live_handle_name(std::string_view name) {
    return name == "Bytes" || name == "TcpListener" || name == "TcpStream" || name == "Terminal" || name == "StrMap";
}

// Structured type expression AST produced by the parser. Semantic resolution happens in typeck.
struct TypeExpr {
    enum class Kind : std::uint8_t {
        Empty,    // absent/inferred annotation
        Unit,     // () or void
        Named,    // primitive, builtin, path (i32, str, T, mod::Foo, Self::Item, task::Priority, _)
        Quantity, // f64[unit], f32[unit], i32[unit], i64[unit]
        Ref,      // &T or &mut T (inner)
        Slice,    // &[T] or &mut [T] (inner)
        RawPtr,   // *const T or *mut T (inner)
        Array,    // [T; N] (inner, array_length)
        Tuple,    // (T1,) or (T1, T2, ...) (args)
        FnPtr,    // fn(A, ...) -> B (args = params, inner = return type; AST-ready for #590)
        Generic,  // Base<T1, T2, ...> (base, args)
        Optional, // T? (inner; canonical spelling "Option<T>")
    };

    Kind kind = Kind::Empty;
    bool is_mut = false;
    Position pos{};
    std::string name{};         // Canonical formatted spelling cache (diagnostics, LSP, navigation, doccheck)
    std::string base{};         // Named / Quantity / Generic base path
    std::string unit{};         // Quantity unit expression (preserves intra-unit spaces)
    std::string array_length{}; // Array decimal length literal
    std::shared_ptr<const TypeExpr> inner{}; // Ref / Slice / RawPtr / Array / Optional / FnPtr return
    std::vector<TypeExpr> args{};            // Tuple elements / Generic args / FnPtr params

    static TypeExpr unit_type(Position p) {
        TypeExpr t;
        t.kind = Kind::Unit;
        t.pos = p;
        t.name = "void";
        return t;
    }

    static TypeExpr named(Position p, std::string b) {
        TypeExpr t;
        t.kind = Kind::Named;
        t.pos = p;
        t.base = std::move(b);
        t.name = t.base;
        return t;
    }

    static TypeExpr quantity(Position p, std::string b, std::string u) {
        TypeExpr t;
        t.kind = Kind::Quantity;
        t.pos = p;
        t.base = std::move(b);
        t.unit = std::move(u);
        t.name = t.base + "[" + t.unit + "]";
        return t;
    }

    static TypeExpr ref(Position p, TypeExpr referent, bool mut_ref) {
        TypeExpr t;
        t.kind = Kind::Ref;
        t.is_mut = mut_ref;
        t.pos = p;
        t.name = (mut_ref ? "&mut " : "&") + referent.name;
        t.inner = std::make_shared<const TypeExpr>(std::move(referent));
        return t;
    }

    static TypeExpr slice(Position p, TypeExpr elem, bool mut_slice) {
        TypeExpr t;
        t.kind = Kind::Slice;
        t.is_mut = mut_slice;
        t.pos = p;
        t.name = (mut_slice ? "&mut [" : "&[") + elem.name + "]";
        t.inner = std::make_shared<const TypeExpr>(std::move(elem));
        return t;
    }

    static TypeExpr raw_ptr(Position p, TypeExpr pointee, bool mut_ptr) {
        TypeExpr t;
        t.kind = Kind::RawPtr;
        t.is_mut = mut_ptr;
        t.pos = p;
        t.name = (mut_ptr ? "*mut " : "*const ") + pointee.name;
        t.inner = std::make_shared<const TypeExpr>(std::move(pointee));
        return t;
    }

    static TypeExpr array(Position p, TypeExpr elem, std::string len) {
        TypeExpr t;
        t.kind = Kind::Array;
        t.pos = p;
        t.array_length = std::move(len);
        t.name = "[" + elem.name + ";" + t.array_length + "]";
        t.inner = std::make_shared<const TypeExpr>(std::move(elem));
        return t;
    }

    static TypeExpr tuple(Position p, std::vector<TypeExpr> elems) {
        TypeExpr t;
        t.kind = Kind::Tuple;
        t.pos = p;
        t.args = std::move(elems);
        t.name = "(";
        for (std::size_t i = 0; i < t.args.size(); ++i) {
            if (i) t.name += ",";
            t.name += t.args[i].name;
        }
        t.name += t.args.size() == 1 ? ",)" : ")";
        return t;
    }

    static TypeExpr fn_ptr(Position p, std::vector<TypeExpr> params, TypeExpr ret) {
        TypeExpr t;
        t.kind = Kind::FnPtr;
        t.pos = p;
        t.args = std::move(params);
        t.name = "fn(";
        for (std::size_t i = 0; i < t.args.size(); ++i) {
            if (i) t.name += ", ";
            t.name += t.args[i].name;
        }
        t.name += ")";
        if (ret.kind != Kind::Empty && ret.kind != Kind::Unit) {
            t.name += " -> " + ret.name;
        }
        t.inner = std::make_shared<const TypeExpr>(std::move(ret));
        return t;
    }

    static TypeExpr generic(Position p, std::string b, std::vector<TypeExpr> type_args) {
        TypeExpr t;
        t.kind = Kind::Generic;
        t.pos = p;
        t.base = std::move(b);
        t.args = std::move(type_args);
        t.name = t.base + "<";
        for (std::size_t i = 0; i < t.args.size(); ++i) {
            if (i) t.name += ",";
            t.name += t.args[i].name;
        }
        t.name += ">";
        return t;
    }

    static TypeExpr optional(Position p, TypeExpr wrapped) {
        TypeExpr t;
        t.kind = Kind::Optional;
        t.pos = p;
        t.name = "Option<" + wrapped.name + ">";
        t.inner = std::make_shared<const TypeExpr>(std::move(wrapped));
        return t;
    }

    bool empty() const { return kind == Kind::Empty; }

    bool is_str_ref() const {
        return kind == Kind::Ref && !is_mut && inner &&
               inner->kind == Kind::Named && inner->base == "str";
    }

    bool is_live_handle_borrow() const {
        return kind == Kind::Ref && is_mut && inner &&
               inner->kind == Kind::Named && is_live_handle_name(inner->base);
    }

    bool is_shared_cell_ref() const {
        return kind == Kind::Ref && !is_mut && inner &&
               inner->kind == Kind::Generic && inner->base == "Cell" && inner->args.size() == 1;
    }

    bool is_mutable_slice() const { return kind == Kind::Slice && is_mut; }
    bool is_slice() const { return kind == Kind::Slice; }

    bool is_shared_structure_param() const {
        return kind == Kind::Ref && !is_str_ref() && !is_shared_cell_ref() && !is_live_handle_borrow();
    }

    int bracket_nesting_depth() const {
        switch (kind) {
        case Kind::Empty:
        case Kind::Unit:
        case Kind::Named:
            return 0;
        case Kind::Quantity:
            return 1;
        case Kind::Ref:
        case Kind::RawPtr:
            return inner ? inner->bracket_nesting_depth() : 0;
        case Kind::Slice:
        case Kind::Array:
        case Kind::Optional:
            return 1 + (inner ? inner->bracket_nesting_depth() : 0);
        case Kind::Tuple:
        case Kind::Generic: {
            int child = 0;
            for (const auto& a : args) child = std::max(child, a.bracket_nesting_depth());
            return 1 + child;
        }
        case Kind::FnPtr: {
            int child = inner ? inner->bracket_nesting_depth() : 0;
            for (const auto& a : args) child = std::max(child, a.bracket_nesting_depth());
            return 1 + child;
        }
        }
        return 0;
    }
};

struct PathGeneric {
    std::string base;           // e.g. "Vec", "Phi", "Point3", "Affine", "channel::bounded", "mod::foo"
    std::vector<TypeExpr> args; // parsed type arguments inside `::<...>`
    std::string rest;           // trailing path segments after `>`, e.g. "::new", "::bounded", "::flip_xy", or ""
};

struct Statement;
struct Function;

struct FieldName {
    Position pos;
    std::string name;
};

enum class VariantForm { Unit, Tuple, Record };

struct PatternField;

struct Pattern {
    enum class Kind { Wildcard, Boolean, Integer, Char, Variant, Binding, String, JobPriority, RoundingMode, Tuple };
    Kind kind;
    Position pos;
    std::int32_t lo = 0, hi = 0; // 양 끝을 포함하는 범위이며, false와 true는 0과 1이다.
    std::string path{}; // 한정된 변형 또는 값 전체 바인딩의 이름이다.
    Position variant_pos{};
    VariantForm form = VariantForm::Unit;
    std::vector<PatternField> fields; // 여기서는 PatternField가 불완전한 타입이다. 생략하면 빈 벡터로 초기화한다.
    bool rest = false; // 레코드 패턴 안의 '..'이다.
    std::string literal{}; // 문자열 패턴을 디코딩한 바이트이며, 내장된 NUL도 포함한다.
    std::optional<Position> unit_payload{}; // 명시한 `()`이며, 런타임 슬롯은 없다.
    bool contextual_none = false; // 조건·페이로드의 맨이름 None은 Option에서만 변형이다.

    bool tests_value() const { return kind != Kind::Wildcard && kind != Kind::Binding && kind != Kind::Tuple; }
};

struct PatternField {
    FieldName field;   // 이름 있는 필드이며, 튜플 슬롯이면 비어 있다.
    Pattern pattern;
};

struct MatchArm {
    std::vector<Pattern> patterns;
    std::optional<std::size_t> guard; // match 식의 args를 가리키는 인덱스다.
    std::size_t value;
};

struct Parameter {
    Position pos;
    std::string name;
    TypeExpr type;
    bool exported = false; // 구조체 필드는 내보낼 수 있다.
};

struct Expr {
    enum class Kind {
        Number, String, Char, CodeLiteral, Unit, Name, Format, Call, Method, Unary, Binary, Cast,
        Boolean, // text는 정확히 "true" 또는 "false"이고, pos는 키워드 위치다.
        If,      // args = 조건, 그다음 Block, 선택적 else(Block 또는 중첩된 If)이며, pos는 'if' 위치다.
        Match,   // args[0]은 대상이고, 그 뒤에 가드와 값이 소스 순서대로 온다.
        IfLet,   // match 갈래는 두 개로, 작성된 패턴과 대체 갈래(생략하면 빈 블록)이다.
        Block,   // 문장은 body에 있고, pos는 여는 중괄호 위치다.
        Array,   // [a, b, ...]; args는 원소들(없을 수도 있음)이고, pos는 '[' 위치다.
        Repeat,  // [value; N]; args = 초기화 식, text = 리터럴 길이 숫자이며, pos는 '[' 위치다.
        Index,   // receiver[index]; args = receiver, index이며, pos는 여는 '[' 위치다.
        Construct, // text는 구조체 이름이고, 필드와 초기화 인자는 소스 순서를 따른다.
        Tuple,     // 익명 레코드의 원소는 args에 소스 순서대로 있다.
        Field,     // text는 필드 이름이고, args[0]은 수신자다.
        Await,     // operand.await; args[0]은 피연산자이고, pos는 'await' 위치다.
        Scope,     // task::scope(async |text| block); args[0]은 Block이고, pos는 'task' 위치다.
        Timeout,   // task::timeout_at(deadline, async |text| block); text = 바인더 이름,
                   // args[0] = 절대 i32 마감 시각, args[1] = Block이며, pos는 'task' 위치다.
        While,     // args = 조건, Block이며, 갈래는 없고, pos는 'while' 위치다.
        WhileLet,  // args = 대상, Block이며, 갈래는 하나(작성된 패턴, 가드 없음, 값 1)이고,
                   // pos는 'while' 위치다.
        For,       // for pattern in iterable block: args = iterable, Block이며, 갈래는 하나(작성된
                   // 패턴, 가드 없음, 값 1)이고, pos는 'for' 위치다.
        Loop,      // loop block: args = Block이며, 조건과 갈래가 없고, pos는 'loop' 위치다.
        Break,     // args는 비었거나 `break 값`의 값 식 하나이고, text는 없으며, pos는 'break' 위치다.
                   // 루프 안에서의 적법성과 값을 받는 `loop`인지는 나중에 검사한다.
        Continue,  // args와 text가 없고, pos는 'continue' 위치다. 루프 안에서의 적법성은 나중에 검사한다.
        Return,    // args는 생략하거나 반환할 식 하나를 담고, pos는 'return' 위치다.
        Assign,    // args = 대상, 값이며, text = 작성된 그대로의 "=", "+=", "-=", "*=", "/=" 또는 "%="이다
                   // (복합 형태는 풀어 쓰지 않는다). pos는 연산자 위치다. 검사기가
                   // 대상을 검증하며, 대입 자체의 값은 unit이다.
        Range,     // lower..upper 또는 lower..=upper: args = lower, upper(둘 다 항상 존재한다)이고,
                   // text는 정확히 ".." 또는 "..="이며, pos는 연산자 위치다. 결합성이 없고
                   // '||'보다 우선순위가 낮다. 원소 타입(Range<i32>)은 검사기가 결정한다.
        Closure,     // params와 body를 가진 일반 동기 클로저다.
        MoveClosure, // params와 body를 가진 지역 소유 캡처 클로저다.
        Propagate, // args[0]은 Result이며, Err이면 이 함수에서 반환한다.
        Coalesce,  // args[0]은 Option이며, None이면 args[1]을 평가한다.
        OptionalChain, // args[0]의 페이로드로 args[1]의 연속 후위를 평가한다.
        ChainValue, // 체인에서 꺼낸 임시 수신자다.
        AsyncMove, // body를 실행할 때 쓸 소유 퓨처를 만든다.
    };
    Kind kind;
    Position pos;
    std::string text; // 숫자 표기, 디코딩된 문자열, 경로, 메서드, 연산자 또는 캐스트 타입이다.
    std::string unit; // 단위가 붙은 숫자이면 대괄호 안의 내용이다.
    std::vector<Expr> args; // 메서드 수신자가 먼저 온다. Format은 텍스트 조각과 구멍을 순서대로 담는다.
    int height = 1; // 트리 높이(잎 = 1)이며, 파서가 유지하고 한도를 둔다.
    std::vector<Statement> body; // 블록이나 클로저의 문장이다.
    std::vector<FieldName> fields; // 이름 있는 초기화 식이다(Kind::Construct에만 해당).
    std::vector<MatchArm> arms; // Match, IfLet, WhileLet, For에 쓴다.
    std::vector<Parameter> params{}; // 클로저의 매개변수다.
    bool implicit_else = false; // 실패 블록을 작성하지 않은 IfLet은 불일치 시 void를 낸다.
    std::vector<FieldName> argument_labels{}; // Call/Method의 args와 대응한다. 위치 인자의 이름은 비어 있다.
    std::optional<Position> omitted_block{}; // 문서에서만 빈 블록으로 검사한다.
    TypeExpr closure_result{}; // 일반 클로저에서 명시한 결과 타입이다.
    bool closure_invocation = false; // 즉시 호출한 클로저는 Call의 params와 body에 남는다.
    bool closure_async = false;
    std::optional<Position> task_binder_block{}; // async |name| { ... } 위치다.
    std::optional<Position> for_await{}; // For의 암묵적 중단 지점이다.
    std::optional<Position> update_base{}; // Construct의 '..' 위치이며, 기반 식은 args의 마지막이다.
    std::optional<TypeExpr> method_type_argument{};
    std::vector<TypeExpr> extra_method_type_arguments{};
    std::shared_ptr<const TypeExpr> cast_type{};
    std::shared_ptr<const PathGeneric> path_generic{};
    bool is_unsafe = false;                // unsafe { ... } 블록 식이다.
    std::string safety_rationale{};        // #[safety("...")] 근거 문자열이다.
    std::optional<std::int64_t> loop_bound{}; // #[bounded(N)] 반복 상한이다.
    std::uint32_t char_value = 0; // Char 리터럴의 유니코드 스칼라 값이다.
    bool range_open_start = false; // `..hi` 또는 `..` 슬라이스 범위에서 하한을 생략했다.
    bool range_open_end = false;   // `lo..` 또는 `..` 슬라이스 범위에서 상한을 생략했다.
    bool indirect_call = false;    // `(expr)(args)` / `arr[i](args)` indirect function-pointer call (`args[0]` is callee).
};

struct PlaintextAllow {
    Position pos{};
    std::string risk;
    std::string phi;
    std::string reason;
    bool has_risk = false;
    bool has_phi = false;
    bool has_reason = false;
};

struct RangeTypeDeclaration {
    TypeExpr base;
    Expr interval; // Range: 두 경계 식과 '..' 또는 '..='이다.
};

struct Statement {
    enum class Kind { Let, Expression, Return, Tail, LetElse, LocalStructure, LocalFunction };
    Kind kind;
    Position pos;
    std::string name;
    TypeExpr annotation; // 추론된 바인딩이면 비어 있다.
    std::vector<Expr> values; // LetElse: 대상, 그다음 선택적 실패 블록이다.
    std::vector<Pattern> patterns{}; // LetElse에만 해당하며, else 없는 let은 반박 불가능해야 한다.
    bool is_mutable = false; // 'var'로 작성한 Let 또는 LetElse이며, 바인딩하는 모든 이름이 가변이다.
    bool is_const = false;   // 컴파일 타임에 평가하는 지역 선언이다.
    std::optional<Position> omitted_structure_body{};
    std::shared_ptr<const Function> function{};
    std::optional<RangeTypeDeclaration> range_type{};
    std::optional<TypeExpr> type_alias{};
    Position name_pos{};
    std::optional<PlaintextAllow> plaintext_allow{};
};

struct Contract {
    enum class Kind { Pre, Post };
    Kind kind;
    Position pos;        // 'pre' / 'post' 키워드의 위치다.
    std::string binding; // 선택적인 post 바인더 이름이며, 없으면 비어 있다(Pre에서는 항상 비어 있다).
    Expr predicate;
};

struct Function {
    Position pos;
    std::string name;
    std::vector<Parameter> params;
    TypeExpr result; // 생략하면 "void"이다.
    std::vector<Statement> body;
    std::vector<Contract> contracts; // 선언 순서를 따른다.
    bool is_async = false;           // 'async fn'으로 선언되었다.
    bool exported = false;
    bool is_test = false;            // 최상위 #[test] 진입점이다.
    bool is_test_only = false;       // 제품 코드와 릴리스 바이너리에서 제외되는 #[test_only] 항목이다.
    bool is_init = false;            // #[init] 초기화 단계 함수 (Class C 동적 할당 허용)
    TraceLinks trace;
    // 기본식은 독립된 검사 문맥을 갖고 소스에서 함수처럼 부를 수 있는 이름은 없다.
    std::vector<std::shared_ptr<const Function>> defaults{};
    bool parameter_default = false;
    std::optional<Position> omitted_body{}; // 문서의 시그니처 검사 전용이다.
    bool local = false;
    bool owned_future_body = false;
    bool annotated_move_closure = false;
    std::string associated_type{}; // 구조체 안에서 선언한 연관 함수의 명목 타입이다.
    std::string associated_receiver_type{}; // impl 블록의 구체적 또는 매개변수화된 수신자 타입 표기다.
    std::vector<TypeExpr> associated_receiver_type_args{};
    std::optional<FieldName> type_parameter{};
    std::optional<FieldName> type_bound{};
    std::vector<TypeExpr> fn_bound_args{};
    std::vector<FieldName> extra_type_parameters{};
    std::vector<std::optional<FieldName>> extra_type_bounds{};
    bool uses_receiver_type_parameter = false;
    bool is_constexpr = false;

    std::vector<FieldName> all_type_parameters() const {
        std::vector<FieldName> out;
        if (type_parameter) out.push_back(*type_parameter);
        out.insert(out.end(), extra_type_parameters.begin(), extra_type_parameters.end());
        return out;
    }

    std::vector<std::optional<FieldName>> all_type_bounds() const {
        std::vector<std::optional<FieldName>> out;
        if (type_parameter) out.push_back(type_bound);
        out.insert(out.end(), extra_type_bounds.begin(), extra_type_bounds.end());
        return out;
    }

    bool has_receiver() const {
        return !associated_type.empty() && !params.empty() && params.front().name == "self";
    }

    bool mutable_receiver() const {
        return has_receiver() && params.front().type.kind == TypeExpr::Kind::Ref && params.front().type.is_mut;
    }
    bool borrowed_receiver() const {
        return has_receiver() && params.front().type.kind == TypeExpr::Kind::Ref;
    }

    const Expr& default_expression() const { return body.front().values.front(); }
};

struct EnumVariant {
    FieldName name;
    VariantForm form = VariantForm::Unit;
    std::vector<Parameter> fields;
};

struct Structure {
    Position pos;
    std::string name;
    std::vector<Parameter> fields;
    std::optional<Function> destructor; // ~Name이며, 타입이 Name인 암시적 self 매개변수를 가진다.
    bool exported = false;
    // 열거형은 구조체와 같은 명목 집합체 이름 공간과 이동 의미론을 공유한다.
    std::optional<std::vector<EnumVariant>> variants;
    bool marker = false; // `struct Name;`는 선언으로 식별하는 좌표계 마커다.
    std::optional<Position> omitted_body{};
    std::optional<FieldName> type_parameter{};
    std::vector<FieldName> extra_type_parameters{};
    std::optional<RangeTypeDeclaration> range_type{};
    std::optional<TypeExpr> type_alias{};
    std::vector<FieldName> derives{};
    bool repr_c = false;
    std::optional<Position> repr_pos{};
    bool is_test_only = false;

    std::vector<FieldName> all_type_parameters() const {
        std::vector<FieldName> out;
        if (type_parameter) out.push_back(*type_parameter);
        out.insert(out.end(), extra_type_parameters.begin(), extra_type_parameters.end());
        return out;
    }
};

struct ReloadPoint {
    std::uint64_t task;
    std::uint32_t revision; // 편집 시점의 프레임 리비전이다.
    Position position;      // 단일 소스(v1)에서 file은 늘 0이고, 연결한 프로그램(v2)은 그 프레임이 실행하던 파일 번호다.
    // 이 리로드가 게시한 판(교체 지점 i이면 판 i + 2)의 결합 식별값(modules::digest)과 파일 번호 순서의 원래 바이트
    // SHA-256이다. 단일 소스(v1)는 파일이 하나이므로 둘이 같은 값이며 기록에는 해시 하나만 담는다(순번 표지 128 기록).
    // 순번 없는 이전 판의 v1 교체 지점에서는 비어 있다. 소스 원문은 담지 않는다.
    std::string identity{};
    std::vector<std::string> digests{};
    // 리로드를 적용한 정지의 실행 순번이다. 프로그램을 시작한 뒤 MIR VM이 디버거의 site·panic·data_change 콜백을 부른
    // 누적 횟수(모든 태스크 합산, 그 정지 포함)이며 첫 go 전의 리로드는 0이다(mir.hpp의 DebugSite::sequence).
    // 같은 정지에서 연속 적용한 리로드는 같은 값이다. 표지 128 기록(v1·v2)에만 담는다.
    std::uint64_t sequence = 0;
};

// 끝나기 전에 멈춘 MIR 디버그 세션(debug --record의 중단 기록)이 끝난 자리다. 중단 기록(v1·v2)에 담는다. v1의 파일 번호는 0이다.
//   Start  첫 go 전에 끝났다(프로그램을 시작하지 않았다). 나머지 필드는 0이다.
//   Site·Panic·Data  그 정지(디버거의 site·panic·data_change 콜백)에서 끝났다. 터미널의 q·명령 EOF, 편집기 명령 채널의
//          EOF처럼 사용자가 본 정지이거나, 이벤트 채널이 닫힌 뒤 처음 온 정지다. 그 콜백이 하는 일(패닉의 정리 등)은 하지 않았다.
//   Input  프로그램이 표준 입력을 기다리는 동안(io::read_line) 편집기 명령 채널이 닫혔다. 소비한 입력을 다 읽은 뒤 한 바이트를
//          더 요구한 순간이다. 위치는 그 읽기 명령이다.
// sequence는 그 정지의 실행 순번(ReloadPoint::sequence와 같다)이고 Input은 그때까지의 정지 수다. task·revision·position은
// 정지(Input은 읽기)의 태스크·프레임 리비전·파일 번호와 행·열이다. events는 끝난 때까지 관찰한 스케줄 사건 수다(세션을 끝낸
// 뒤의 되감기가 남긴 사건은 세지 않는다).
struct SessionEnd {
    enum class Kind : std::uint8_t { Start = 0, Site = 1, Panic = 2, Data = 3, Input = 4 };
    Kind kind = Kind::Start;
    std::uint64_t sequence = 0;
    std::uint64_t task = 0;
    std::uint32_t revision = 0;
    Position position{0, 0};
    std::uint32_t events = 0;
    bool operator==(const SessionEnd&) const = default;
};

struct Reexport {
    FieldName member;
    FieldName alias;

    const FieldName& binding() const { return alias.name.empty() ? member : alias; }
};

struct Import {
    std::string name;
    std::string alias;
    Position pos{};
    Position alias_pos{};
    std::vector<Reexport> reexports{};
    std::vector<Reexport> selections{}; // 이 파일에서만 쓰는 이름이다.
    bool wildcard = false;
    Position member_pos{}; // 점 경로의 마지막 이름이다.

    bool selective() const { return wildcard || !selections.empty(); }

    std::string_view qualifier() const {
        if (!alias.empty()) return alias;
        const auto dot = name.rfind('.');
        return std::string_view(name).substr(dot == std::string::npos ? 0 : dot + 1);
    }
};

struct DocModule {
    std::string path;
    bool public_child = false;
};
using DocModules = std::map<std::string, DocModule, std::less<>>;

struct LinkedExport {
    enum class Kind { Function, Type, Module, Constant };
    Kind kind;
    std::uint32_t owner;
    std::string member;
    std::uint32_t via;
    FieldName imported;
    Position binding;

    // 선언을 옮기면 탐색 위치가 바뀌어도 연결 인터페이스는 그대로다.
    bool operator==(const LinkedExport& that) const {
        return kind == that.kind && owner == that.owner && member == that.member &&
               via == that.via && imported.name == that.imported.name;
    }
};

// 연결한 프로그램에서 소스 하나가 직접 가져온 로컬 모듈이다. 번호는 Position::file과 같다.
struct LinkedModule {
    std::string name;                              // 소스가 선언한 모듈 이름이다.
    std::map<std::string, std::uint32_t> imports;  // import 한정자 → 모듈 번호
    std::map<std::string, LinkedExport> reexports{};
    std::map<std::string, LinkedExport> selections{};
    bool document_fixture = false;
    std::optional<char> safety_class = std::nullopt;
    bool hal_approved = false;
    Position hal_approved_pos{};
};

struct Constant {
    std::string name;
    Position pos; // 이름의 위치.
    TypeExpr type;
    std::optional<Expr> initializer; // 명시 등록된 문서 모듈의 불투명 선언만 비어 있다.
    bool exported = false;
    bool is_test_only = false;
};

struct ConceptMethod {
    std::string name;
    Position pos{};
    std::string receiver; // "", "self", "&self", "&mut self"
    std::vector<Parameter> params;
    TypeExpr result;
};

struct ConceptDecl {
    std::string name;
    Position pos{};
    std::vector<FieldName> associated_types;
    std::vector<ConceptMethod> methods;
    bool exported = false;
    bool is_test_only = false;
};

struct ImplDecl {
    std::string concept_name;
    Position concept_pos{};
    std::vector<FieldName> type_parameters{};
    std::string target_type;
    std::vector<TypeExpr> target_type_args{};
    Position target_pos{};
    Position pos{};
    std::vector<std::pair<FieldName, TypeExpr>> associated_types;
    std::vector<std::string> method_names; // program.functions에 target::name으로 등록된 메서드 이름들
    std::vector<Position> method_positions;
};

struct ExternFunction {
    std::string name;
    Position pos{};
    std::string abi;
    std::vector<Parameter> params;
    TypeExpr result;
    bool exported = false;
    bool is_test_only = false;
};

struct Program {
    std::vector<Function> functions;
    std::vector<Structure> structures;
    std::vector<Constant> constants;
    std::vector<ConceptDecl> concepts;
    std::vector<ImplDecl> impls;
    std::vector<ExternFunction> extern_functions;
    std::string module_name;
    std::vector<Import> imports;
    Position module_pos{};                // 모듈 이름의 첫 성분 위치다.
    std::optional<char> safety_class = std::nullopt;     // #![safety_class(A|B|C)]
    Position safety_class_pos{};
    bool hal_approved = false;                           // #![hal_approved] (Class C HAL only, CL-18)
    Position hal_approved_pos{};
    // 모듈 로더가 채운다. 비어 있으면 로컬 import를 따라가지 않은 단일 소스다. 채워져 있으면
    // functions와 structures에 시작 소스(0번)의 선언이 먼저 오고, 가져온 모듈의 선언이 번호 순서로 뒤따른다.
    std::vector<LinkedModule> modules;
    std::optional<std::uint32_t> doc_prelude;
    std::optional<std::uint32_t> standard_geometry; // 연결 표의 내장 선언이며 물리 소스 목록에는 없다.
    bool standard_geometry_only = false;            // 파일 import는 원문에 남아 있으며 연결하지 않았다.
    std::map<std::string, std::string> pinned_data_contents{}; // 매니페스트에서 해시 검증된 컴파일 타임 데이터 [CL-40]
};

// std와 med로 시작하는 import는 내장·의료 라이브러리 이름이다. 시제품은 이 이름을 파일에서 찾지 않는다.
inline bool is_library_import(std::string_view name) {
    const auto root = name.substr(0, name.find('.'));
    return root == "std" || root == "med";
}

inline constexpr std::string_view standard_geometry_module = "med.geometry";

inline bool is_builtin_namespace(std::string_view qualifier) {
    if (qualifier == "bytes" || qualifier == "tcp" || qualifier == "file" || qualifier == "term") return true;
    for (std::string_view name : {"io", "log", "trace", "dev", "channel", "time", "text", "task", "RoundingMode", "AtomicI32", "Cel",
                                  "DegF", "Phi", "Point3", "Affine", "loinc", "snomed", "kcd8", "kcd9"})
        if (qualifier == name) return true;
    return false;
}

inline bool is_comparison(std::string_view op) {
    return op == "==" || op == "!=" || op == "<" || op == ">" || op == "<=" || op == ">=";
}

inline std::string field_key(const std::string& name) {
    if (!name.starts_with('0')) return name;
    const auto first = name.find_first_not_of('0');
    return first == std::string::npos ? "0" : name.substr(first);
}

inline bool is_short_circuit(std::string_view op) {
    return op == "&&" || op == "||";
}

// Expr::Kind::Range 노드의 text이며, "..="는 상한을 포함한다.
inline bool is_range_operator(std::string_view op) {
    return op == ".." || op == "..=";
}

inline bool is_inclusive_range(std::string_view op) {
    return op == "..=";
}

inline char stricter_safety_class(std::optional<char> a, std::optional<char> b) {
    auto rank = [](std::optional<char> c) { return c == 'C' ? 3 : c == 'B' ? 2 : c == 'A' ? 1 : 0; };
    const int ra = rank(a), rb = rank(b);
    const int r = ra >= rb ? ra : rb;
    return r == 3 ? 'C' : r == 2 ? 'B' : r == 1 ? 'A' : 0;
}

enum class EntryKind : std::uint8_t { Unit, I32, Checked };

struct EntryOutcome {
    EntryKind kind = EntryKind::Unit;
    int value = 0; // i32 반환값 또는 Checked의 0(Ok)/1(Err).
    int status() const { return kind == EntryKind::Checked ? value : 0; }
    auto operator<=>(const EntryOutcome&) const = default;
};

// 협력형 태스크 런타임의 스케줄링 옵션이며, 드라이버가 소유한다.
struct RunOptions {
    bool child_first = false;            // 생성된 자식을 부모를 재개하기 전에 실행한다.
    std::ostream* task_trace = nullptr;  // 선택적인 스케줄러 추적 싱크다.
    bool newest_first = false;           // 새로 생성된 자식을 더 오래된 준비 태스크보다 앞에 넣는다.
    std::ostream* result_trace = nullptr; // 패닉 없이 돌아온 진입점의 선택적 결과 추적이다.
    coop::ScheduleRun* choices = nullptr; // 협력형 스케줄링 지점에서 선택적으로 탐색하거나 재생한다.
    coop::ScheduleTape* tape = nullptr;    // 실제 디스패치와 시계 점프를 관찰하거나 재생한다.
    std::istream* input = nullptr;        // 이번 실행의 고정 입력이다. 없으면 프로그램 stdin을 사용한다.
    std::function<void()> before_input;   // MIR의 읽기마다 호출한다. 재생에서 입력 경계를 되살린다.
    const replay::Fingerprint* fingerprint = nullptr; // 검사된 네이티브 재생에 포함되는 식별 정보다.
    unsigned job_workers = 0;             // 0이면 단일 태스크 참조 실행기를 선택한다.
    std::ostream* job_stats = nullptr;    // 선택적인 네이티브 풀 측정값으로, 코디네이터가 기록한다.
    WorkerPriorities worker_priorities{}; // 비어 있으면 원래의 공유 디스패치 큐를 선택한다.
    bool debug_show_strings = false;      // MIR 디버거에서 PHI가 아닌 str/String 표시를 허용한다.
    std::string debug_show_strings_reason; // --show-strings 감사 사유(CL-46).
    bool precise = false;                 // MIR 정밀 모드(CL-16/CL-25/CL-48): UB 검출, 동적 PHI 추적, 시간 여행 디버깅.
    std::shared_ptr<void> precise_timeline; // mir::debug --precise 세션이 리와인드 간 공유하는 PrecisionTimeline.
};

inline bool select_schedule(std::string_view order, RunOptions& options) {
    if (order != "receiver-first" && order != "sender-first" && order != "deadline-first" &&
        order != "store-first" && order != "load-first") return false;
    options.child_first = order == "sender-first";
    options.newest_first = order == "load-first";
    return true;
}

inline bool is_reserved_builtin_type_name(std::string_view name) {
    for (std::string_view b : {"void", "f64", "f32", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64",
                               "usize", "bool", "char", "str", "String", "PatientId", "Point3", "Affine",
                               "Phi", "AtomicI32", "Bytes", "TcpListener", "TcpStream", "Terminal", "StrMap",
                               "RoundingMode", "LockError", "Mutex", "MutexGuard", "RwLock",
                               "RwLockReadGuard", "RwLockWriteGuard"}) {
        if (b == name) return true;
    }
    return false;
}

inline bool is_reserved_keyword(std::string_view word) {
    static constexpr std::string_view kReserved[] = {
        "module", "import", "fn",     "export", "let",    "var", "return", "as",
        "if",     "else",   "while",  "for",    "loop",   "match",  "mut",
        "true",   "false",  "struct", "enum",   "impl",   "pub",    "use",
        "const",  "constexpr", "static", "break",  "continue", "self", "Self",   "type",
        "where",  "in",     "trait",  "unsafe", "async",  "await",  "move",
        "ref",    "dyn",    "crate",  "super",  "extern",
    };
    for (std::string_view r : kReserved) {
        if (r == word) return true;
    }
    return false;
}

inline bool is_unsupported_primitive_name(std::string_view word) {
    static constexpr std::string_view kNames[] = {
        "i128", "isize", "u128",
    };
    for (std::string_view n : kNames) {
        if (n == word) return true;
    }
    return false;
}

inline bool is_reserved_keyword_or_unsupported_primitive(std::string_view word) {
    return is_reserved_keyword(word) || is_unsupported_primitive_name(word);
}

inline bool is_reserved_generic_struct_name(std::string_view name) {
    if (is_reserved_builtin_type_name(name)) return true;
    for (std::string_view g : {"Cell", "Channel", "Range", "Result", "Option", "Arc", "Vec"}) {
        if (g == name) return true;
    }
    return false;
}

inline bool is_reserved_type_parameter_name(std::string_view name) {
    return is_reserved_generic_struct_name(name) || is_live_handle_name(name) || name == "_" || name == "Error";
}

inline bool is_reserved_selection_name(std::string_view name) {
    if (is_builtin_namespace(name) || is_live_handle_name(name)) return true;
    for (std::string_view r : {"void", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "usize",
                               "f64", "f32", "bool", "char", "str", "String", "PatientId", "assert"}) {
        if (r == name) return true;
    }
    return false;
}

Program parse(std::string_view source);
// 연결할 모듈 소스를 파싱한다. 모든 위치에 소스 번호 file을 기록한다.
Program parse(std::string_view source, std::uint32_t file, bool doc_omissions = false,
              const DocModules* doc_modules = nullptr, bool doc_constants = false);
// 편집기 검사: 유효한 소스에서는 parse()와 같은 Program을 반환한다. 그렇지 않으면 최대 `limit`개의
// 진단을 소스 순서대로 덧붙이며, 첫 진단은 parse()가 던지는 것이고, 다음 문장·import·선언에서
// 재개한다. 진단과 함께 반환된 Program은 분석하면 안 된다.
// doc_omissions는 문서 라이브러리 검사에 사용할 Program에 생략 표시를 보존한다.
Program parse_for_check(std::string_view source, std::vector<Diagnostic>& diagnostics, std::size_t limit,
                        bool doc_omissions = false, const DocModules* doc_modules = nullptr);
Expr parse_expression(std::string_view source); // 디버거 조건에서 쓰는 하나의 완전한 식이다.
TypeExpr parse_type_expr(std::string_view source);
Statement parse_repl_cell(std::string_view source);
void check(const Program& program, bool require_main = true, std::optional<char> safety_class = std::nullopt);
void execute(const Program& program, std::ostream& out); // main을 실행하기 전에 모든 함수를 검사한다.
void execute(const Program& program, std::ostream& out, std::ostream& audit);
void execute(const Program& program, std::ostream& out, std::ostream& audit, RunOptions options);

} // namespace salus
