#pragma once

#include "integer_unit_convert.hpp"
#include "ownership.hpp"
#include "live_io.hpp"
#include "syntax.hpp"
#include "units.hpp"

#include <compare>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace salus::detail {

struct CoordinateMarker {
    std::string qualified_name;
    std::string name;
    std::uint32_t file;
    bool local = false;
};

using MarkerIdentities = std::map<std::string, std::shared_ptr<const CoordinateMarker>>;

struct Frame {
    enum Builtin { Lps, Ras };
    Builtin builtin = Lps;
    std::shared_ptr<const CoordinateMarker> marker;

    Frame(Builtin value) : builtin(value) {}
    explicit Frame(std::shared_ptr<const CoordinateMarker> declaration) : marker(std::move(declaration)) {}
    bool operator==(const Frame& other) const {
        // 네이티브 REPL 셀마다 검사기를 새로 만들지만, 값의 타입은 다음 셀로 이어진다.
        if (marker && other.marker) {
            if (marker->local || other.marker->local) return marker == other.marker;
            return marker->qualified_name == other.marker->qualified_name;
        }
        return !marker && !other.marker && builtin == other.builtin;
    }
};

// Int32는 부호 있는 32비트 정수다. 단위 표기는 타입의 일부이고 f64로 암시적으로 변환되지 않는다.
// Channel은 유한 용량 Channel<i32>의 불투명하고 공유 가능한 핸들이다. TaskScope는
// task::scope 바인더의 타입이며, 이를 명명하는 타입 표기는 없다.
// Atomic은 공유되는 순차 일관 i32 셀(AtomicI32)의 불투명한 Copy 핸들이다.
// 복사본과 복제본은 같은 셀을 공유한다.
enum class Kind { Void, Never, Number, Int32, Bool, Text, Point, Affine, Phi, Secret, PatientId, Array, Slice, Struct,
                  Channel, TaskScope, Atomic, Cell, Closure, JobPriority, RoundingMode, Range, Bytes, TcpListener, TcpStream, Terminal, StrMap, UInt8, UInt16, UInt32, UInt64, USize, Int8, Int16, Int64, Char, RangeValue, Float32, LoincCode, SnomedCode, Kcd8Code, Kcd9Code, RawPtr, Ref, FnPtr, IntVar, FloatVar };

inline bool is_terminology_code(Kind kind) {
    return kind == Kind::LoincCode || kind == Kind::SnomedCode ||
           kind == Kind::Kcd8Code || kind == Kind::Kcd9Code;
}

using ::salus::Mutability;
using ::salus::BorrowKind;

struct TypeId {
    std::uint32_t raw = 0;

    constexpr bool valid() const noexcept { return raw != 0; }
    constexpr explicit operator bool() const noexcept { return raw != 0; }
    constexpr auto operator<=>(const TypeId&) const noexcept = default;
};

struct TypeIdHash {
    std::size_t operator()(TypeId id) const noexcept {
        return std::hash<std::uint32_t>{}(id.raw);
    }
};

struct TypeIdTupleHash {
    std::size_t operator()(const std::vector<TypeId>& ids) const noexcept;
};

enum class TypeCtor : std::uint8_t {
    Prim,
    Ref,
    Slice,
    RawPtr,
    Array,
    Tuple,
    FnPtr,
    Nominal,
    BuiltinWrapper,
    Closure,
};

enum class BuiltinWrapperKind : std::uint8_t {
    Phi,
    Secret,
    Box,
    Vec,
    Option,
    Result,
    Arc,
    Mutex,
    MutexGuard,
    RwLock,
    RwLockReadGuard,
    RwLockWriteGuard,
    Channel,
    Cell,
    OwnedFuture,
};

struct StructInfo;
struct ClosureInfo;
struct FnPtrSig;

// 같은 수치라도 단위·좌표계·배열 요소가 다르면 다른 타입이다. 분류값과 그에 딸린 정보를 함께 비교한다.
struct Type {
    Kind kind = Kind::Void;
    Unit unit;                  // 부동소수점과 부호 있는 정수에 쓰며 비어 있으면 무차원이다.
    // 부동소수점과 부호 있는 정수에서 양(quantity)이면 참이다. 즉 단위와 함께 작성되었거나(f64[1]과 0.25[1]
    // 포함) 그러한 값에서 유도된 경우다. 태그가 없는 순수 f64이면 거짓이며, 이 값의
    // 크기에는 척도가 없고 `as`로 어떤 단위든 그대로 붙일 수 있다.
    bool quantity = false;
    Frame frame = Frame::Lps;   // Point 프레임 또는 Affine 원본 프레임이다.
    Frame target = Frame::Lps;  // Affine 대상 프레임이다.
    std::shared_ptr<const Type> element; // Array/Slice/RawPtr/Ref/Wrapper 요소 타입이다.
    std::int32_t length = 0;             // Array 전용이다. 논리적 길이다.
    int rank = 0;                        // 별도의 let 바인딩에 걸쳐 추론된 배열 계층을 포함한다.
    const StructInfo* structure = nullptr;
    const ClosureInfo* closure = nullptr;
    std::shared_ptr<const FnPtrSig> fn_sig;
    bool owned_text = false;
    std::vector<TextLoan> text_loans{};
    Mutability mutability = Mutability::Shared; // Ref/Slice/RawPtr 가변성이다.
    std::uint32_t infer_var = 0;                // 함수 본문 스코프 IntVar/FloatVar 식별자(1-indexed)다.
    TypeId type_id{};                           // Analysis::types 정규화 ID다.

