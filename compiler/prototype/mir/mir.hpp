#pragma once

#include "syntax.hpp"
#include "live_io.hpp"
#include "native_text.hpp"

#include <array>
#include <atomic>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

namespace salus::detail { struct Analysis; struct Signature; }
namespace salus::modules { struct File; }
namespace salus::native { struct Array; struct Object; }

namespace salus::mir {

using Index = std::size_t;
inline constexpr Index none = std::numeric_limits<Index>::max();

struct Type {
    enum Kind { Unit, I8, I16, I32, F64, Bool, Text, Phi, PatientId, Array, Slice, Struct, Channel, TaskScope, Atomic,
                PointLps, PointRas, AffineLpsRas, AffineRasLps, Range, CellRef, U8, U16, U32, U64, USize, I64, Char, RawPtr, PointSpace, F32, Ref, FnPtr };
    Kind kind;
    Index shape; // 배열, 명목 구조체 또는 선언된 점 좌표계의 모듈 내 인덱스다.
    constexpr Type(Kind k = Unit, Index s = none) : kind(k), shape(s) {}
    auto operator<=>(const Type&) const = default;
};

constexpr bool is_unsigned_integer(Type type) {
    return type == Type::U8 || type == Type::U16 || type == Type::U32 || type == Type::U64 || type == Type::USize;
}
constexpr bool is_signed_integer(Type type) {
    return type == Type::I8 || type == Type::I16 || type == Type::I32 || type == Type::I64;
}
constexpr bool is_point(Type type) {
    return type.kind == Type::PointLps || type.kind == Type::PointRas || type.kind == Type::PointSpace;
}
constexpr bool is_affine(Type type) { return type == Type::AffineLpsRas || type == Type::AffineRasLps; }

constexpr const char* spatial_label(Type type) {
    switch (type.kind) {
    case Type::PointLps: return "Point3<Lps>";
    case Type::PointRas: return "Point3<Ras>";
    case Type::AffineLpsRas: return "Affine<Lps,Ras>::flip_xy";
    case Type::AffineRasLps: return "Affine<Ras,Lps>::flip_xy";
    default: throw std::logic_error("expected a point or affine transform");
    }
}

struct ArrayShape {
    Type element;
    std::int32_t length;
    std::string element_unit{};
    bool element_protected = false;
};

struct SliceShape {
    Type element;
    std::string element_unit{};
    bool element_protected = false;
    bool is_mut = false;
};

struct RefShape {
    Type element;
    bool is_mut = false;
};

struct FnPtrShape {
    std::vector<Type> params;
    std::vector<bool> param_borrowed;
    Type result = Type::Unit;
    bool result_borrowed = false;
};

struct StructShape {
    std::string name{};
    std::vector<Type> fields; // 선언 순서이다.
    std::vector<std::string> field_names{};
    std::vector<std::string> field_units{};
    std::vector<bool> field_protected{};
    Index destructor = none;  // 빌린 self를 받는 하향 변환된 함수이다.
    std::vector<std::vector<Type>> variants; // 열거형 레이아웃: i32 태그 뒤에 활성 페이로드가 온다.
    std::vector<std::string> variant_names{};
    std::vector<bool> variant_is_struct{};
    std::vector<std::vector<std::string>> variant_field_names{};
    std::vector<std::vector<std::string>> variant_field_units{};
    std::vector<std::vector<bool>> variant_field_protected{};
    std::optional<Type> vector_element{}; // Vec의 길이는 프레임 타입이 아닌 객체에 있다.
    std::string vector_element_unit{};
    bool vector_element_protected = false;
    bool is_tuple = false;
    bool is_closure = false;
    bool opaque_resource = false;
    bool is_arc = false;
    bool is_box = false;
    bool is_secret = false;
    bool repr_c = false;
    enum class SyncKind : std::uint8_t {
        None,
        Mutex,
        MutexGuard,
        RwLock,
        RwLockReadGuard,
        RwLockWriteGuard
    } sync_kind = SyncKind::None;
    std::optional<Type> sync_payload{};
    const std::vector<Type>& layout(std::int32_t tag) const {
        return variants.empty() ? fields : variants.at(tag);
    }
};

enum class Op {
    Integer, Float, ExplicitNonfinite, FloatMin, FloatMax, FloatIsNan, FloatIsFinite, Boolean, String, Copy, Bind, Unary, Binary, ToFloat,
    Scale, ScaleI32, ScaleI64, DurationFromSeconds, Protect, Reveal, MakePoint, AffineFlip, ApplyAffine, Distance,
    MakeArray, RepeatArray, IndexArray, TakeElement, ArraySet, ArrayDetach, MakeSlice, SliceLen, SliceIndex, SliceSet, MakeStruct, Field, TakeField, StoreField, Drop,
    ArcWrap, ArcClone, ArcBorrow,
    ChannelNew, Send, Receive, ScopeOpen, TimedOpen, ScopeJoin, ScopeClose, Spawn, SpawnJob, NextJob,
    ClockNow, SleepUntil, AtomicNew, AtomicLoad, AtomicStore, JumpExpired, JumpCancelled, CancelReturn,
    DevBreakpointIf, DevTrace, Supervise,
    Call, ExternCall, Print, Format, Audit, Guard, Branch, Jump, Return,
    LiveIo, ReadLine, TextField, TextFieldCount, TextByteLen, TextContainsOnly,
    TextTrim, TextContains, TextStartsWith, TextEndsWith, TextReplace,
    TextByteAt, TextSlice, TextIndexOf,
    TextParseIntOk, TextParseIntValue, CodeValid,
    IntUnitConvertOk, IntUnitConvertValue,
    Site, Unreachable, MakeRange, RangeHasNext, RangeTake, CellAddress, CellRead, CellWrite, CellSwap,
    RefAddress, RefField, RefIndex, RefRead, RefWrite, FnRef, CallIndirect,
    RawPtrFromRef, RawPtrNull, RawPtrIsNull, RawPtrRead, RawPtrWrite, SliceFromRawParts,
    WidenUnsigned, WidenSigned, NarrowI32U8,
    VecLen, VecPush, VecSet, VecElement, VecIndex, VecRemove, VecSwapRemove, VecRetainKeep, VecRetainReject, VecRetainFinish,
    MutexNew, MutexLock, MutexTryLock, MutexIsPoisoned, MutexClearPoison, MutexIntoInner,
    RwLockNew, RwLockRead, RwLockTryRead, RwLockWrite, RwLockTryWrite, RwLockIsPoisoned, RwLockClearPoison, RwLockIntoInner,
    GuardGet, GuardSet, GuardReplace,
    SecretNew, SecretCtEq, SecretByteLen, SecretTryMlock,
    PatientIdNew, PatientIdEq, PatientIdIsEmpty
};

// 각 피연산자는 타입이 있는 프레임 슬롯이다. Unit 결과는 슬롯이 없다. 분기는
// 같은 함수 안의 명령 인덱스를 대상으로 한다. AST는 유지하지 않는다.
// Copy와 Bind는 이동 전용 값을 옮기고 원본을 비운다. MakeStruct는
// 필드 표현식이 실행된 뒤 선언 순서대로 필드를 받는다.
// Field와 IndexArray는 소유된 자식을 빌리고, TakeField와 TakeElement는 그것을 밖으로 이동한다.
// ArraySet은 소유 배열의 원소를 제자리 교체하고 이전 소유 원소를 정리하며,
// 복사 배열은 dst에 갱신한 값을 쓴다. 같은 슬롯의 단독 소유 물리 배열만 재사용할 수 있다.
// StoreField는 새 값을 설치한 뒤 이전 소유 필드를 정리한다.
// VecElement는 순회에서 검사한 인덱스의 원소를 빌리고, VecRemove는 범위를 검사하고 원소를 꺼낸다.
// VecIndex는 소스의 `v[i]`다. 범위를 검사한 뒤 VecElement처럼 원소를 빌린다.
// VecRetainKeep는 빈 구간을 앞으로 옮기고, VecRetainReject는 원소의 소유권을 꺼낸다.
// VecRetainFinish는 남은 빈 구간을 없앤다.
// MakeRange는 i32 경계와 integer의 포함 플래그를 받는다. RangeTake는
// 비공개 범위 스냅숏을 전진시키고 RangeHasNext 뒤에 i32를 반환한다.
// Spawn과 SpawnJob은 스코프 뒤에 캡처된 인수를 받는다. SpawnJob에는
// 마지막에 우선순위 피연산자가 하나 더 있다. NextJob은 스코프를 받아
// 아직 수거하지 않은 가장 이른 SpawnJob의 i32 결과를 낸다.
// ScopeJoin은 자식을 기다린다. ScopeClose는 그룹을 떠나고, 일치하는 취소를 소비하며,
// 만료된 그룹에 다시 합류하고, 완료 플래그를 낸다. JumpExpired(group)와
// JumpCancelled는 참이면 target으로 분기하고, 아니면 소스 분기 적중 없이 다음으로 진행한다.
// WidenUnsigned는 0 확장을, WidenSigned는 i32에서 i64로의 부호 확장을 수행한다.
// NarrowI32U8는 검사한 0..255 경로에서만 실행한다.
// CellAddress는 소유 i32 슬롯 또는 target이 가리키는 캡처 필드의 주소를 얻는다. CellRead와 CellWrite는
// 그 주소를 통해 값을 읽거나 쓰며 스케줄러를 거치지 않는다.
// CancelReturn은 일반 해제 뒤에 사후 조건을 건너뛰고 취소를 전파한다.
// Drop은 비우고 파괴할 소유 슬롯을 실행 순서대로 나열한다.
// Format은 이미 평가된 피연산자의 표시 텍스트를
// 순서대로 이어 붙여 Text 결과로 만든다. format_units[i]는 args[i]의 단위 접미사이다.
// ReadLine은 피연산자가 없고 Text 결과를 가진다. 프로그램 출력을 플러시한 뒤
// 표준 입력에서 한 줄을 읽는다. TextField(value, separator, index) => Text,
// TextFieldCount(value, separator) => I32, TextByteLen(value) => I32 및
// TextContainsOnly(value, alphabet) => Bool은 이미 평가된 피연산자를 받는다.
// TextParseIntOk(value) => Bool과 TextParseIntValue(value) => integer는
// instruction.integer의 스칼라 종류(0=u8, 1=u16, 2=u32, 3=i32, 4=i64)로 10진 정수 문자열을 파싱한다.
// Site는 디버그 하향 변환에만 존재한다. 하나의 소스
// 문장 또는 계약의 코드 앞에 오고, 피연산자가 없으며, 대상은 함수에서 가장 안쪽의
// 보이는 Binding이다(스코프에 아무것도 없으면 none).
// 타입 검사가 끝난 연산에 피연산자와 소스 위치를 붙인다. 두 백엔드가 같은 식의 패닉과 관측 지점을 보고할 때 이 위치를 사용한다.
struct Instruction {
    Op op;
    Position pos;
    Index dst = none;
    std::vector<Index> args;
    std::string text;      // 문자열 바이트, 연산자, 출력 단위 접미사 또는 Guard 종류이다.
    std::int64_t integer = 0; // 정수/불리언 상수, ScaleI32 척도, IntUnitConvert 오버플로 상태, 또는 열거형의 활성 레이아웃이다.
    std::uint64_t i64_scale = 1; // ScaleI64는 부호 있는 최솟값의 절댓값보다 큰 인수도 저장한다.
    std::uint64_t unit_ratio_num = 1; // IntUnitConvertOk/IntUnitConvertValue 분자다.
    std::uint64_t unit_ratio_den = 1; // IntUnitConvertOk/IntUnitConvertValue 분모다.
    float number32 = 0.0f; // Float 명령의 binary32 리터럴이다.
    double number = 0;     // f64 리터럴 또는 Scale 변환 계수이다.
    // Scale 전용: 아핀(온도 지점) 변환의 덧셈 오프셋이다.
    // Scale은 number * x를 계산한 뒤 offset을 더하며, 이는 별도로 반올림되는 두 번의
    // binary64 연산이다. 계수 1이나 오프셋 0은 건너뛴다.
    double offset = 0;
    Index target = none;   // 호출 대상, 분기/점프 목적지, 필드 인덱스 또는 Site 스코프이다.
    Index otherwise = none;
    Index secondary_target = none; // Supervise 실패 통지 콜백 함수 인덱스이다.
    // Format 전용이며 args와 나란하다: 수량 피연산자의 표준 unit_text,
    // 또는 그 밖의 모든 피연산자에 대해서는 빈 문자열이다.
    std::vector<std::string> format_units;
    bool predicate_call = false;
    bool local_closure_call = false; // 지역 함수와 클로저는 호출자의 코드 판에 고정한다.
    bool direct_repl_call = false; // 네이티브 셀에서 프로그램으로 들어가는 최외곽 호출은 중단점을 건너뛴다.
};

// 디버그 하향 변환 전용: 이름 있는 소스 바인딩이다. 각각은 같은 지점에서 보이는
// 다음으로 오래된 바인딩을 연결하므로, 인덱스 하나가 가려진 이름을 포함한 렉시컬 스코프 전체를 가리킨다.
// 매개변수가 선언 순서대로 먼저 온다.
struct Binding {
    std::string name;
    Index slot;       // void 바인딩이면 none이다.
    Index previous;   // 다음으로 오래된 가시 바인딩이며, 없으면 none이다.
    std::string type; // 검사된 소스 타입 표기이다(예: f64[mg]).
    std::string unit; // 수량의 표시 접미사이며, 그 외에는 비어 있다.
    bool masked = false;
};

using NamedParameters = std::map<std::pair<std::uint32_t, std::string>, std::map<std::size_t, std::string>>;
using TextParameters = std::map<std::pair<std::uint32_t, std::string>, std::set<std::size_t>>;
using FunctionNames = std::set<std::pair<std::uint32_t, std::string>>;

struct CallRequirements {
    NamedParameters named;
    TextParameters excluded_text;
    FunctionNames pure_targets;

