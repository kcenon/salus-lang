#pragma once

#include "mir.hpp"
#include "mir_precision.hpp"
#include "mir_verify.hpp"
#include "arc_storage.hpp"
#include "vector_retain.hpp"
#include "mir_reload.hpp"

#include "i32.hpp"
#include "integer_unit_convert.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "mir_breakpoints.hpp"
#include "native_text.hpp"
#include "scalar_io.hpp"
#include "units.hpp"
#include "spatial.hpp"
#include "sync_storage.hpp"
#include "scheduler.hpp"
#include "trace_hit.hpp"
#include "third_party/monocypher/monocypher.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>


namespace salus::mir::vm_detail {

// 불투명한 보호 바이트(Phi 또는 PatientId)이다. print/audit/compare가 이를 받아들이지 못하도록
// 출력 가능한 std::string과 의도적으로 구별한다.
struct Protected {
    std::string bytes;
};

// 검사된 슬롯 타입이 프레임 또는 변환 방향을 담는다.
using Point = std::array<double, 3>;
struct Affine {};

struct ArrayValue;
using ArrayHandle = std::shared_ptr<ArrayValue>;

struct FnRefValue {
    const Module* image = nullptr;
    Index function = none;
    std::shared_ptr<const CodeRevision> retained{};
    unsigned revision = 0;

    bool operator==(const FnRefValue& other) const noexcept {
        return image == other.image && function == other.function;
    }
};

// 변경 가능한 소유 집합체로, 구조체이거나 구조체에 도달하는 배열이다. 소유
// 슬롯은 유일한 소유 핸들을 가진다. 빌린 투영(필드, 인덱스로 접근한
// 요소, 소멸자 self)은 결코 해제되지 않는 추가 공유 핸들을 가진다.
struct Object;
using ObjectHandle = std::shared_ptr<Object>;

struct SliceValue {
    ArrayHandle array;
    ObjectHandle object;
    void* single_cell = nullptr;
    std::int32_t offset = 0;
    std::int32_t length = 0;
    std::uint64_t alloc_id = 0;
    std::uint64_t borrow_tag = 0;
};

struct RawPtrValue {
    void* cell = nullptr;
    std::weak_ptr<ArrayValue> array{};
    std::weak_ptr<Object> object{};
    std::int32_t offset = 0;
    std::size_t extent = 0;
    bool direct_struct = false;
    std::uint64_t alloc_id = 0;
    std::uint64_t borrow_tag = 0;
    bool from_raw_ptr = false;
    bool operator==(const RawPtrValue& other) const noexcept { return cell == other.cell; }
    bool operator!=(const RawPtrValue& other) const noexcept { return cell != other.cell; }
};

using Value = std::variant<std::monostate, std::int32_t, double, float, bool, std::string, Protected,
                           ArrayHandle, ObjectHandle, SliceValue, Point, Affine, I32Range, RawPtrValue, FnRefValue,
                           std::int8_t, std::int16_t, std::uint8_t, std::uint16_t, std::uint32_t, std::uint64_t, std::int64_t>;

// 공유 중에는 불변인 복사 배열이다. 반복 배열은 첫 쓰기 전까지 물리적 요소를
// 최대 하나만 저장한다. 리터럴 배열은 모든 요소를 저장한다.
struct ArrayValue {
    std::vector<Value> elements;
    std::uint64_t alloc_id = 0;
};

struct Object {
    std::shared_ptr<const CodeRevision> retained;
    const Module* origin; // 이 값의 형태와 소멸자 인덱스를 정의한다.
    Type type;
    Position created;            // MakeStruct 위치(또는 배열 생성 위치)이다.
    std::vector<Value> children; // 선언 순서대로 나열한 구조체 필드 또는 배열 요소이다.
    bool released = false;
    std::unique_ptr<live_io::Resource> resource;
    VectorRetainGap retain_gap{};
    std::shared_ptr<ArcStorage<ObjectHandle>> arc{};
    std::unique_ptr<salus::SyncResource> sync_resource;
    std::uint64_t alloc_id = 0;
    std::vector<std::uint64_t> field_alloc_ids{};
    ~Object();
};

struct VmSyncResource : salus::SyncResource {
    virtual bool take_on_drop(bool is_unwinding, Value& out_payload) noexcept {
        (void)out_payload;
        on_drop(is_unwinding);
        return false;
    }
};

struct VmGuardResource : VmSyncResource {
    virtual Value get_payload() const = 0;
    virtual Value swap_payload(Value&& next) = 0;
};

struct VmSecretResource final : VmSyncResource {
    std::vector<std::uint8_t> bytes;
    bool mlocked = false;