    bool is_ref() const noexcept { return kind == Kind::Ref; }
    bool is_numeric_var() const noexcept { return kind == Kind::IntVar || kind == Kind::FloatVar; }
    bool is_slice() const noexcept { return kind == Kind::Slice; }
    bool is_raw_ptr() const noexcept { return kind == Kind::RawPtr; }
    bool is_mut() const noexcept { return mutability == Mutability::Mutable; }

    BorrowKind borrow_kind() const noexcept {
        if (kind == Kind::Ref || kind == Kind::Slice) {
            return mutability == Mutability::Mutable ? BorrowKind::Mutable : BorrowKind::Shared;
        }
        return BorrowKind::None;
    }

    bool is_borrowed() const noexcept { return borrow_kind() != BorrowKind::None; }

    const Type& referent() const noexcept {
        return (kind == Kind::Ref && element) ? *element : *this;
    }

    bool is_text() const noexcept { return referent().kind == Kind::Text; }
    bool is_owned_text() const noexcept { return kind == Kind::Text && owned_text; }

    bool is_str_ref() const noexcept {
        return kind == Kind::Ref && mutability == Mutability::Shared &&
               element && element->kind == Kind::Text && !element->owned_text;
    }

    bool is_cell_ref() const noexcept {
        return kind == Kind::Ref && mutability == Mutability::Shared &&
               element && element->kind == Kind::Cell;
    }

    bool is_borrowed_value() const noexcept {
        return kind == Kind::Slice || (kind == Kind::Ref && !is_str_ref() && !is_cell_ref());
    }

    bool is_exclusive_borrow() const noexcept {
        return is_borrowed_value() && mutability == Mutability::Mutable;
    }

    bool is_mutable_slice() const noexcept {
        return kind == Kind::Slice && mutability == Mutability::Mutable;
    }

    bool is_mutable_ptr() const noexcept {
        return kind == Kind::RawPtr && mutability == Mutability::Mutable;
    }

    const StructInfo* struct_info() const noexcept {
        const Type& r = referent();
        return (r.kind == Kind::Struct || r.kind == Kind::RangeValue) ? r.structure : nullptr;
    }
};

struct FnPtrSig {
    std::vector<Type> params;
    Type result;
};

struct TypeNode {
    TypeCtor ctor = TypeCtor::Prim;
    Kind prim = Kind::Void;
    Unit unit{};
    bool quantity = false;
    bool owned_text = false;
    Frame frame = Frame::Lps;
    Frame target = Frame::Lps;
    Mutability mutability = Mutability::Shared;
    TypeId inner{};
    std::int32_t length = 0;
    int rank = 0;
    std::vector<TypeId> args{};
    BuiltinWrapperKind wrapper = BuiltinWrapperKind::Phi;
    const StructInfo* nominal = nullptr;
    bool is_range_value = false;
    bool is_inferred_result = false;
    const ClosureInfo* closure = nullptr;

    bool operator==(const TypeNode& other) const;
};

struct TypeNodeHash {
    std::size_t operator()(const TypeNode& node) const;
};

class TypeInterner {
public:
    TypeId intern(TypeNode node);

    TypeId prim(Kind kind, const Unit& unit = {}, bool quantity = false, bool owned_text = false,
                Frame frame = Frame::Lps, Frame target = Frame::Lps);
    TypeId ref(Mutability mutability, TypeId inner);
    TypeId slice(Mutability mutability, TypeId inner);
    TypeId raw_ptr(Mutability mutability, TypeId inner);
    TypeId array(TypeId elem, std::int32_t length, int rank = 0);
    TypeId tuple(std::vector<TypeId> elems, const StructInfo* nominal = nullptr);
    TypeId fn_ptr(std::vector<TypeId> params, TypeId result);
    TypeId nominal(const StructInfo* info, std::vector<TypeId> args = {}, bool is_range_value = false);
    TypeId builtin_wrapper(BuiltinWrapperKind kind, std::vector<TypeId> args,
                           const StructInfo* nominal = nullptr, bool is_inferred_result = false);
    TypeId closure(const ClosureInfo* info);
    TypeId intern_type(const Type& type);
    void truncate(std::size_t prev_size);

    const TypeNode* get(TypeId id) const noexcept {
        if (id.raw == 0 || id.raw > nodes_.size()) return nullptr;
        return &nodes_[id.raw - 1];
    }