    bool empty() const { return named.empty() && excluded_text.empty() && pure_targets.empty(); }
    void include(const CallRequirements& inherited) {
        for (const auto& [callee, slots] : inherited.named)
            named[callee].insert(slots.begin(), slots.end());
        for (const auto& [callee, slots] : inherited.excluded_text)
            excluded_text[callee].insert(slots.begin(), slots.end());
        pure_targets.insert(inherited.pure_targets.begin(), inherited.pure_targets.end());
    }
};

bool accepts_named_parameters(const salus::Program& program, const NamedParameters& labels);
bool preserves_text_exclusions(const TextParameters& returned, const TextParameters& excluded);
bool preserves_pure_targets(const FunctionNames& effectful, const FunctionNames& required);

struct IntRangeHint {
    Index param = 0;
    std::int64_t lo = 0;
    std::int64_t hi = 0;
    bool inclusive = true;
    bool is_signed = true;
    int bits = 32;
};

struct Function {
    std::string name;
    Position pos;
    Type result;
    Index parameters;
    std::vector<Type> slots; // 매개변수가 선언 순서대로 먼저 나온다.
    std::vector<Instruction> code;
    std::vector<Index> owners; // 할당 순서대로 나열한 소유 슬롯이다. 프로젝션과 소멸자 self는 빌릴 수 있다.
    Index protected_result = none; // 패닉 시 매개변수 다음에 보류 중인 결과를 해제한다.
    std::vector<Binding> bindings; // 디버그 로워링 전용이다.
    std::vector<Index> debug_scopes; // 각 명령어의 렉시컬 스코프이며, 일반 로워링에서는 비어 있다.
    CallRequirements call_requirements{}; // 이 프레임과 고정된 클로저가 검사한 호출 전제다.
    std::vector<IntRangeHint> param_ranges{};
    std::vector<Index> place_refs{}; // 언박싱된 복사 배열을 LLVM에서 포인터로 제자리 대여하는 슬롯이다.
    bool block_local = false;
    bool method_specialization = false;
    bool phi_map_body = false;
    bool result_borrowed = false;
    bool is_async = false;
    bool class_c_no_alloc = false;
    bool is_test_only = false;
};

// 인터프리터를 관찰하는 디버그 세션이다. 훅은 한 번에 하나의 협력적
// 태스크에서 도착한다. 값은 표시용으로 이미 렌더링된 상태로 세션에 도달하며,
// 모든 문자열은 마스킹되고 집합체와 핸들은 불투명하다.
struct DebugLocal {
    std::string name, type, value;
    std::int32_t atomic = 0; // 이번 실행에서 살아 있는 AtomicI32 핸들이며, 다른 바인딩에서는 0이다.
    std::vector<DebugLocal> children{};
};

class LiveCode;

struct DebugFrame {
    std::uint64_t id;
    std::string name;
    Position pos; // 프레임의 현재 사이트(파서 위치)이다.
    std::vector<DebugLocal> locals;
    unsigned revision = 1;
    std::uint32_t owner = 0; // 함수를 정의한 파일 번호다. 표시 이름의 모듈을 정한다.
};

// 일시 정지 시점의 위치·호출 문맥을 디버거로 넘긴다. 소스 줄과 실행 중인 프레임의 대응은 이 경계에서 유지한다.
struct DebugSite {
    std::uint64_t task, frame;
    std::size_t depth;  // 태스크 내 호출 깊이이며, 1부터 센다.
    Position pos;       // 파서 위치이며, 열은 문자 단위로 센다.
    bool line_entry;    // 이 프레임 안의 첫 사이트, 새 줄 또는 역방향 점프이다.
    const Instruction* instruction;
    unsigned revision = 1;
    // 이 정지의 실행 순번이다. 프로그램을 시작한 뒤 VM이 site·panic·data_change 콜백을 부른 누적 횟수(모든 태스크 합산,
    // 이 정지 포함)이므로 1부터 센다. VM은 디버거 설정(중단점·조건·적중 횟수·단계 실행·panic on·watch)과 상관없이 모든
    // Site 명령, 모든 패닉(교착 포함)과 값이 바뀐 모든 AtomicI32 저장에서 콜백을 부르고, 디버거는 그 안에서 멈출지만 정한다.
    // 그래서 같은 디버그 로워링·스케줄 테이프·입력의 재생에서 디버거 설정 없이 같은 값을 다시 센다(여러 판 기록의 교체 지점).
    std::uint64_t sequence = 0;
};

struct DebugPredicate;
using DebugEvaluate = std::function<bool(const DebugPredicate&)>;
using DebugStack = std::function<std::vector<DebugFrame>()>;

class Debugger {
public:
    virtual ~Debugger() = default;
    LiveCode* live = nullptr;
    virtual std::uint64_t task_started() = 0;
    virtual void task_finished(std::uint64_t task) noexcept = 0;
    // 사이트가 실행되기 전에 호출되며, 실행을 계속해도 될 때 반환한다.
    // `stack`은 일시 정지된 태스크의 프레임을 가장 안쪽부터 나열한다.
    virtual void site(const DebugSite& at, const DebugStack& stack,
                      const DebugEvaluate& evaluate) = 0;
    // 언어 정리 작업 전에 원인 지점에서 발생한다. kind는 고정된 런타임
    // 범주이며, 진단 텍스트나 프로그램 입력이 결코 아니다.
    virtual void panic(const DebugSite& at, const char* kind, bool unwinding, const DebugStack& stack) = 0;
    virtual void data_change(const DebugSite& at, std::int32_t cell, std::int32_t previous,
                             std::int32_t value, const DebugStack& stack) = 0;
    std::uint64_t frame_started() { return ++frames_; }
    // VM이 콜백을 부르기 직전에 이 정지의 순번(DebugSite::sequence)을 얻는다.
    std::uint64_t stop_started() { return ++stops_; }
    // 지금까지 VM이 부른 정지 콜백의 수(가장 최근 정지의 순번)다.
    std::uint64_t stops() const { return stops_; }
    // 프로그램이 표준 입력을 읽는 동안(io::read_line) 그 읽기 명령의 위치와 스택이다. VM이 읽기 전에 at·stack으로, 읽기를
    // 마치거나 예외로 나갈 때 nullptr로 부른다. 정지가 아니므로 순번을 세지 않고(at의 sequence는 stops()), 디버거는 그 사이에
    // 입력을 기다리다 끝난 자리(SessionEnd::Kind::Input)를 기록하거나 재생한다. 기본은 아무것도 하지 않는다.
    virtual void reading(const DebugSite* at, const DebugStack* stack) { (void)at; (void)stack; }
    // VM이 reading을 불러야 하는지다. 입력을 기다리던 자리를 기록·재생하는 세션만 켠다. 꺼져 있으면 VM은 위치·스택을 만들지
    // 않고 디버거 없는 실행과 같이 읽는다(기록 없는 디버그 세션의 읽기 경로는 이전 판과 같다). 프로그램 시작 전에 정한다.
    bool watches_reading() const { return watches_reading_; }

protected:
    void watch_reading(bool on) { watches_reading_ = on; }

private:
    bool watches_reading_ = false;
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> stops_{0};
};

// 함수·타입 배치 등 모듈 공용 표를 소유한다. 명령에서 쓰는 인덱스는 자신이 속한 모듈 안에서 해석한다.
struct Module {
    std::vector<Function> functions;
    Index entry = none;
    bool live_io = false;
    bool tasks = false; // 진입점을 협력적 스케줄러를 통해 실행한다.
    bool result_main = false; // `main -> Result<void>`는 호스트 끝에서 태그만 관찰한다.
    std::vector<ArrayShape> arrays;
    std::vector<SliceShape> slices;
    std::vector<RefShape> refs;
    std::vector<FnPtrShape> fn_ptrs;
    std::vector<StructShape> structures;
    std::vector<std::string> point_spaces{};
    // Position::file 번호별 진단 경로다. 네이티브 코드가 가져온 모듈의 실행 오류를 원래 파일로 보고할 때 쓴다.
    // 비어 있으면 emit_llvm·build_native에 넘긴 경로 하나를 모든 위치에 쓴다.
    std::vector<std::string> sources;
    // 네이티브 REPL 셀이 성공할 때 내놓는 슬롯이다. 프롬프트 바인딩 순서를 따른다.
    std::vector<Index> repl_binding_outputs{};
    // 함수 본문을 리로드해도 타입 표기에 쓴 밑줄은 그대로다.
    std::map<std::pair<std::uint32_t, std::string>, std::string> inferred_results{};
    TextParameters returned_text{};
    FunctionNames effectful_functions{};
    struct ExternDecl {
        std::string name;
        std::vector<Type> params;
        std::vector<bool> param_borrowed;
        std::vector<bool> param_exclusive;
        Type result = Type::Unit;
    };
    std::vector<ExternDecl> externs{};