    explicit VmSecretResource(std::vector<std::uint8_t> b) : bytes(std::move(b)) {}

    bool try_mlock() noexcept {
        if (bytes.empty() || mlocked) return true;
        if (::mlock(bytes.data(), bytes.size()) == 0) {
            mlocked = true;
            return true;
        }
        return false;
    }

    void wipe_and_release() noexcept {
        if (!bytes.empty()) {
            crypto_wipe(bytes.data(), bytes.size());
            std::atomic_signal_fence(std::memory_order_seq_cst);
            if (mlocked) {
                (void)::munlock(bytes.data(), bytes.size());
                mlocked = false;
            }
            bytes.clear();
        }
    }

    void on_drop(bool) noexcept override { wipe_and_release(); }
    ~VmSecretResource() noexcept override { wipe_and_release(); }
};

struct VmMutexObjResource final : VmSyncResource {
    explicit VmMutexObjResource(std::shared_ptr<salus::MutexState<Value>> s) : state(std::move(s)) {}
    bool take_on_drop(bool is_unwinding, Value& out_payload) noexcept override {
        (void)is_unwinding;
        if (state.use_count() == 1) {
            std::lock_guard<std::mutex> lk(state->mu);
            out_payload = std::exchange(state->payload, Value{});
            return std::holds_alternative<ObjectHandle>(out_payload);
        }
        return false;
    }
    std::shared_ptr<salus::MutexState<Value>> state;
};

struct VmMutexGuardResource final : VmGuardResource {
    explicit VmMutexGuardResource(std::shared_ptr<salus::MutexState<Value>> s) : state(std::move(s)) {}
    ~VmMutexGuardResource() override { on_drop(false); }
    void on_drop(bool is_unwinding) noexcept override {
        if (!released) {
            released = true;
            state->unlock(is_unwinding);
        }
    }
    Value get_payload() const override { return state->payload; }
    Value swap_payload(Value&& next) override { return std::exchange(state->payload, std::move(next)); }
    std::shared_ptr<salus::MutexState<Value>> state;
    bool released = false;
};

struct VmRwLockObjResource final : VmSyncResource {
    explicit VmRwLockObjResource(std::shared_ptr<salus::RwLockState<Value>> s) : state(std::move(s)) {}
    bool take_on_drop(bool is_unwinding, Value& out_payload) noexcept override {
        (void)is_unwinding;
        if (state.use_count() == 1) {
            std::lock_guard<std::mutex> lk(state->mu);
            out_payload = std::exchange(state->payload, Value{});
            return std::holds_alternative<ObjectHandle>(out_payload);
        }
        return false;
    }
    std::shared_ptr<salus::RwLockState<Value>> state;
};

struct VmRwLockReadGuardResource final : VmGuardResource {
    explicit VmRwLockReadGuardResource(std::shared_ptr<salus::RwLockState<Value>> s) : state(std::move(s)) {}
    ~VmRwLockReadGuardResource() override { on_drop(false); }
    void on_drop(bool is_unwinding) noexcept override {
        (void)is_unwinding;
        if (!released) {
            released = true;
            state->unlock_read();
        }
    }
    Value get_payload() const override { return state->payload; }
    Value swap_payload(Value&&) override { return Value{}; }
    std::shared_ptr<salus::RwLockState<Value>> state;
    bool released = false;
};

struct VmRwLockWriteGuardResource final : VmGuardResource {
    explicit VmRwLockWriteGuardResource(std::shared_ptr<salus::RwLockState<Value>> s) : state(std::move(s)) {}
    ~VmRwLockWriteGuardResource() override { on_drop(false); }
    void on_drop(bool is_unwinding) noexcept override {
        if (!released) {
            released = true;
            state->unlock_write(is_unwinding);
        }
    }
    Value get_payload() const override { return state->payload; }
    Value swap_payload(Value&& next) override { return std::exchange(state->payload, std::move(next)); }
    std::shared_ptr<salus::RwLockState<Value>> state;
    bool released = false;
};

struct Frame {
    const Module* image;
    const Function* function;
    unsigned revision;
    std::shared_ptr<const CodeRevision> retained;
    std::shared_ptr<int> async_lease;
    std::vector<Value> slots;
    Index pc = 0;
    Index result_slot = none; // 반환값을 받는 호출자 슬롯이다.
    std::uint64_t debug_id = 0; // 디버거 아래에서 호출마다 고유하다.
    Index site = none;          // 이 프레임의 가장 최근 Site이다(디버그 lowering).
    Index debug_pc = none;      // 중단된 호출이나 채널 연산을 포함한 활성 명령이다.
    std::shared_ptr<const CallRequirements> call_lease{};
    bool in_phi_map = false;
    std::uint64_t precise_frame_id = 0;
    std::vector<std::uint64_t> slot_alloc_ids{};
};


using Halt = coop::Halt;
constexpr int destructor_call_limit = call_limit + cleanup_call_reserve;

void write_hit(const Module& module, std::ostream& out, std::ostream& hits, std::string_view point, Position pos);

class Machine;

enum class FastOp : std::uint8_t {
    Fallback,
    ConstI8, ConstI16, ConstI32, ConstU8, ConstU16, ConstU32, ConstU64, ConstI64, ConstF64, ConstBool, ConstString,
    CopyScalar,
    AddI32, SubI32, MulI32, DivI32, ModI32, NegI32,
    AddF64, SubF64, MulF64, DivF64, NegF64, ScaleMulF64,
    LtI32, LeI32, GtI32, GeI32, EqI32, NeI32,
    LtU16, LeU16, GtU16, GeU16, EqU16, NeU16,
    LtF64, LeF64, GtF64, GeF64, EqF64, NeF64,
    NotBool, EqBool, NeBool,
    TextParseIntOk, TextParseIntValue,
    FieldRead, GuardCheck,
    BranchBool, Jump,
    RangeHasNext, RangeTake,
    CallSimple,
    ReturnSimple,
};

struct FastInst {
    FastOp op = FastOp::Fallback;
    std::uint8_t argc = 0;
    std::uint16_t flags = 0;
    Index dst = none;
    Index a = none;
    Index b = none;
    union {
        std::int64_t i64;
        double f64;
    } imm{0};
};

using FastInstCache = std::unordered_map<const Function*, std::vector<FastInst>>;

struct MirTaskSession {
    const Module& module;
    const RunOptions& options;
    std::ostream& out;
    std::ostream& audit;
    std::ostream* hits;
    Debugger* debugger;
    const std::function<void()>* before_input;
    std::map<std::int32_t, std::shared_ptr<coop::Channel>> channels;
    std::map<std::int32_t, std::shared_ptr<coop::Group>> groups;
    std::map<std::int32_t, coop::AtomicI32> atomics;
    std::int32_t next_handle = 0;
    FastInstCache fast_cache;
    bool mask_output = false;
    std::shared_ptr<PrecisionState> precision;
    // Destroy scheduler tasks BEFORE channels/groups/atomics/fast_cache (TaskGuard reads them on unwind).
    coop::Scheduler scheduler;