    std::size_t size() const noexcept { return nodes_.size(); }

    bool is_ref(TypeId id) const noexcept {
        const TypeNode* n = get(id);
        return n && n->ctor == TypeCtor::Ref;
    }

    bool is_slice(TypeId id) const noexcept {
        const TypeNode* n = get(id);
        return n && n->ctor == TypeCtor::Slice;
    }

    bool is_raw_ptr(TypeId id) const noexcept {
        const TypeNode* n = get(id);
        return n && n->ctor == TypeCtor::RawPtr;
    }

    BorrowKind borrow_kind(TypeId id) const noexcept {
        const TypeNode* n = get(id);
        if (!n || (n->ctor != TypeCtor::Ref && n->ctor != TypeCtor::Slice)) return BorrowKind::None;
        return n->mutability == Mutability::Mutable ? BorrowKind::Mutable : BorrowKind::Shared;
    }

    TypeId peel_ref(TypeId id) const noexcept {
        const TypeNode* n = get(id);
        return (n && n->ctor == TypeCtor::Ref && n->inner) ? n->inner : id;
    }

private:
    std::deque<TypeNode> nodes_;
    std::unordered_map<TypeNode, TypeId, TypeNodeHash> index_;
};

struct FieldLayout {
    std::vector<Type> fields; // 선언 순서이며, 초기화 순서와 무관하다.
    std::unordered_map<std::string, std::size_t> field_indices;
};

struct VariantInfo : FieldLayout {
    const EnumVariant* decl = nullptr;
    std::int32_t tag = 0;
};

// 타입의 식별은 선언 하나(이 객체의 주소)다. 이름과 레이아웃이 같아도 다른 모듈의 선언이면 다른 타입이다.
template<class Scalar>
struct RangeBounds {
    Scalar lower;
    Scalar upper;
    bool inclusive;

    bool contains(Scalar value) const {
        return value >= lower && (inclusive ? value <= upper : value < upper);
    }
};

struct BoundedRange {
    Type base;
    std::variant<RangeBounds<std::int64_t>, RangeBounds<float>> bounds;
};

enum class SyncKind : std::uint8_t {
    None,
    Mutex,
    MutexGuard,
    RwLock,
    RwLockReadGuard,
    RwLockWriteGuard
};

struct NominalMeta {};

struct FrameMarkerMeta {
    std::shared_ptr<const CoordinateMarker> marker;
    std::optional<Frame::Builtin> standard_frame;
};

struct ResultMeta {
    enum class Mode : std::uint8_t { Inferred, Concrete } mode = Mode::Concrete;
};

struct OptionMeta {};
struct TupleMeta {};

struct VectorMeta {
    Type element;
};

struct ArcMeta {};

struct BoxMeta {};

struct SyncMeta {
    SyncKind kind = SyncKind::Mutex;
    Type payload;
};

struct OwnedFutureMeta {
    const ClosureInfo* closure = nullptr;
};

struct TypeAliasMeta {
    enum class State : std::uint8_t { Resolving, Resolved } state = State::Resolving;
    std::optional<Type> target{};
};

using StructMeta = std::variant<
    NominalMeta,
    FrameMarkerMeta,
    ResultMeta,
    OptionMeta,
    TupleMeta,
    VectorMeta,
    ArcMeta,
    BoxMeta,
    SyncMeta,
    OwnedFutureMeta,
    BoundedRange,
    TypeAliasMeta
>;

struct StructInfo : FieldLayout {
    const Structure* decl = nullptr;
    // 가져온 모듈(소스 번호가 0이 아닌 선언)의 모듈 이름이다. 진단이 정의 모듈을 구별해 쓰도록 남긴다.
    // 시작 소스의 선언은 비워 두며, 단일 파일 프로그램의 타입 표기는 예전과 같다.
    std::string module;
    std::optional<Type> type_argument; // 사용자 제네릭 구조체의 첫 번째 구체 타입 인자다.
    std::vector<Type> extra_type_arguments{};
    const Function* specialized_destructor = nullptr; // 제네릭 구조체 인스턴스의 특수화된 소멸자다.
    std::vector<VariantInfo> variants;
    std::unordered_map<std::string, std::size_t> variant_indices;
    std::vector<const Function*> destructors; // 자신의 소멸자와 도달 가능한 필드 소멸자다.
    bool protected_fields = false;
    bool repr_c = false;
    enum class State { New, Resolving, Ready } state = State::New;
    int depth = 0;
    StructMeta meta = NominalMeta{};

    bool is_nominal() const noexcept { return std::holds_alternative<NominalMeta>(meta); }
    bool is_builtin_or_special() const noexcept { return !is_nominal(); }