    EntryKind entry_kind() const {
        return result_main ? EntryKind::Checked : functions.at(entry).result == Type::I32 ? EntryKind::I32 : EntryKind::Unit;
    }

    std::string_view spatial_label(Type type) const {
        if (type.kind == Type::PointSpace) return point_spaces.at(type.shape);
        return mir::spatial_label(type);
    }

    bool owns(Type type) const {
        while (type.kind == Type::Array) type = arrays.at(type.shape).element;
        return type.kind == Type::Struct;
    }
};

// 공통 전체 프로그램 검사기를 먼저 실행한다. 디버그 로워링은 모든 문장과 계약 앞에
// Site를 추가하고, 그것들이 관찰할 수 있는 바인딩도 함께 추가한다.
Module lower(const salus::Program& program, bool debug = false,
             std::optional<char> safety_class = std::nullopt, bool allow_precise_io = false);
Module lower(const salus::Program& program, const detail::Analysis& analysis, bool debug = false,
             bool retain_destructors = false, std::optional<char> safety_class = std::nullopt,
             bool allow_precise_io = false);
Module lower_repl_cell(const salus::Function& cell, const detail::Analysis& analysis);
Module lower_mir_repl_cell(const salus::Program& program, const Statement& cell,
                           const std::vector<Parameter>& params,
                           const detail::Signature& signature, Position pos,
                           const detail::Analysis& analysis);
EntryOutcome run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, const RunOptions& options, Debugger* debugger = nullptr);