    MirTaskSession(const Module& mod, const RunOptions& opts, coop::TaskHit observe,
                   std::ostream& o, std::ostream& a, std::ostream* h, Debugger* dbg,
                   const std::function<void()>* before)
        : module(mod), options(opts), out(o), audit(a), hits(h), debugger(dbg), before_input(before),
          precision(opts.precise
                        ? std::make_shared<PrecisionState>(
                              mod, static_cast<PrecisionTimeline*>(opts.precise_timeline.get()))
                        : nullptr),
          scheduler(opts, std::move(observe)) {}

    std::int32_t alloc_handle() {
        if (next_handle == std::numeric_limits<std::int32_t>::max())
            throw std::overflow_error("task handle space exhausted");
        return ++next_handle;
    }
};


class Machine {
public:
    Machine(const Module& module, std::ostream& out, std::ostream& audit, std::ostream* hits,
            Debugger* debugger, const std::function<void()>* before_input = nullptr,
            std::shared_ptr<const CodeRevision> job_image = {}, MirTaskSession* session = nullptr,
            bool show_strings = false, bool precise = false, PrecisionTimeline* timeline = nullptr)
        : module_(module), out_(out), audit_(audit), hits_(hits), debugger_(debugger),
          before_input_(before_input), job_image_(std::move(job_image)), session_(session),
          show_strings_(show_strings || (session && session->options.debug_show_strings)),
          owned_precision_((!session && precise) ? std::make_shared<PrecisionState>(module, timeline) : nullptr),
          precision_(session ? session->precision.get() : owned_precision_.get()),
          fast_cache_ptr_(session ? &session->fast_cache : &local_fast_cache_) {}