    const FrameMarkerMeta* frame_meta() const noexcept { return std::get_if<FrameMarkerMeta>(&meta); }
    std::shared_ptr<const CoordinateMarker> coordinate_marker() const noexcept {
        const auto* fm = frame_meta();
        return fm ? fm->marker : nullptr;
    }
    const CoordinateMarker* coordinate_marker_ptr() const noexcept {
        const auto* fm = frame_meta();
        return fm ? fm->marker.get() : nullptr;
    }
    std::optional<Frame::Builtin> standard_frame() const noexcept {
        const auto* fm = frame_meta();
        return fm ? fm->standard_frame : std::nullopt;
    }

    const ResultMeta* result_meta() const noexcept { return std::get_if<ResultMeta>(&meta); }
    bool is_result() const noexcept { return result_meta() != nullptr; }
    bool is_inferred_result() const noexcept {
        const auto* rm = result_meta();
        return rm && rm->mode == ResultMeta::Mode::Inferred;
    }
    bool is_concrete_result() const noexcept {
        const auto* rm = result_meta();
        return rm && rm->mode == ResultMeta::Mode::Concrete;
    }

    bool is_option() const noexcept { return std::holds_alternative<OptionMeta>(meta); }
    bool is_tuple() const noexcept { return std::holds_alternative<TupleMeta>(meta); }
    bool is_arc() const noexcept { return std::holds_alternative<ArcMeta>(meta); }
    bool is_box() const noexcept { return std::holds_alternative<BoxMeta>(meta); }

    const VectorMeta* vector_meta() const noexcept { return std::get_if<VectorMeta>(&meta); }
    const Type* vector_element() const noexcept {
        const auto* vm = vector_meta();
        return vm ? &vm->element : nullptr;
    }
    bool is_vector() const noexcept { return vector_meta() != nullptr; }

    const SyncMeta* sync_meta() const noexcept { return std::get_if<SyncMeta>(&meta); }
    SyncKind sync_kind() const noexcept {
        const auto* sm = sync_meta();
        return sm ? sm->kind : SyncKind::None;
    }
    const Type* sync_payload() const noexcept {
        const auto* sm = sync_meta();
        return sm ? &sm->payload : nullptr;
    }
    bool is_sync() const noexcept { return sync_meta() != nullptr; }

    const OwnedFutureMeta* owned_future_meta() const noexcept { return std::get_if<OwnedFutureMeta>(&meta); }
    const ClosureInfo* owned_future() const noexcept {
        const auto* om = owned_future_meta();
        return om ? om->closure : nullptr;
    }

    const BoundedRange* bounded_range() const noexcept { return std::get_if<BoundedRange>(&meta); }
    BoundedRange* bounded_range() noexcept { return std::get_if<BoundedRange>(&meta); }

    const TypeAliasMeta* alias_meta() const noexcept { return std::get_if<TypeAliasMeta>(&meta); }
    const Type* aliased_type() const noexcept {
        const auto* am = alias_meta();
        return (am && am->target) ? &*am->target : nullptr;
    }
    bool is_alias_resolving() const noexcept {
        const auto* am = alias_meta();
        return am && am->state == TypeAliasMeta::State::Resolving;
    }
    bool is_alias_resolved() const noexcept {
        const auto* am = alias_meta();
        return am && am->state == TypeAliasMeta::State::Resolved;
    }

    const Function* effective_destructor() const {
        if (specialized_destructor) return specialized_destructor;
        return decl && decl->destructor ? &*decl->destructor : nullptr;
    }

    std::vector<Type> all_type_arguments() const {
        std::vector<Type> out;
        if (type_argument) out.push_back(*type_argument);
        out.insert(out.end(), extra_type_arguments.begin(), extra_type_arguments.end());
        return out;
    }
};

inline Kind scalar_storage_kind(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::RangeValue ? r.structure->bounded_range()->base.kind : r.kind;
}

using StructTable = std::map<std::string, StructInfo>;

struct SyntheticStructure {
    Structure declaration;
    StructInfo info;
};

struct BuiltinEnum {
    Structure decl;
    StructInfo info;

    BuiltinEnum(std::string name, std::vector<std::pair<std::string, std::vector<Type>>> members,
                std::optional<ResultMeta::Mode> result_mode = std::nullopt);
};

// 내장 Result는 일반 명목 열거형과 같은 레이아웃·소유권 규칙을 사용한다.
Type checked_error_type();
Type parse_error_type();
Type lock_error_type();
Type checked_result_type(bool has_byte);
bool is_checked_result(const Type& type);
bool is_option(const Type& type);
bool is_unit_enum(const Type& type);
const Type& option_payload(const StructInfo& option);
bool is_unit_result(const Type& type);
bool is_main_result(const Type& type);
const Type& result_success_type(const StructInfo& result);
const Type& result_error_type(const StructInfo& result);