// 디버그 로워링된 모듈을 소스 디버거 아래에서 실행한다. 터미널에서 실행하거나
// (명령은 표준 입력, 디버거 출력은 표준 오류), 에디터 브리지로 실행한다
// (명령은 디스크립터 3, JSON 이벤트는 디스크립터 4).
// program과 files는 로더가 이미 읽고 연결·검사한 프로그램과 그 원문이다(files[0]이 시작 소스). 디버거는 이 바이트로
// 열과 소스 목록을 만들며 디스크에서 다시 읽지 않는다. 파일이 둘 이상이면 이 바이트가 판 1이고, 일반 세션과 기록하는
// 세션의 reload만 같은 시작 소스·모듈 뿌리에서 읽은 후보 묶음을 새 판으로 게시한다(mir_reload.hpp). 기록하는 세션은
// 적용한 판마다 교체 지점을 reloads에 더한다. 재생·경로 고정은 판 1에 고정한다.
// 정상 완료 시 true를, 클라이언트가 세션을 끝내면 false를 반환한다.
// settle은 프로그램이 정상 반환한 뒤(*result를 채운 뒤) 완료 알림보다 먼저 부른다. 재생은 여기서 남은 스케줄 사건과
// 소비한 입력·결과를 기록과 대조하며, 다르면 예외로 끝내 터미널의 [program finished]를 쓰지 않는다.
// establish는 연결한 프로그램의 편집기 세션이 소스 목록 판 1을 승인하고 그 목록을 모두 받은 때, 프로그램보다 먼저 한 번
// 부른다(그 전에 채널이 닫히거나 승인 없이 go가 오면 부르지 않는다). 기록하는 세션은 여기서 키를 준비하며, 던진
// 예외는 프로그램을 시작하지 않고 그대로 나간다. 터미널과 단일 소스 편집기에서는 부르지 않는다.
// input이 있으면 편집기 세션이 그 버퍼의 기다림(EditorInput::await)을 맡아, 프로그램이 입력을 기다리는 동안에도
// 명령 채널이 닫힌 것을 보고 세션을 끝낸다. 터미널 세션에서는 쓰지 않는다.
// revisions는 연결한 프로그램의 여러 판 기록과 재생에 쓴다(없으면 이전 판과 같다).
//   keep      기록하는 세션이 리로드를 적용할 때마다 그 판에서 바로 앞 판과 바이트가 다른 파일의 원문으로 부른다
//             (debug --keep-sources). 게시한 바로 그 바이트이며 디스크를 다시 읽지 않는다. 던지지 않아야 한다.
//   points    재생(playback)할 여러 판 기록의 교체 지점이고, texts[i]는 교체 지점 i가 게시한 판(i + 2)의 파일 번호
//             순서 원문이다(replay --sources-from). 디버거 배너·프로그램 효과 전에 모든 판을 기록하는 세션과 같은 로더·검사·
//             디버그 로워링·리로드 비교로 준비하고, 실패하면 ReplayDiverged다. 실행 중에는 교체 지점의 순번에 이른 정지에서
//             그 위치(태스크·프레임 리비전·파일·행·열)를 대조한 뒤 판을 적용한다. 다르거나 적용하지 못하면 ReplayDiverged로
//             실행을 멈춘다. 첫 go 전의 교체 지점(순번 0)은 디버거 배너 전에 적용한다. 터미널은 적용할 때마다 표준 오류에
//             한 줄로 알린다.
//   silent    디버거 없이 재생한다. 정지에서 멈추지 않고 배너·알림도 쓰지 않는다(replay --sources-from, --debug 없음).
//   ready     points의 모든 판을 준비한 뒤, 첫 go 전 판의 적용·디버거 배너·프로그램 효과 전에 한 번 부른다. 재생은 여기서
//             외부 입력을 읽고 지문을 대조하므로, 판을 다시 만들지 못하면 파이프·표준 입력의 바이트를 소비하지 않는다.
struct Revisions {
    std::function<void(std::string_view)> keep;
    const std::vector<ReloadPoint>* points = nullptr;
    std::vector<std::vector<std::string>> texts;
    bool silent = false;
    bool authenticated_sources = false;
    std::function<void()> ready;
};
// 여러 판 기록의 재생이 기록과 갈라졌거나 기록한 판을 다시 만들 수 없다(종료 코드 2).
class ReplayDiverged : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
// 여러 판 기록의 재생이 기록한 판 revision(판 1 포함)을 다시 만들지 못한 사유다. status는 리로드 상태 코드(mir_reload.hpp의
// ReloadResult)이며, 검사 실패("compile")는 진단 코드 code만 붙이고 경로·모듈 이름·해시는 쓰지 않는다.
std::string rebuild_failure(unsigned revision, std::string_view status, std::string_view code = {});
class EditorInput;
class ReplayInput;
// 중단 기록의 끝난 자리(recording.hpp의 Recording::end, syntax.hpp의 SessionEnd)다.
//   observed  기록하는 세션: 끝나기 전에 멈추면 처음 끝난 자리를 쓴다(첫 go 전이면 Start). 기록할지는 부른 쪽이 정한다.
//             끝난 자리에서 이어 간 재생(resumed)도 그 뒤에 처음 끝난 자리를 같은 규칙으로 쓴다(순번은 세션 처음부터 센다).
//             이어 간 세션을 새 기록으로 남기는 재생(replay --debug --record)이 그 자리를 새 중단 기록의 끝난 자리로 담는다.
//   expected  재생: 기록한 끝난 자리다. 그 순번의 정지에 이르면 종류·태스크·프레임 리비전·파일·행·열을 대조하고, 입력을
//             기다리던 자리(Input)이면 그 순번 뒤에 기록한 입력을 다 읽고 한 바이트를 더 요구한 읽기를 대조한다. 같으면
//             reach로 소비한 입력·사건을 대조하고, 그 정지에서 적용한 기록의 판을 적용한 뒤 프런트엔드가 끝을 알리고 세션을
//             끝낸다. 프로그램을 더 실행하지 않는다. 다르거나 그 자리를 지나거나 이르기 전에 프로그램이 끝나면 ReplayDiverged다.
//   events    지금까지 관찰(기록)하거나 소비(재생)한 스케줄 사건 수다. 끝난 자리에서 부른다.
//   reach     재생이 끝난 자리에 이르렀을 때 부른다. 다르면 던진다(그 문구가 불일치 사유다).
//   input     재생의 프로그램 입력이다. 입력을 기다리던 자리에서 끝난 기록이면 그 읽기에서 끝내도록 디버거가 훅을 단다.
//   reached   재생이 끝난 자리에 이르러 세션을 끝냈다(출력). 부른 쪽은 그 뒤에 남은 사건이 없는지 본다.
//   message   끝난 자리에 이르러 디버거 없이(또는 편집기가 go로) 끝났을 때 표준 오류에 쓸 한 줄이다(salus: 접두사 없음).
//             터미널 디버거는 정지에서 알렸으므로 비어 있다.
//   resume    디버거 재생(터미널 resume, 편집기 resume)이 끝난 자리에서 실제 실행으로 이어 갈 때 한 번 부른다. 부른 쪽은 스케줄
//             테이프를 대조에서 떼고(ScheduleTape::detach) 프로그램 입력을 기록이 소비한 뒤의 바이트로 바꾼다(ReplayInput::resume).
//             이어 간 세션을 새 기록으로 남기면 테이프를 떼지 않고 기록 모드로 바꾼다(ScheduleTape::record_from_here).
//             비어 있으면(무음 재생) 이어 갈 수 없다.
//   resumed   이어 갔다. 그 뒤로 디버거는 끝난 자리를 대조하지 않고(expected를 보지 않는다), 부른 쪽은 기록과의 대조(남은 사건,
//             소비한 입력, 결과)를 하지 않는다. 세션은 기록하지 않는 debug와 같이 끝난다. 새 기록을 요청한 재생
//             (replay --debug --record)은 그 세션을 기록하는 debug --record와 같이 끝내 게시한다.
struct Ending {
    std::optional<SessionEnd> observed;
    const SessionEnd* expected = nullptr;
    std::function<std::size_t()> events;
    std::function<void()> reach;
    ReplayInput* input = nullptr;
    bool reached = false;
    std::string message;
    std::function<void()> resume;
    bool resumed = false;
};
bool debug(const Module& module, const salus::Program& program, const std::vector<modules::File>& files, bool editor,
           std::ostream& out, std::ostream& audit, std::ostream* hits, const RunOptions& options,
           EntryOutcome* result = nullptr, bool playback = false, std::vector<ReloadPoint>* reloads = nullptr,
           const std::function<void()>& settle = {}, const std::function<void()>& establish = {},
           EditorInput* input = nullptr, Revisions* revisions = nullptr, Ending* ending = nullptr);