    // 주어진 인수로 `function_index`를 새 태스크 루트로 실행한다.
    Value run_task(Index function_index, std::vector<Value> arguments,
                   std::shared_ptr<const CodeRevision> local_image = {});
    int run_entry();

    coop::Routine<int> run_frames_async(std::size_t base);

    void finish_task_scopes();

    void unwind_scopes_to(std::size_t target_depth);

    const std::shared_ptr<coop::Group>& cancellation() const noexcept;
    void push_root_frame(const Module& origin, Index index, std::shared_ptr<const CodeRevision> local_image);
    Frame& back_frame();
    Value& final_result_ref();
    void start_debug_task(const std::function<void()>& register_panic);
    void finish_debug_task() const noexcept;
    void debug_panic(const char* kind, Position pos);
    void drop_entry_value(Value v);
    void drop_session_bindings(std::vector<Value>& values);
    void drain_session_channels();
    void set_mask_output(bool mask) noexcept { mask_output_ = mask; }
    void set_repl_outputs(std::vector<Value>* outputs,
                          std::vector<std::optional<std::size_t>>* cell_targets = nullptr) noexcept {
        repl_outputs_ = outputs;
        repl_cell_ref_targets_ = cell_targets;
    }
    static void display(const Module& module, std::string& text, Type type, std::string_view unit, const Value& value);

private:
    const Module& module_;
    std::ostream& out_;
    std::ostream& audit_;
    std::ostream* hits_;
    Debugger* debugger_;       // 디버그 세션 밖에서는 null이다.
    const std::function<void()>* before_input_;
    std::shared_ptr<const CodeRevision> job_image_; // CPU 작업 제출 시 검사한 리비전이다.
    MirTaskSession* session_ = nullptr;
    std::uint64_t task_ = 0;   // 이 머신의 디버그 태스크 id이다.
    std::deque<Frame> frames_; // push 이후에도 안정적인 참조이다.
    std::vector<std::vector<Value>> slot_pool_; // 프레임 슬롯 버퍼 재사용 풀(호출당 힙 할당 회피).
    std::vector<ObjectHandle> object_pool_;     // 해제된 Object 재사용 풀(열거형/구조체 힙 할당 회피).
    Value final_result_;
    int unwinding_ = 0;
    std::function<void()> panic_notifier_;
    int in_destructor_ = 0;
    std::shared_ptr<coop::Group> cancellation_;
    std::vector<std::int32_t> opened_scopes_;
    bool show_strings_ = false;
    bool mask_output_ = false;
    std::shared_ptr<PrecisionState> owned_precision_;
    PrecisionState* precision_ = nullptr;
    std::vector<Value>* repl_outputs_ = nullptr;
    std::vector<std::optional<std::size_t>>* repl_cell_ref_targets_ = nullptr;
    FastInstCache local_fast_cache_;
    FastInstCache* fast_cache_ptr_;

    void capture_repl_outputs(Frame& frame);

    const std::vector<FastInst>& get_fast_code(const Module& image, const Function& fn);

    static void set_i32(Value& slot, std::int32_t v) noexcept;

    static void set_f64(Value& slot, double v) noexcept;

    static void set_bool(Value& slot, bool v) noexcept;

    std::istream& input_stream() const;

    void store_live_io_result(Frame& frame, const Instruction& inst, live_io::Result result);

    // 소멸 적중의 pos는 값을 만든 위치(Object::created)이므로 다른 파일에서 옮기거나 해제해도 생성 파일을 쓴다.
    void hit(std::string_view event, Position pos);

    [[noreturn]] void fail(const char* kind, Position pos, std::string message);

    [[noreturn]] void halt(const Diagnostic& secondary);

    std::vector<Value> acquire_slots(std::size_t count);

    void pop_frame();

    void push_frame(const Module& origin, Index index, Index result_slot,
                    std::shared_ptr<const CodeRevision> local_closure_image = {});

    // -- 디버깅 -------------------------------------------------------------

    struct RenderedValue {
        std::string text;
        std::vector<DebugLocal> children{};
    };