// SleepUntil(time::sleep_until(i32) => void)은 항상 Await의 피연산자다.
// ClockNow(time::now() => i32)는 동기적 시계 읽기다.
enum class Builtin { None, Println, LogInfo, TraceAudit, Assert, PhiNew, PointNew, AffineFlip,
                     ChannelBounded, SleepUntil, ClockNow, AtomicNew, CellNew,
                     // io::read_line() => str: UTF-8 입력 한 줄을 읽는 비순수 블로킹 읽기다.
                     ReadLine,
                     // 보호되지 않은 텍스트에 대한 순수 연산이다: text::field(str, str, i32) => str,
                     // text::field_count(str, str) => i32, text::byte_len(str) => i32 및
                     // text::contains_only(str, str) => bool.
                     TextField, TextFieldCount, TextByteLen, TextContainsOnly,
                     TextTrim, TextContains, TextStartsWith, TextEndsWith, TextReplace,
                     TextByteAt, TextSlice, TextIndexOf,
                     TextParseI32Ok, TextParseI32, TextParseI64Ok, TextParseI64, StringFrom,
                     // Cel::from_absolute(T) / DegF::from_absolute(T): 보호되지 않은 비율 온도 양(예: K, [degR])을
                     // 아핀 점으로 바꾸는 유일한 변환이다. ExprInfo::number와 ::offset이
                     // 정확한 변환 값을 담는다.
                     FromAbsolute, LiveIo, LiveDrop, TryFromU8, VecNew, ArcNew, BoxNew, DurationFromSeconds, BoundedRangeNew,
                     BoundedRangeFromStr, DevBreakpointIf, DevTrace, TaskSupervise, CodeParse,
                     MutexNew, RwLockNew,
                     PtrFromRef, PtrFromMut, PtrNull, PtrNullMut, SliceFromRawParts, SliceFromRawPartsMut,
                     SecretNew, PatientIdNew, PatientIdFromPhi, PhiAggregateCount, PhiAggregateSumI32 };

// ChannelSend / ChannelRecv는 항상 Await의 피연산자다. Spawn의 유일한
// 인수는 비동기 피호출자를 ExprInfo에 담은 사용자 Call이다. AtomicLoad /
// AtomicStore는 동기적인 순차 일관 연산이다.
enum class Method { None, Clone, Distance, Len, ChannelSend, ChannelRecv, Spawn, SpawnJob, NextJob,
                    AtomicLoad, AtomicStore, CellGet, CellSet, CellReplace, CellIntoInner,
                    Into, VecLen, VecPush, VecRemove, VecSwapRemove, VecRetain, ArcClone, BoxClone,
                    PtrCast, PtrIsNull,
                    FloatMin, FloatMax, FloatIsNan, FloatIsFinite, PhiReveal, PhiMap, PhiClone,
                    OptionMap, OptionIsSome, OptionIsNone, OptionUnwrapOr, OptionAndThen,
                    ResultMap, ResultMapOr, ResultIsOk, ResultIsErr, ResultUnwrapOr, ResultAndThen, ResultMapErr,
                    VecMap, VecFilter, VecIsEmpty, VecPop, VecClear, VecFold, VecAny, VecAll, VecClone, OptionClone,
                    SliceLen, SliceIsEmpty, SliceGet, SliceFirst, SliceLast,
                    CheckedConvert, RoundConvert, CheckedDiv,
                    MutexLock, MutexTryLock, MutexIsPoisoned, MutexClearPoison, MutexIntoInner,
                    RwLockRead, RwLockTryRead, RwLockWrite, RwLockTryWrite,
                    RwLockIsPoisoned, RwLockClearPoison, RwLockIntoInner,
                    GuardGet, GuardSet, GuardReplace,
                    SecretCtEq, SecretByteLen, SecretIsEmpty, SecretTryMlock,
                    PatientIdMatches, PatientIdIsEmpty, CodeAsStr };