// 기록하는 편집기 세션(debug --record --editor)의 프로그램 입력이다. 표준 입력(디스크립터 0)을 직접 한 덩어리씩 읽는다.
// 이미 읽어 둔 바이트가 남아 있으면 그대로 내주고, 새로 읽으려면 기다려야 할 때만 await를 먼저 부른다. 편집기 세션은
// 그동안 명령 채널(디스크립터 3)도 지켜보며, 그 채널이 닫힌 것을 먼저 보면 입력을 더 읽지 않고 세션 종료 예외를 던진다
// (명령은 버리지 않고 쌓아 둔다). 이 버퍼를 읽는 istream은 badbit 예외를 켜야 그 종료가 입력 오류(E_RUNTIME)로 바뀌지
// 않고 그대로 나간다. 실제 입력의 EOF(빈 줄·줄 끝 없는 마지막 줄 포함)는 이전처럼 EOF다.
class EditorInput : public std::streambuf {
public:
    std::function<void()> await; // 디스크립터 0을 읽을 수 있게 되면(EOF 포함) 돌아온다.
private:
    int_type underflow() override;
    char buffer_[4096];
};
// 중단 기록을 재생하는 프로그램 입력이다. 기록한 앞부분(source)을 그대로 내주고, 다 읽은 뒤 한 바이트를 더 요구할 때마다
// exhausted를 먼저 부른다. 디버거는 입력을 기다리던 자리에서 끝난 기록이면 그 순번에서 세션을 끝내고(예외), 그 밖에는
// 돌아와 기록 세션과 같은 EOF가 된다. 이 버퍼를 읽는 istream은 EditorInput과 같이 badbit 예외를 켜야 한다.
// 끝난 자리에서 이어 가면(Ending::resume) resume이 그 뒤의 바이트(rest, nullptr이면 곧바로 EOF)로 바꾼다. exhausted가 돌아온
// 뒤에는 그 원천을 다시 읽으므로, 입력을 기다리던 자리에서 이어 간 읽기는 rest의 첫 바이트부터 받는다. 바꾸지 않았으면 다시
// 읽어도 앞부분의 EOF다.
class ReplayInput : public std::streambuf {
public:
    explicit ReplayInput(std::streambuf* source) : source_(source) {}
    std::function<void()> exhausted;
    void resume(std::streambuf* rest) { source_ = rest ? rest : &empty_; }
    // 프로그램의 읽기가 이 버퍼에서 EOF를 받은 적이 있다. 이어 가기 전이면 기록한 앞부분의 끝을 EOF로 본 읽기가 있었다는
    // 뜻이다(줄 끝 없이 끝난 앞부분 등). 이어 간 뒤 바이트를 더 읽으면 새 기록은 이 위치에 입력 경계를 남긴다.
    bool drained() const { return drained_; }
private:
    int_type underflow() override;
    int_type uflow() override;
    std::streambuf* source_;
    std::stringbuf empty_;
    bool drained_ = false;
};
// --editor용으로 디스크립터 3(읽기 가능)과 4(쓰기 가능)가 열려 있으면 true이다.
bool editor_channels_open();
// 생성하는 실행 파일이 스스로 실행을 기록하게 하는 빌드 틀이다(replay::encode_native_template). 이것을 넘기면
// @main(i32 %argc, ptr %argv)가 런타임의 기록 가능한 진입 래퍼(salus_native_main, salus_tasks_main_native)를 부르고,
// 넘기지 않으면 이전 판과 같은 진입점을 낸다(네이티브 테스트). salus build와 emit-llvm은 늘 넘긴다.
// self_contained(emit-llvm --no-salus-runtime)이면 틀 대신 Salus 런타임 아카이브 없이 링크되는 진입점을 낸다.
// 그 진입점은 운영체제 C 런타임(strcmp, write)만 써서 --record·--embed-input을 종료 코드 2로 거부하고, 그 밖의
// 인수는 이전 판과 같이 읽지 않는다. 런타임이 필요한 모듈(태스크, 출력, 패닉, 추적 등)은 NoSalusRuntime을 던진다.
struct NativeRecording {
    std::string template_bytes;
    bool self_contained = false;
};
class NoSalusRuntime : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
void validate_target_triple(std::string_view target_triple);