    static std::string sanitize_debug_text(std::string_view raw);

    static std::string debug_type_name(const Module& module, Type type, std::string_view unit, bool masked);

    RenderedValue render_value(const Module& module, const Value& value, Type type, std::string_view unit,
                               bool masked, int depth) const;

    // 바인딩의 표시 텍스트 및 안전하게 검사 가능한 자식 목록을 만든다.
    // PHI/PatientId는 항상 마스킹되며, 일반 문자열은 show_strings_ 옵션 시에만 표시된다.
    RenderedValue render(const Frame& frame, const Binding& binding) const;

    // 이 태스크의 프레임을 가장 안쪽부터 나열한다. 호출자는 자신이 중단된
    // site를 보고한다. 보이는 각 이름의 가장 안쪽 바인딩만
    // 선언 순서대로 나열한다.
    // 오류로 멈춘 경우 가장 위 프레임에 실제 실패 위치를 표시한다. 호출자의 다음 명령 위치와 혼동하지 않게 한다.
    std::vector<DebugFrame> debug_stack(std::optional<Position> fault = std::nullopt) const;

    void panic(const char* kind, Position pos);

    bool test_condition(const Frame& frame, const DebugPredicate& predicate) const;

    void site(Frame& frame, const Instruction& inst);

    static const Value& slot(const Frame& frame, Index index);

    static const Value& arg(const Frame& frame, const Instruction& inst, std::size_t i);

    void store(Frame& frame, Index dst, Value value);

    void propagate_slot_taint(Frame& frame, Index dst, std::optional<Position> origin);
    void check_precise_access(const RawPtrValue& rp, bool is_write, std::optional<Type> access_type,
                              std::size_t count, Position pos);

    template <typename T>
    static const T& as(const Value& value) {
        if (const T* p = std::get_if<T>(&value)) {
            return *p;
        }
        throw std::logic_error("mir::run: operand has unexpected type");
    }

    bool try_eval_builtin_crypto_extern(Frame& frame, const Instruction& inst, const Module::ExternDecl& ext);

    // -- 소유권: 이동과 비우기 -------------------------------------

    // 슬롯에서 값을 이동하고 슬롯을 비워 둔다.
    static Value take(Frame& frame, Index index);

    // 이동 전용 값은 공유 소유권 이전 표에 따라 이동하거나 빌린다.
    Value operand(Frame& frame, const Instruction& inst, std::size_t arg_index,
                  const Function* indirect_callee = nullptr);

    // 각 정리 단계를 순서대로 한 번씩 실행한다. 기존 되감기 밖에서 처음 발생한
    // 패닉이 주 패닉이 된다. 이후 나머지 단계는 되감기 상태에서 실행되고
    // 주 패닉이 전파된다. 되감기 중 패닉이 발생하면 정지한다.
    template <class StepFn>
    // 정리 단계에서 예외가 발생해도 남은 정리 항목을 처리한다. 최초 실패를 보존해 정리가 끝난 뒤 호출자에게 전달한다.
    void cleanup(std::size_t count, StepFn&& fn) {
        std::optional<Diagnostic> primary;
        for (std::size_t i = 0; i < count; ++i) {
            try {
                fn(i);
            } catch (const Diagnostic& d) {
                if (unwinding_ > 0) {
                    halt(d);
                }
                primary = d;
                ++unwinding_;
            }
        }
        if (primary) {
            --unwinding_;
            throw *primary;
        }
    }

    void drop_value(Value value);

    // 구조체는 빌린 self로 소멸자를 실행한 뒤 자식을 선언의 역순으로
    // 해제한다. 배열은 인덱스의 역순으로 해제한다. 깊은 재귀 소유 구조체(Box<Tree>)도
    // C++ 호출 스택을 소모하지 않도록 명시적 LIFO 작업 스택으로 반복 해제한다.
    void release(const ObjectHandle& object);

    struct Counter {
        int& count;
        explicit Counter(int& c) : count(c) { ++count; }
        ~Counter() { --count; }
        Counter(const Counter&) = delete;
        Counter& operator=(const Counter&) = delete;
    };

    // lowering된 소멸자 프레임을 빌린 self에 대해 동기적으로 실행한다.
    void invoke_destructor(Index function_index, const ObjectHandle& self);