struct ExprInfo {
    Type type;
    bool pattern_exhaustive = false;  // 반박 불가능한 조건부 패턴의 대상이다.
    bool mutable_binding = false;    // 이름이 재할당 가능한 지역 변수로 해석된다.
    bool parameter_default = false;
    bool forwards_mutable_borrow = false; // 이름으로 전달하는 &mut 인자다. 공유 매개변수로 전달할 때는 거짓이다.
    float number32 = 0.0f;           // 원문에서 binary32로 직접 읽은 값이다.
    double number = 1.0;              // 리터럴 값, 또는 숫자 캐스트 / FromAbsolute의 척도 계수다.
    double offset = 0.0;              // 숫자 캐스트 / FromAbsolute의 덧셈 오프셋이다(아핀 단위).
    std::uint64_t i64_scale = 1;        // i64 수량의 정확한 척도 계수 또는 범위 상한이다.
    std::int64_t i32_scale = 1;        // 정수 수량 캐스트의 정확한 척도 계수 또는 범위 상한이다.
    std::uint64_t unit_ratio_num = 1;  // 정수 단위 변환(checked_convert / round_convert) 분자다.
    std::uint64_t unit_ratio_den = 1;  // 정수 단위 변환 분모다.
    std::int32_t unit_ratio_overflow = 0; // RatioOverflow 값이다.
    Builtin builtin = Builtin::None;  // Call의 해석된 내장 함수다.
    live_io::Op live_op = live_io::Op::BytesNew;
    std::vector<bool> borrowed_args;
    std::vector<bool> exclusive_structure_args;
    std::vector<std::size_t> argument_slots; // 소스 인자 인덱스에서 매개변수 슬롯으로. 숨은 캡처는 별도다.
    std::vector<std::pair<std::size_t, const Function*>> default_arguments; // 생략한 슬롯과 선언에서 검사한 기본식이다.
    std::vector<std::size_t> excluded_text_sources{}; // 검사한 호출 결과의 대여 출처에서 제외한 인자 슬롯이다.
    std::size_t argument_slot(std::size_t source) const {
        return argument_slots.empty() ? source : argument_slots[source];
    }
    bool predicate_call = false;
    bool indirect_call = false;
    bool is_reborrow = false;
    bool ref_field_call = false;
    bool discarded_async_call = false; // 인자만 준비하고 async 본문은 실행하지 않는다.
    const ClosureInfo* closure = nullptr; // 지역 클로저 생성이나 호출이다.
    const Function* callee = nullptr; // Call의 해석된 사용자 함수다.
    std::string extern_callee{}; // Call의 해석된 extern "C" 함수 이름이다.
    const Function* secondary_callee = nullptr; // task::supervise 실패 통지 콜백 함수다.
    const Function* method_template = nullptr; // 특수화의 소스 선언이다.
    bool arc_receiver = false; // Arc 핸들에서 공유 수신자를 얻는다.
    std::uint8_t box_deref_depth = 0; // Field/Method 자동 역참조가 벗긴 Box 층 수다.
    const StructInfo* propagation_result = nullptr; // ?가 Err를 돌려줄 함수의 Result다.
    bool chain_lifted = false; // 같은 후위 연쇄에 Option 관문이 있다.
    bool chain_wraps = false;  // 이 관문에서 성공 값을 Option으로 감싼다.
    const VariantInfo* variant = nullptr; // 단위, 튜플 또는 이름 있는 열거형 생성자다.
    Method method = Method::None;     // Method 표현식의 해석된 메서드다.
    enum class SliceSource : std::uint8_t { None, Array, Vec, Slice } slice_source = SliceSource::None;
    bool slice_coercion = false;
    bool param_borrow = false;
    bool temp_array_slice = false;
    std::size_t field_index = 0;      // 필드 투영이다.
    std::vector<std::size_t> inherited_fields; // 구조체 갱신에서 기반 값으로부터 읽는 선언 순서의 필드다.
    std::vector<std::size_t> field_indices; // 소스 순서의 초기화자다.
    bool unit_result_argument = false; // 값 없는 Ok 인자도 효과를 평가한다.
    std::optional<std::int64_t> i64_literal;
    std::optional<std::int16_t> i16_literal;
    std::optional<std::int8_t> i8_literal;
    std::optional<std::uint32_t> char_literal;
    std::optional<float> f32_literal; // 컴파일할 때 검사를 마친 범위 값이다.
    std::optional<std::uint64_t> unsigned_literal;
    std::optional<std::int32_t> i32_literal; // 즉시 음수 리터럴의 부호를 포함한다.
    bool explicit_nonfinite = false; // 명시 특수값이나 그 값을 담은 모듈 상수다.
    const Constant* constant = nullptr;
    std::variant<std::monostate, double, float, bool, std::string> constant_scalar;
};

struct PatternStep {
    const VariantInfo* variant;
    std::size_t field;
    const StructInfo* tuple = nullptr;

    std::size_t slot() const { return field + (variant ? 1 : 0); }
    const Type& type() const { return variant ? variant->fields[field] : tuple->fields[field]; }
};

struct PatternBinding {
    std::string name;
    std::vector<PatternStep> path; // 검사 대상 전체를 바인딩하면 비어 있다.
    Type type;
};

struct PatternInfo {
    const VariantInfo* variant = nullptr;
    std::vector<PatternBinding> bindings;
    std::vector<std::size_t> fields; // 원문 순서로 나열한 페이로드 인덱스다.
    std::string_view builtin_owner{};
    const StructInfo* tuple = nullptr;
    Kind scalar_kind = Kind::Int32;
};

struct Signature {
    std::vector<Type> params;
    Type result;
    std::vector<TextLoan> returned_text{};
};

struct ClosureInfo {
    Function body;
    std::vector<MoveCapture> captures; // 숨은 매개변수는 첫 사용 순서다.
    SyntheticStructure environment; // 동기 호출과 콜백 인자가 공유하는 캡처 저장소다.
    std::optional<SyntheticStructure> future;
    Type future_result;
    CaptureAccess access = CaptureAccess::Read;
    bool is_phi_map = false;
};