void emit_llvm(const Module& module, const std::string& source, std::ostream& ir,
               bool hits, const RunOptions& options, bool sanitize_native,
               const NativeRecording* recording = nullptr,
               const std::string& target_triple = {},
               bool release = false,
               bool anti_attach = false);
void emit_repl_llvm(const Module& module, std::ostream& ir, bool sanitize_native, bool cell = false);

struct NativeReplPanic {
    std::string source;
    Diagnostic diagnostic;
};

enum class NativeReplOutput : std::int32_t { I32, Bool, Text, F64, Point, Audit };

// LLVM의 %salus.repl.value = type { i32, ptr, double, [3 x double], ptr, ptr, ptr }와 배치가 같다.
// 좌표계와 변환 방향은 정적으로 검사한다. 복사 가능한 문자열·배열은 진입 때 빌리고 이동 전용 객체·배열의 소유권은 피호출자 진입 때 넘긴다.
struct NativeReplValue {
    std::int32_t scalar = 0;
    native::Text* text = nullptr;
    double number = 0;
    std::array<double, 3> point{};
    native::Array* array = nullptr;
    native::Object* object = nullptr;       // 반환한 이동 전용 값이다.
    native::Object** owner_slot = nullptr;  // 객체 인자의 슬롯이며 소유 매개변수만 진입 시 비운다.
};
static_assert(std::is_standard_layout_v<NativeReplValue>);
static_assert(sizeof(std::array<double, 3>) == 3 * sizeof(double) &&
              alignof(std::array<double, 3>) == alignof(double));