    // `base` 위의 프레임에서 살아 있는 모든 소유 슬롯을 가장 새 프레임부터 해제하며,
    // 각 프레임에서는 할당의 역순으로 해제하고 보호된 결과는 마지막에 해제한다.
    void unwind_frames(std::size_t base);

    bool run_fast(std::size_t base, bool stop_on_fallback = false);

    // 이 호출이 추가한 프레임 범위만 되감는다. 언와인드 중 또 실패하면 이중 패닉 경로로 처리한다.
    // 정상 경로의 매 명령어마다 try/catch 프레임 진입 비용을 피하기 위해 루프 바깥에 둔다.
    void run_frames(std::size_t base);

    // -- 스칼라 -------------------------------------------------------------

    [[noreturn]] void i32_fail(bool zero, char op, Position pos);

    std::int32_t checked_i32(char op, std::int32_t left, std::int32_t right, Position pos);

    [[noreturn]] void integer_diag_fail(const Diagnostic& d, const char* hit_point, const char* panic_kind,
                                          Position pos);

    std::int64_t checked_i64(char op, std::int64_t left, std::int64_t right, Position pos);

    std::uint32_t checked_u32(char op, std::uint32_t left, std::uint32_t right, Position pos);

    std::int8_t checked_i8(char op, std::int8_t left, std::int8_t right, Position pos);

    std::int16_t checked_i16(char op, std::int16_t left, std::int16_t right, Position pos);

    std::uint64_t checked_u64(char op, std::uint64_t left, std::uint64_t right, Position pos);

    std::uint64_t checked_usize(char op, std::uint64_t left, std::uint64_t right, Position pos);

    Value checked_bit(std::string_view op, Type lhs_type, const Value& left, const Value& right, Position pos);

    Value unary(const Instruction& inst, const Value& operand);

    static std::int64_t integer_value(const Value& value);

    static Value integer_slot(Type type, std::int64_t value);

    template <typename T>
    static Value compare(std::string_view op, const T& a, const T& b) {
        if (op.size() == 2 && op[1] == '=') {
            if (op[0] == '=') return a == b;
            if (op[0] == '!') return a != b;
            if constexpr ((std::is_integral_v<T> && !std::is_same_v<T, bool>) || std::is_floating_point_v<T>) {
                if (op[0] == '<') return a <= b;
                if (op[0] == '>') return a >= b;
            }
        } else if (op.size() == 1) {
            if constexpr ((std::is_integral_v<T> && !std::is_same_v<T, bool>) || std::is_floating_point_v<T>) {
                if (op[0] == '<') return a < b;
                if (op[0] == '>') return a > b;
            }
        }
        throw std::logic_error("mir::run: unsupported comparison " + std::string(op));
    }

    static bool is_arithmetic(std::string_view op);

    Value binary(const Instruction& inst, Type lhs_type, const Value& left, const Value& right);

    void print(const Frame& frame, const Instruction& inst, const Value& value);

    void format(Frame& frame, const Instruction& inst);

    // -- 집합체 ------------------------------------------------------------

    const ArrayShape& array_shape(const Frame& frame, Index slot) const;

    void make_object(Frame& frame, const Instruction& inst, std::size_t count);

    void make_array(Frame& frame, const Instruction& inst);

    void index_array(Frame& frame, const Instruction& inst);

    void array_set(Frame& frame, const Instruction& inst);

    void make_struct(Frame& frame, const Instruction& inst);

    Object& struct_operand(const Frame& frame, const Instruction& inst);

    void field(Frame& frame, const Instruction& inst);

    // 소유 필드를 꺼낸 뒤 원래 슬롯을 빈 값으로 만든다. 이후 구조체가 해제될 때 꺼내 간 필드까지 다시 정리하지 않게 한다.
    void take_field(Frame& frame, const Instruction& inst);

    static Value clone_copy_value(const Value& v);

    void guard(const Instruction& inst, const Frame& frame);

    // -- 태스크 ---------------------------------------------------------------

    void spawn(Frame&, const Instruction&);

    void step();
};

coop::Routine<int> run_mir_task(
    MirTaskSession* session,
    const Module* origin,
    Index function_index,
    std::vector<Value> arguments,
    std::shared_ptr<const CodeRevision> local_image,
    std::shared_ptr<const CodeRevision> job_image,
    std::shared_ptr<int> lease,
    bool is_job,
    bool is_entry);

} // namespace salus::mir::vm_detail