struct GenericEnumKey {
    std::string payload_type;
    const StructInfo* payload_nominal;
    const CoordinateMarker* payload_frame;
    const CoordinateMarker* payload_target;
    const StructInfo* error_nominal;
    bool operator==(const GenericEnumKey&) const = default;
};

struct GenericEnumHash {
    std::size_t operator()(const GenericEnumKey& key) const;
};

struct MethodTypeBinding {
    std::string parameter;
    Type argument;
    std::vector<std::pair<std::string, Type>> extra{};

    const Type* find(std::string_view name) const {
        if (name == parameter) return &argument;
        for (const auto& [k, v] : extra) {
            if (k == name) return &v;
        }
        return nullptr;
    }
};

struct MethodInstance {
    const Function* origin;
    std::vector<TypeId> key;
    MethodTypeBinding binding;
    Function body;
    bool checking = true;
    bool failed = false;
};

struct MethodSpecKey {
    const Function* origin = nullptr;
    std::vector<TypeId> type_args;
    bool operator==(const MethodSpecKey&) const = default;
};

struct MethodSpecKeyHash {
    std::size_t operator()(const MethodSpecKey& key) const noexcept {
        std::size_t h = std::hash<const void*>{}(key.origin);
        h ^= TypeIdTupleHash{}(key.type_args) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};

struct TupleHash {
    std::size_t operator()(const std::vector<GenericEnumKey>& key) const;
};

// 검사 중 얻은 식·패턴·서명 정보를 AST 노드와 연결한다. 실행기와 MIR 변환기는 이 결정에서 같은 연산을 선택한다.
struct Analysis {
    TypeInterner types;
    std::vector<std::unique_ptr<Structure>> probe_dummy_decls;
    std::vector<std::unique_ptr<StructInfo>> probe_dummy_infos;
    StructTable structures;
    std::unordered_map<GenericEnumKey, BuiltinEnum, GenericEnumHash> explicit_results;
    std::unordered_map<GenericEnumKey, BuiltinEnum, GenericEnumHash> options;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> arcs;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> boxes;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> mutexes;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> mutex_guards;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> rwlocks;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> rwlock_read_guards;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> rwlock_write_guards;
    std::unordered_map<const Structure*, std::unordered_map<std::vector<GenericEnumKey>, StructInfo, TupleHash>>
        structure_instances;
    std::unordered_map<std::vector<GenericEnumKey>, SyntheticStructure, TupleHash> tuples;
    std::unordered_map<const Function*, BuiltinEnum> inferred_results;
    std::vector<std::unique_ptr<SyntheticStructure>> local_structures;
    std::unordered_map<GenericEnumKey, SyntheticStructure, GenericEnumHash> vectors;
    std::vector<std::unique_ptr<ClosureInfo>> closures;
    std::unordered_set<const ClosureInfo*> passed_callbacks;
    std::vector<const Function*> local_functions;
    std::vector<std::unique_ptr<MethodInstance>> method_instances;
    std::unordered_map<MethodSpecKey, MethodInstance*, MethodSpecKeyHash> method_instance_cache;
    std::unordered_map<const Function*, std::size_t> method_instance_counts;
    std::unordered_map<const Function*, const MethodInstance*> active_method_specializations;
    std::deque<MethodTypeBinding> impl_assoc_bindings;
    std::unordered_map<const Function*, const MethodTypeBinding*> method_bindings;
    std::unordered_map<const StructInfo*, std::vector<const Function*>> impl_methods;
    std::unordered_set<const Function*> concept_impl_methods;
    std::unordered_map<const Function*, const ImplDecl*> impl_method_decl;
    std::unordered_map<const StructInfo*, const Function*> element_clone_methods;
    std::unordered_map<const StructInfo*, const Function*> editor_clone_methods;
    std::map<std::string, const Function*> functions;
    std::map<std::string, Signature> extern_functions;
    std::map<std::string, const ConceptDecl*> concepts;
    std::map<std::pair<std::string, const StructInfo*>, const ImplDecl*> concept_impls;
    std::unordered_map<const Function*, Signature> signatures;
    std::unordered_map<const Expr*, ExprInfo> exprs;
    std::unordered_map<const Statement*, Type> locals; // 주석(annotation)을 적용한 뒤의 바인딩 타입이다.
    std::unordered_map<const Pattern*, PatternInfo> patterns;
    const VariantInfo* pattern_variant(const Pattern& pattern) const {
        const auto found = patterns.find(&pattern);
        return found == patterns.end() ? nullptr : found->second.variant;
    }
    bool tests_pattern_value(const Pattern& pattern) const {
        return pattern.tests_value() || (pattern.contextual_none && pattern_variant(pattern));
    }
    const Function* main = nullptr;
    bool live_io = false;
    std::set<std::pair<std::uint32_t, std::string>> effectful_functions;
    std::unordered_set<const Function*> phi_impure_functions;
};

// 셀의 식 트리와 실제로 선택된 기본식이다.
std::vector<const Expr*> cell_expressions(const Statement& cell, const Analysis& analysis);

// 함수는 새 스코프를 시작한다. 분기는 끝날 때까지 부모 스코프를 본다.
template<class T, bool writable = false>
struct Bindings {
    std::conditional_t<writable, Bindings, const Bindings>* parent = nullptr;
    std::unordered_map<std::string, T> locals;