// 개발용 네이티브 코드의 한 판이다. 호출은 라이브러리별 코드와 공통 값 ABI를 사용한다.
class NativeReplLibrary {
public:
    using Dispatch = void (*)(void*, std::uint32_t, const char*, std::int32_t, std::int32_t,
                              const NativeReplValue*, std::uint64_t, NativeReplValue*);
    using Write = void (*)(void*, std::int32_t, std::int32_t, const char*, std::uint64_t, double, double, double);
    using Read = native::Text* (*)(void*);
    using Panic = void (*)(void*, const char*, std::int32_t, std::int32_t, const char*);
    using CheckCall = void (*)(void*, std::int32_t, const char*, const char*, std::int32_t, std::int32_t);
    using NewObject = native::Object* (*)(std::int32_t, std::uint32_t, const char*, std::int32_t, std::int32_t);
    using DropObject = void (*)(void*, native::Object*, std::int32_t, std::int32_t);
    NativeReplLibrary(const Module& module, void* context, Dispatch dispatch, Write write, Read read,
                      Panic panic, CheckCall check_call, NewObject new_object, DropObject drop_object,
                      bool sanitize_native, bool cell = false);
    ~NativeReplLibrary();
    NativeReplLibrary(const NativeReplLibrary&) = delete;
    NativeReplLibrary& operator=(const NativeReplLibrary&) = delete;
    void call(Index function, std::int32_t depth, const NativeReplValue* args, NativeReplValue* result) const;
    void destroy(Index function, std::int32_t depth, native::Object* self) const;

private:
    using Call = void (*)(std::int32_t, const NativeReplValue*, NativeReplValue*);
    using Destroy = void (*)(std::int32_t, native::Object*);
    std::vector<Call> calls_;
    std::vector<Destroy> destructors_;
    void* handle_ = nullptr;
};
struct BuildBackendOptions {
    std::string backend = "standalone"; // "standalone" or "kcenon"
    std::vector<std::string> kcenon_adapters;
    std::string kcenon_prefix;
};