    const T* find(const std::string& name) const { return lookup(this, name); }
    T* find(const std::string& name) requires writable { return lookup(this, name); }

private:
    template<class Scope>
    static auto lookup(Scope* scope, const std::string& name) -> decltype(&scope->locals.begin()->second) {
        for (; scope; scope = scope->parent) {
            const auto it = scope->locals.find(name);
            if (it != scope->locals.end()) return &it->second;
        }
        return nullptr;
    }
};

struct BindingType : Type {
    explicit BindingType(Type type, bool writable = false, Position declared = {})
        : Type(std::move(type)), is_mutable(writable), position(declared) {}
    bool is_mutable;
    Position position;
    bool closure_capture = false;
    bool captured_cell = false; // 내부 매개변수는 참조지만 소스의 바인딩은 소유한 캡처다.
    // 대여한 대상(공유 Vec 원소, 그 원소의 열거형)의 패턴이 묶은 복사 가능한 스칼라다. 소스에서는 공유 참조로
    // 보아 `*name`으로 읽을 수 있고, 값은 사본이다. 바인딩에만 붙으므로 `let`으로 옮겨 묶으면 사라진다.
    bool borrowed_copy = false;
    bool borrowed_pattern = false; // 대여한 대상의 패턴이 묶은 바인딩이다(타입과 무관하다).
    bool borrowed_string = false;  // 그 바인딩이 빌린 String 페이로드다. 진단에 원래 타입을 적는다.
    bool param_borrow = false;     // 함수의 대여 매개변수(또는 그로부터 파생된 참조)다.
    const Statement* checked_use = nullptr; // 읽어야 하는 지역 선언이다.
    std::optional<std::int8_t> constant_i8{};
    std::optional<std::int16_t> constant_i16{};
    std::optional<std::int32_t> constant_i32{};
    std::optional<std::uint64_t> constant_unsigned{};
    std::optional<std::int64_t> constant_i64{};
    std::optional<std::uint32_t> constant_char{};
    std::optional<float> constant_f32{};
};

struct CellBindings {
    Bindings<BindingType> types;
    BindingMoves moves;
};

std::string binding_ownership(const CellBindings& bindings, std::string_view name);

using Callers = std::unordered_map<const Function*, std::vector<const Function*>>;
using FunctionSet = std::unordered_set<const Function*>;
FunctionSet reaching_callers(const Callers& callers, const FunctionSet& seeds);
struct Effects {
    FunctionSet output, input, tasks, live_io, cell_writes, ffi, phi_reveals, phi_maps, assertions,
        debug_hooks, unsafe_blocks;
    Callers callees;
    FunctionSet predicate_targets;
};
bool is_protected_type(const Type& type);
Analysis analyze(const Program& program, bool require_main = true, Callers* callers = nullptr, Effects* effects = nullptr,
                 const MarkerIdentities* markers = nullptr, std::optional<char> safety_class = std::nullopt);
// 이미 승인한 모듈 선언과 간접 호출의 효과를 기준으로 동기 식을 검사한다.
Analysis analyze_repl_cell(const Program& program, const Effects& effects, const Function& cell,
                           CellBindings& staged, FunctionSet* required_pure = nullptr,
                           const MarkerIdentities* markers = nullptr, const Analysis* compiled_cell = nullptr);
void collect_diagnostics(const Program& program, bool require_main, std::size_t limit,
                         std::vector<Diagnostic>& diagnostics, bool doc_omissions = false,
                         std::optional<char> safety_class = std::nullopt);
void enforce_safety_class(const Program& program, const Analysis* analysis,
                          const Callers* callers, std::optional<char> cli_cls);
void enforce_repl_cell_safety_class(const Program& program, const Analysis& analysis, const Statement& cell,
                                    const Callers* callers = nullptr, const Callers* extra_callees = nullptr,
                                    std::size_t prev_closures = 0, std::size_t prev_instances = 0);
// 선언 전체를 모으는 단계에서 분석을 중단했으면 false다. 본문 오류는 각 본문에서 복구한다.
bool analyze_document(const Program& program, Analysis& analysis);
void check_ast_program_supported(const Analysis& analysis);
void check_ast_repl_cell_supported(const Analysis& analysis, const Statement& cell);
EntryOutcome execute_checked(const Analysis& analysis, std::ostream& out, std::ostream& audit,
                             const RunOptions& options);

// 진단이 검사된 타입에 쓰는 표기다. 예: f64[mg] 또는 Phi<str>.
std::string type_spelling(const Type& type);
std::string type_identity(const Type& type);

} // namespace salus::detail