std::vector<std::string> resolve_kcenon_adapters_for_sources(const std::vector<std::string>& sources,
                                                             bool has_tasks,
                                                             const BuildBackendOptions& backend);
std::vector<std::string> resolve_native_kcenon_adapters(const Module& module, const BuildBackendOptions& backend);

void build_native(const Module& module, const std::string& source, const std::string& output,
                  const std::string& driver, bool hits, const RunOptions& options, bool sanitize_native,
                  const NativeRecording* recording = nullptr, bool release = false,
                  const std::string& target_triple = {}, const std::string& sysroot = {},
                  const std::vector<std::string>& link_flags = {},
                  const BuildBackendOptions& backend = {},
                  const std::string& cache_dir_override = {},
                  bool anti_attach = false);

// 주어진 바이트를 실행하지 않고, 비어 있는 전용 캐시로 다시 만든 호스트 릴리스와 비교한다.
bool matches_host_release(const Module& module, const std::string& source, const std::string& driver,
                          std::string_view bytes, const BuildBackendOptions& backend = {});

int run_native_exec(const Module& module, const std::string& source, const std::string& driver,
                    bool hits, const RunOptions& options,
                    const std::vector<std::string>& program_args,
                    const std::optional<std::string>& input_file = std::nullopt,
                    const BuildBackendOptions& backend = {});

struct NativeTestOutput { int status; std::string out, err; };
NativeTestOutput run_native_test(const Module& module, const std::string& source, const std::string& driver,
                                 const std::string& input, const RunOptions& options, bool release = false);

} // namespace salus::mir
