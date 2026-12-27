#include "mir.hpp"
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

namespace salus::mir {

namespace {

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
};

struct RawPtrValue {
    void* cell = nullptr;
    std::weak_ptr<ArrayValue> array{};
    std::weak_ptr<Object> object{};
    std::int32_t offset = 0;
    std::size_t extent = 0;
    bool direct_struct = false;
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
};

Object::~Object() {
    if (children.empty() && !arc && !sync_resource) return;
    thread_local bool draining = false;
    thread_local std::vector<ObjectHandle> work;
    thread_local std::vector<ArrayHandle> arr_work;
    auto enqueue_value = [&](Value& v) {
        if (auto* obj = std::get_if<ObjectHandle>(&v)) {
            if (*obj) work.push_back(std::move(*obj));
        } else if (auto* sl = std::get_if<SliceValue>(&v)) {
            if (sl->object) work.push_back(std::move(sl->object));
            if (sl->array) arr_work.push_back(std::move(sl->array));
            sl->single_cell = nullptr;
        } else if (auto* arr = std::get_if<ArrayHandle>(&v)) {
            if (*arr) arr_work.push_back(std::move(*arr));
        }
    };
    auto drain_fields = [&](Object& obj) {
        std::vector<Value> fields = std::move(obj.children);
        obj.children.clear();
        for (auto it = fields.rbegin(); it != fields.rend(); ++it) enqueue_value(*it);
        if (auto res = std::move(obj.sync_resource)) {
            if (auto* vm_res = dynamic_cast<VmSyncResource*>(res.get())) {
                Value dead_payload;
                if (vm_res->take_on_drop(std::uncaught_exceptions() > 0, dead_payload)) {
                    enqueue_value(dead_payload);
                }
            }
        }
        if (auto a = std::move(obj.arc)) {
            if (a->release() && a->box) work.push_back(std::move(a->box));
        }
    };
    drain_fields(*this);
    if (draining) return;
    draining = true;
    struct ResetGuard {
        bool& flag;
        ~ResetGuard() { flag = false; }
    } reset{draining};
    while (!work.empty() || !arr_work.empty()) {
        if (!work.empty()) {
            ObjectHandle cur = std::move(work.back());
            work.pop_back();
            if (cur && cur.use_count() == 1) drain_fields(*cur);
        } else {
            ArrayHandle cur_arr = std::move(arr_work.back());
            arr_work.pop_back();
            if (cur_arr && cur_arr.use_count() == 1) {
                std::vector<Value> els = std::move(cur_arr->elements);
                cur_arr->elements.clear();
                for (auto it = els.rbegin(); it != els.rend(); ++it) enqueue_value(*it);
            }
        }
    }
}

// 이미 되감기 중에 발생한 패닉은 이후의 모든 정리를 건너뛰고,
// 공유 coop::Halt를 통해 모든 협조적 태스크를 즉시 정지시킨다.
using Halt = coop::Halt;

constexpr int destructor_call_limit = call_limit + cleanup_call_reserve;

// 일반 출력을 먼저 flush해 히트 로그와 출력의 순서를 맞춘다. 로컬 모듈을 연결한 모듈(sources가 있음)은
// 모든 적중을 파일 번호와 진단 경로가 있는 JSON 줄로 쓰고, 단일 파일 모듈은 이전 형식을 그대로 쓴다.
void write_hit(const Module& module, std::ostream& out, std::ostream& hits, std::string_view point, Position pos) {
    out.flush();
    if (module.sources.empty()) {
        hits << legacy_hit_line(point, pos.line, pos.column);
    } else {
        const std::uint32_t file = pos.file < module.sources.size() ? pos.file : 0;
        hits << linked_hit_line(point, file, module.sources[file], pos.line, pos.column);
    }
    hits.flush();
}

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
    // Destroy scheduler tasks BEFORE channels/groups/atomics/fast_cache (TaskGuard reads them on unwind).
    coop::Scheduler scheduler;

    MirTaskSession(const Module& mod, const RunOptions& opts, coop::TaskHit observe,
                   std::ostream& o, std::ostream& a, std::ostream* h, Debugger* dbg,
                   const std::function<void()>* before)
        : module(mod), options(opts), out(o), audit(a), hits(h), debugger(dbg), before_input(before),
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
            bool show_strings = false)
        : module_(module), out_(out), audit_(audit), hits_(hits), debugger_(debugger),
          before_input_(before_input), job_image_(std::move(job_image)), session_(session),
          show_strings_(show_strings || (session && session->options.debug_show_strings)),
          fast_cache_ptr_(session ? &session->fast_cache : &local_fast_cache_) {}

    // 주어진 인수로 `function_index`를 새 태스크 루트로 실행한다.
    Value run_task(Index function_index, std::vector<Value> arguments,
                   std::shared_ptr<const CodeRevision> local_image = {});
    int run_entry();

    coop::Routine<int> run_frames_async(std::size_t base);

    void finish_task_scopes() {
        unwind_scopes_to(0);
    }

    void unwind_scopes_to(std::size_t target_depth) {
        if (!session_) return;
        while (opened_scopes_.size() > target_depth) {
            const std::int32_t id = opened_scopes_.back();
            opened_scopes_.pop_back();
            auto git = session_->groups.find(id);
            if (git != session_->groups.end()) {
                session_->scheduler.leave_scope(git->second);
                session_->groups.erase(git);
            }
        }
    }

    const std::shared_ptr<coop::Group>& cancellation() const noexcept { return cancellation_; }
    void push_root_frame(const Module& origin, Index index, std::shared_ptr<const CodeRevision> local_image) {
        push_frame(origin, index, none, std::move(local_image));
    }
    Frame& back_frame() { return frames_.back(); }
    Value& final_result_ref() { return final_result_; }
    void start_debug_task(const std::function<void()>& register_panic) {
        if (!debugger_) return;
        task_ = debugger_->task_started();
        register_panic();
    }
    void finish_debug_task() const noexcept {
        if (debugger_) debugger_->task_finished(task_);
    }
    void debug_panic(const char* kind, Position pos) { panic(kind, pos); }
    void drop_entry_value(Value v) { drop_value(std::move(v)); }
    void drain_session_channels() {
        if (!session_) return;
        for (auto& entry : session_->channels) {
            auto& ch = entry.second;
            while (!ch->buffer.empty()) {
                auto item = std::move(ch->buffer.front());
                ch->buffer.pop_front();
                if (item.boxed) {
                    auto val = std::static_pointer_cast<Value>(item.boxed);
                    drop_value(std::move(*val));
                }
            }
        }
    }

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
    FastInstCache local_fast_cache_;
    FastInstCache* fast_cache_ptr_;

    const std::vector<FastInst>& get_fast_code(const Module& image, const Function& fn) {
        auto it = fast_cache_ptr_->find(&fn);
        if (it != fast_cache_ptr_->end()) return it->second;
        std::vector<FastInst> out;
        out.resize(fn.code.size());
        const auto slot_is = [&](Index idx, Type::Kind k) {
            return idx < fn.slots.size() && fn.slots[idx].kind == k;
        };
        for (std::size_t i = 0; i < fn.code.size(); ++i) {
            const Instruction& ins = fn.code[i];
            FastInst& fi = out[i];
            switch (ins.op) {
            case Op::Integer:
                if (ins.dst < fn.slots.size()) {
                    switch (fn.slots[ins.dst].kind) {
                    case Type::I8:  fi.op = FastOp::ConstI8;  break;
                    case Type::I16: fi.op = FastOp::ConstI16; break;
                    case Type::I32: fi.op = FastOp::ConstI32; break;
                    case Type::U8:  fi.op = FastOp::ConstU8;  break;
                    case Type::U16: fi.op = FastOp::ConstU16; break;
                    case Type::Char:
                    case Type::U32: fi.op = FastOp::ConstU32; break;
                    case Type::USize:
                    case Type::U64: fi.op = FastOp::ConstU64; break;
                    case Type::I64: fi.op = FastOp::ConstI64; break;
                    default: break;
                    }
                    if (fi.op != FastOp::Fallback) {
                        fi.dst = ins.dst;
                        fi.imm.i64 = ins.integer;
                    }
                }
                break;
            case Op::String:
                if (ins.dst < fn.slots.size()) {
                    fi.op = FastOp::ConstString;
                    fi.dst = ins.dst;
                }
                break;
            case Op::Float:
                if (slot_is(ins.dst, Type::F64) && std::isfinite(ins.number)) {
                    fi.op = FastOp::ConstF64;
                    fi.dst = ins.dst;
                    fi.imm.f64 = ins.number;
                }
                break;
            case Op::Boolean:
                fi.op = FastOp::ConstBool;
                fi.dst = ins.dst;
                fi.imm.i64 = ins.integer != 0 ? 1 : 0;
                break;
            case Op::Copy:
            case Op::Bind:
                if (ins.args.size() == 1 && ins.args[0] < fn.slots.size() && ins.dst < fn.slots.size() &&
                    !image.owns(fn.slots[ins.args[0]]) && !image.owns(fn.slots[ins.dst])) {
                    fi.op = FastOp::CopyScalar;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                }
                break;
            case Op::Scale:
                if (ins.args.size() == 1 && ins.offset == 0.0 && slot_is(ins.args[0], Type::F64) &&
                    slot_is(ins.dst, Type::F64)) {
                    fi.op = FastOp::ScaleMulF64;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                    fi.imm.f64 = ins.number;
                }
                break;
            case Op::Unary:
                if (ins.args.size() == 1) {
                    if (ins.text == "!" && slot_is(ins.args[0], Type::Bool)) {
                        fi.op = FastOp::NotBool;
                        fi.dst = ins.dst;
                        fi.a = ins.args[0];
                    } else if (ins.text == "-" && slot_is(ins.args[0], Type::I32)) {
                        fi.op = FastOp::NegI32;
                        fi.dst = ins.dst;
                        fi.a = ins.args[0];
                    } else if (ins.text == "-" && slot_is(ins.args[0], Type::F64)) {
                        fi.op = FastOp::NegF64;
                        fi.dst = ins.dst;
                        fi.a = ins.args[0];
                    }
                }
                break;
            case Op::Binary:
                if (ins.args.size() == 2) {
                    const Index lhs = ins.args[0];
                    const Index rhs = ins.args[1];
                    const std::string_view op = ins.text;
                    if (slot_is(lhs, Type::I32) && slot_is(rhs, Type::I32)) {
                        if (op == "+") fi.op = FastOp::AddI32;
                        else if (op == "-") fi.op = FastOp::SubI32;
                        else if (op == "*") fi.op = FastOp::MulI32;
                        else if (op == "/") fi.op = FastOp::DivI32;
                        else if (op == "%") fi.op = FastOp::ModI32;
                        else if (op == "<") fi.op = FastOp::LtI32;
                        else if (op == "<=") fi.op = FastOp::LeI32;
                        else if (op == ">") fi.op = FastOp::GtI32;
                        else if (op == ">=") fi.op = FastOp::GeI32;
                        else if (op == "==") fi.op = FastOp::EqI32;
                        else if (op == "!=") fi.op = FastOp::NeI32;
                        if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                    } else if (slot_is(lhs, Type::F64) && slot_is(rhs, Type::F64)) {
                        if (op == "+") fi.op = FastOp::AddF64;
                        else if (op == "-") fi.op = FastOp::SubF64;
                        else if (op == "*") fi.op = FastOp::MulF64;
                        else if (op == "/") fi.op = FastOp::DivF64;
                        else if (op == "<") fi.op = FastOp::LtF64;
                        else if (op == "<=") fi.op = FastOp::LeF64;
                        else if (op == ">") fi.op = FastOp::GtF64;
                        else if (op == ">=") fi.op = FastOp::GeF64;
                        else if (op == "==") fi.op = FastOp::EqF64;
                        else if (op == "!=") fi.op = FastOp::NeF64;
                        if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                    } else if (slot_is(lhs, Type::U16) && slot_is(rhs, Type::U16)) {
                        if (op == "<") fi.op = FastOp::LtU16;
                        else if (op == "<=") fi.op = FastOp::LeU16;
                        else if (op == ">") fi.op = FastOp::GtU16;
                        else if (op == ">=") fi.op = FastOp::GeU16;
                        else if (op == "==") fi.op = FastOp::EqU16;
                        else if (op == "!=") fi.op = FastOp::NeU16;
                        if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                    } else if (slot_is(lhs, Type::Bool) && slot_is(rhs, Type::Bool)) {
                        if (op == "==") fi.op = FastOp::EqBool;
                        else if (op == "!=") fi.op = FastOp::NeBool;
                        if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                    }
                }
                break;
            case Op::TextParseIntOk:
                if (ins.args.size() == 1 && ins.dst < fn.slots.size()) {
                    fi.op = FastOp::TextParseIntOk;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                    fi.imm.i64 = ins.integer;
                }
                break;
            case Op::TextParseIntValue:
                if (ins.args.size() == 1 && ins.dst < fn.slots.size() && ins.integer >= 0 && ins.integer <= 7) {
                    fi.op = FastOp::TextParseIntValue;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                    fi.imm.i64 = ins.integer;
                }
                break;
            case Op::Field:
                if (ins.args.size() == 1 && ins.dst < fn.slots.size() &&
                    ins.args[0] < fn.slots.size() && fn.slots[ins.args[0]].kind != Type::Ref) {
                    fi.op = FastOp::FieldRead;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                    fi.b = ins.target;
                }
                break;
            case Op::Guard:
                if (ins.args.size() == 1 && slot_is(ins.args[0], Type::Bool)) {
                    fi.op = FastOp::GuardCheck;
                    fi.a = ins.args[0];
                }
                break;
            case Op::Branch:
                if (ins.args.size() == 1 && slot_is(ins.args[0], Type::Bool)) {
                    fi.op = FastOp::BranchBool;
                    fi.a = ins.args[0];
                    fi.b = ins.target;
                    fi.dst = ins.otherwise;
                }
                break;
            case Op::Jump:
                fi.op = FastOp::Jump;
                fi.dst = ins.target;
                break;
            case Op::RangeHasNext:
                if (ins.args.size() == 1) {
                    fi.op = FastOp::RangeHasNext;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                }
                break;
            case Op::RangeTake:
                if (ins.args.size() == 1) {
                    fi.op = FastOp::RangeTake;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                }
                break;
            case Op::Call:
                if (!ins.local_closure_call && ins.target < image.functions.size() && ins.args.size() <= 2) {
                    const Function& callee = image.functions[ins.target];
                    if (callee.owners.empty() && callee.parameters == ins.args.size() &&
                        callee.parameters <= callee.slots.size()) {
                        fi.op = FastOp::CallSimple;
                        fi.argc = static_cast<std::uint8_t>(ins.args.size());
                        fi.dst = ins.dst;
                        fi.a = ins.args.size() >= 1 ? ins.args[0] : none;
                        fi.b = ins.args.size() >= 2 ? ins.args[1] : none;
                        fi.imm.i64 = static_cast<std::int64_t>(ins.target);
                    }
                }
                break;
            case Op::Return:
                if (fn.owners.empty() && fn.protected_result == none) {
                    fi.op = FastOp::ReturnSimple;
                    fi.argc = ins.args.empty() ? 0 : 1;
                    fi.a = ins.args.empty() ? none : ins.args[0];
                }
                break;
            default:
                break;
            }
        }
        return fast_cache_ptr_->emplace(&fn, std::move(out)).first->second;
    }

    static void set_i32(Value& slot, std::int32_t v) noexcept {
        if (auto* p = std::get_if<std::int32_t>(&slot)) *p = v;
        else slot.emplace<std::int32_t>(v);
    }

    static void set_f64(Value& slot, double v) noexcept {
        if (auto* p = std::get_if<double>(&slot)) *p = v;
        else slot.emplace<double>(v);
    }

    static void set_bool(Value& slot, bool v) noexcept {
        if (auto* p = std::get_if<bool>(&slot)) *p = v;
        else slot.emplace<bool>(v);
    }

    std::istream& input_stream() const {
        return (session_ && session_->options.input) ? *session_->options.input : std::cin;
    }

    void store_live_io_result(Frame& frame, const Instruction& inst, live_io::Result result) {
        if (result.resource) {
            auto object = std::make_shared<Object>();
            object->origin = frame.image;
            object->type = frame.function->slots.at(inst.dst);
            object->created = inst.pos;
            object->resource = std::move(result.resource);
            store(frame, inst.dst, std::move(object));
        } else if (result.text) {
            store(frame, inst.dst, std::move(*result.text));
        } else if (result.has_i64) {
            if (inst.dst != none) store(frame, inst.dst, result.integer64);
        } else if (inst.dst != none) {
            store(frame, inst.dst, result.integer);
        }
    }

    // 소멸 적중의 pos는 값을 만든 위치(Object::created)이므로 다른 파일에서 옮기거나 해제해도 생성 파일을 쓴다.
    void hit(std::string_view event, Position pos) {
        if (hits_ != nullptr) write_hit(module_, out_, *hits_, event, pos);
    }

    [[noreturn]] void fail(const char* kind, Position pos, std::string message) {
        out_.flush();
        if (unwinding_ == 0 && panic_notifier_) {
            auto notifier = std::move(panic_notifier_);
            panic_notifier_ = {};
            notifier();
        }
        panic(kind, pos);
        throw Diagnostic{pos, "E_RUNTIME", std::move(message)};
    }

    [[noreturn]] void halt(const Diagnostic& secondary) {
        out_.flush();
        throw Halt{Diagnostic{secondary.pos, "E_RUNTIME",
                              "double panic while unwinding: " + secondary.message}};
    }

    std::vector<Value> acquire_slots(std::size_t count) {
        std::vector<Value> slots;
        if (!slot_pool_.empty()) {
            slots = std::move(slot_pool_.back());
            slot_pool_.pop_back();
        }
        slots.resize(count);
        return slots;
    }

    void pop_frame() {
        auto slots = std::move(frames_.back().slots);
        frames_.pop_back();
        slots.clear();
        if (slot_pool_.size() < 64) slot_pool_.push_back(std::move(slots));
    }

    void push_frame(const Module& origin, Index index, Index result_slot,
                    std::shared_ptr<const CodeRevision> local_closure_image = {}) {
        const Module* image = &origin;
        unsigned revision = 1;
        std::shared_ptr<int> lease;
        auto retained = local_closure_image ? std::move(local_closure_image) : job_image_;
        if (debugger_ && debugger_->live) {
            auto& live = *debugger_->live;
            const Function& declared = origin.functions.at(index);
            if (!retained) {
                retained = live.image();
                lease = live.retain_async(declared.pos.file, declared.name);
                // 다른 판의 모듈 함수는 새 인덱스로 다시 찾는다.
                index = retained->functions.at({declared.pos.file, declared.name});
            }
            image = &retained->code;
            revision = retained->id;
        }
        const Function& fn = image->functions.at(index);
        const bool in_phi_map = fn.phi_map_body || (!frames_.empty() && frames_.back().in_phi_map);
        frames_.push_back(Frame{image, &fn, revision, std::move(retained), std::move(lease), acquire_slots(fn.slots.size()),
                                0, result_slot, debugger_ ? debugger_->frame_started() : 0, none, none, {}, in_phi_map});
        if (debugger_ && debugger_->live && !job_image_)
            frames_.back().call_lease = debugger_->live->retain_call_requirements(fn.call_requirements);
    }

    // -- 디버깅 -------------------------------------------------------------

    struct RenderedValue {
        std::string text;
        std::vector<DebugLocal> children{};
    };

    static std::string sanitize_debug_text(std::string_view raw) {
        constexpr std::size_t max_chars = 128;
        constexpr char hex[] = "0123456789abcdef";
        std::string out = "\"";
        std::size_t count = 0;
        bool truncated = false;
        for (unsigned char c : raw) {
            if (count >= max_chars) {
                truncated = true;
                break;
            }
            switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    out += "\\x";
                    out += hex[(c >> 4) & 0xf];
                    out += hex[c & 0xf];
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
            }
            ++count;
        }
        if (truncated) out += "...";
        out.push_back('"');
        return out;
    }

    static std::string debug_type_name(const Module& module, Type type, std::string_view unit, bool masked) {
        auto with_unit = [&](std::string base) {
            if (!unit.empty()) base += " [" + std::string(unit) + "]";
            return base;
        };
        if (masked || type.kind == Type::Phi) {
            if (type.kind == Type::PatientId) return "PatientId";
            if (type.kind == Type::Phi) return "Phi";
            return "Phi<" + debug_type_name(module, type, unit, false) + ">";
        }
        switch (type.kind) {
        case Type::Unit: return "void";
        case Type::I8: return "i8";
        case Type::I16: return "i16";
        case Type::I32: return with_unit("i32");
        case Type::I64: return with_unit("i64");
        case Type::U8: return "u8";
        case Type::U16: return "u16";
        case Type::U32: return "u32";
        case Type::U64: return "u64";
        case Type::USize: return "usize";
        case Type::Char: return "char";
        case Type::F64: return with_unit("f64");
        case Type::F32: return with_unit("f32");
        case Type::Bool: return "bool";
        case Type::Text: return "str";
        case Type::Range: return "Range";
        case Type::PatientId: return "PatientId";
        case Type::Atomic: return "AtomicI32";
        case Type::Channel: return "Channel<i32>";
        case Type::TaskScope: return "TaskScope";
        case Type::CellRef: return "CellRef";
        case Type::Ref: {
            if (type.shape >= module.refs.size()) return "&?";
            const RefShape& rf = module.refs[type.shape];
            return std::string(rf.is_mut ? "&mut " : "&") + debug_type_name(module, rf.element, "", false);
        }
        case Type::FnPtr: return "fn(...)";
        case Type::RawPtr: return "RawPtr";
        case Type::PointLps:
        case Type::PointRas:
        case Type::PointSpace: return std::string(module.spatial_label(type));
        case Type::AffineLpsRas:
        case Type::AffineRasLps: return std::string(spatial_label(type));
        case Type::Array: {
            if (type.shape >= module.arrays.size()) return "[?; 0]";
            const ArrayShape& arr = module.arrays[type.shape];
            return "[" + debug_type_name(module, arr.element, arr.element_unit, arr.element_protected) + "; " +
                   std::to_string(arr.length) + "]";
        }
        case Type::Slice: {
            if (type.shape >= module.slices.size()) return "&[?]";
            const SliceShape& sl = module.slices[type.shape];
            return std::string(sl.is_mut ? "&mut [" : "&[") +
                   debug_type_name(module, sl.element, sl.element_unit, sl.element_protected) + "]";
        }
        case Type::Struct: {
            if (type.shape >= module.structures.size()) return "struct";
            const StructShape& sh = module.structures[type.shape];
            if (sh.vector_element)
                return "Vec<" + debug_type_name(module, *sh.vector_element, sh.vector_element_unit,
                                                sh.vector_element_protected) +
                       ">";
            if (sh.is_tuple) {
                std::string out = "(";
                for (std::size_t i = 0; i < sh.fields.size(); ++i) {
                    if (i > 0) out += ", ";
                    const std::string_view u = i < sh.field_units.size() ? std::string_view(sh.field_units[i]) : "";
                    const bool p = i < sh.field_protected.size() ? sh.field_protected[i] : false;
                    out += debug_type_name(module, sh.fields[i], u, p);
                }
                if (sh.fields.size() == 1) out += ",";
                out.push_back(')');
                return out;
            }
            if (sh.is_arc && !sh.fields.empty()) {
                const std::string_view u = !sh.field_units.empty() ? std::string_view(sh.field_units[0]) : "";
                const bool p = !sh.field_protected.empty() ? sh.field_protected[0] : false;
                return "Arc<" + debug_type_name(module, sh.fields[0], u, p) + ">";
            }
            return !sh.name.empty() ? sh.name : "struct";
        }
        default: return "opaque";
        }
    }

    RenderedValue render_value(const Module& module, const Value& value, Type type, std::string_view unit,
                               bool masked, int depth) const {
        constexpr int kMaxRenderDepth = 6;
        constexpr std::size_t kMaxCollectionItems = 32;
        constexpr std::size_t kMaxSummaryItems = 6;
        // Never leak PHI / PatientId contents even if the user requested --show-strings.
        if (masked || type.kind == Type::Phi || type.kind == Type::PatientId) return {"<masked>"};
        if (type.kind == Type::Unit) return {"()"};
        if (std::holds_alternative<std::monostate>(value))
            return {module.owns(type) ? "<moved>" : "<uninitialized>"};
        switch (type.kind) {
        case Type::Text:
            if (!show_strings_) return {"<masked>"};
            return {sanitize_debug_text(as<std::string>(value))};
        case Type::RawPtr: return {as<RawPtrValue>(value).cell ? "<ptr>" : "null"};
        case Type::FnPtr: return {"<fn>"};
        case Type::Ref: return {"<ref>"};
        case Type::Char:
            return {salus::format_char_literal(as<std::uint32_t>(value))};
        case Type::I8: case Type::I16: case Type::I32: case Type::I64:
        case Type::U8: case Type::U16: case Type::U32: case Type::U64:
        case Type::USize:
        case Type::Range:
        case Type::Bool:
        case Type::F64: case Type::F32:
        case Type::PointLps:
        case Type::PointRas:
        case Type::PointSpace:
        case Type::AffineLpsRas:
        case Type::AffineRasLps: {
            std::string text;
            display(module, text, type, unit, value);
            return {std::move(text)};
        }
        case Type::Array: {
            if (type.shape >= module.arrays.size()) return {"<opaque>"};
            const ArrayShape& shape = module.arrays[type.shape];
            const std::size_t len = shape.length > 0 ? static_cast<std::size_t>(shape.length) : 0;
            const ObjectHandle* obj_ptr = std::get_if<ObjectHandle>(&value);
            const ArrayHandle* arr_ptr = std::get_if<ArrayHandle>(&value);
            if (obj_ptr) {
                if (!*obj_ptr || (*obj_ptr)->released) return {"<moved>"};
            } else if (arr_ptr) {
                if (!*arr_ptr) return {"<moved>"};
            } else {
                return {"<opaque>"};
            }
            if (depth >= kMaxRenderDepth) return {"[... (" + std::to_string(len) + ")]"};
            const std::string elem_type =
                debug_type_name(module, shape.element, shape.element_unit, shape.element_protected);
            std::string summary = "[";
            std::vector<DebugLocal> children;
            const std::size_t shown = std::min(len, kMaxCollectionItems);
            children.reserve(shown + (len > kMaxCollectionItems ? 1 : 0));
            for (std::size_t i = 0; i < shown; ++i) {
                const Value* elem_val = nullptr;
                if (obj_ptr) {
                    if (i < (*obj_ptr)->children.size()) elem_val = &(*obj_ptr)->children[i];
                } else {
                    const auto& els = (*arr_ptr)->elements;
                    if (els.size() == 1) elem_val = &els[0];
                    else if (i < els.size()) elem_val = &els[i];
                }
                RenderedValue rv =
                    elem_val ? render_value(module, *elem_val, shape.element, shape.element_unit,
                                            shape.element_protected, depth + 1)
                             : RenderedValue{"<uninitialized>"};
                if (i < kMaxSummaryItems) {
                    if (i > 0) summary += ", ";
                    summary += rv.text;
                }
                DebugLocal child;
                child.name = "[" + std::to_string(i) + "]";
                child.type = elem_type;
                child.value = rv.text;
                child.children = std::move(rv.children);
                children.push_back(std::move(child));
            }
            if (len > kMaxSummaryItems) summary += ", ... (+" + std::to_string(len - kMaxSummaryItems) + " more)";
            summary += "]";
            if (len > kMaxCollectionItems) {
                DebugLocal trunc;
                trunc.name = "...";
                trunc.value = "<truncated " + std::to_string(len - kMaxCollectionItems) + " more>";
                children.push_back(std::move(trunc));
            }
            return {std::move(summary), std::move(children)};
        }
        case Type::Slice: {
            if (type.shape >= module.slices.size()) return {"<opaque>"};
            const SliceShape& sl = module.slices[type.shape];
            const auto* slice_ptr = std::get_if<SliceValue>(&value);
            if (!slice_ptr) return {"<opaque>"};
            if (slice_ptr->object && slice_ptr->object->released) return {"<moved>"};
            const std::size_t len = slice_ptr->length > 0 ? static_cast<std::size_t>(slice_ptr->length) : 0;
            if (depth >= kMaxRenderDepth) return {"[... (" + std::to_string(len) + ")]"};
            const std::string elem_type = debug_type_name(module, sl.element, sl.element_unit, sl.element_protected);
            std::string summary = "[";
            std::vector<DebugLocal> children;
            const std::size_t shown = std::min(len, kMaxCollectionItems);
            children.reserve(shown + (len > kMaxCollectionItems ? 1 : 0));
            for (std::size_t i = 0; i < shown; ++i) {
                const std::size_t pos_idx = static_cast<std::size_t>(slice_ptr->offset) + i;
                const Value* elem_val = nullptr;
                if (slice_ptr->single_cell) {
                    if (pos_idx == 0) elem_val = static_cast<const Value*>(slice_ptr->single_cell);
                } else if (slice_ptr->object) {
                    if (pos_idx < slice_ptr->object->children.size()) elem_val = &slice_ptr->object->children[pos_idx];
                } else if (slice_ptr->array) {
                    const auto& els = slice_ptr->array->elements;
                    if (els.size() == 1) elem_val = &els[0];
                    else if (pos_idx < els.size()) elem_val = &els[pos_idx];
                }
                RenderedValue rv = elem_val
                    ? render_value(module, *elem_val, sl.element, sl.element_unit, sl.element_protected, depth + 1)
                    : RenderedValue{"<uninitialized>"};
                if (i < kMaxSummaryItems) {
                    if (i > 0) summary += ", ";
                    summary += rv.text;
                }
                DebugLocal child;
                child.name = "[" + std::to_string(i) + "]";
                child.type = elem_type;
                child.value = rv.text;
                child.children = std::move(rv.children);
                children.push_back(std::move(child));
            }
            if (len > kMaxSummaryItems) summary += ", ... (+" + std::to_string(len - kMaxSummaryItems) + " more)";
            summary += "]";
            if (len > kMaxCollectionItems) {
                DebugLocal trunc;
                trunc.name = "...";
                trunc.value = "<truncated " + std::to_string(len - kMaxCollectionItems) + " more>";
                children.push_back(std::move(trunc));
            }
            return {std::move(summary), std::move(children)};
        }
        case Type::Struct: {
            if (type.shape >= module.structures.size()) return {"<opaque>"};
            const StructShape& shape = module.structures[type.shape];
            if (shape.is_secret) return {"<secret>"};
            if (shape.opaque_resource || shape.sync_kind != StructShape::SyncKind::None || shape.is_closure)
                return {"<opaque>"};
            const auto* obj_ptr = std::get_if<ObjectHandle>(&value);
            if (!obj_ptr || !*obj_ptr || (*obj_ptr)->released) return {"<moved>"};
            const Object& obj = **obj_ptr;

            if (shape.is_arc) {
                if (!obj.arc || !obj.arc->box || obj.arc->box->released || obj.arc->box->children.empty() ||
                    shape.fields.empty())
                    return {"<opaque>"};
                if (depth >= kMaxRenderDepth) return {"Arc(...)"};
                const std::string_view fu = !shape.field_units.empty() ? std::string_view(shape.field_units[0]) : "";
                const bool fp = !shape.field_protected.empty() ? shape.field_protected[0] : false;
                RenderedValue inner = render_value(module, obj.arc->box->children[0], shape.fields[0], fu, fp, depth + 1);
                DebugLocal child;
                child.name = "value";
                child.type = debug_type_name(module, shape.fields[0], fu, fp);
                child.value = inner.text;
                child.children = std::move(inner.children);
                return {"Arc(" + child.value + ")", {std::move(child)}};
            }

            if (shape.vector_element) {
                std::vector<const Value*> active;
                active.reserve(obj.children.size());
                for (std::size_t i = 0; i < obj.children.size(); ++i) {
                    if (!obj.retain_gap.is_gap(i)) active.push_back(&obj.children[i]);
                }
                const std::size_t len = active.size();
                if (depth >= kMaxRenderDepth) return {"Vec(len=" + std::to_string(len) + ")"};
                const std::string elem_type = debug_type_name(
                    module, *shape.vector_element, shape.vector_element_unit, shape.vector_element_protected);
                std::string summary = "Vec(len=" + std::to_string(len) + ") [";
                std::vector<DebugLocal> children;
                const std::size_t shown = std::min(len, kMaxCollectionItems);
                children.reserve(shown + (len > kMaxCollectionItems ? 1 : 0));
                for (std::size_t i = 0; i < shown; ++i) {
                    RenderedValue rv = render_value(
                        module, *active[i], *shape.vector_element, shape.vector_element_unit,
                        shape.vector_element_protected, depth + 1);
                    if (i < kMaxSummaryItems) {
                        if (i > 0) summary += ", ";
                        summary += rv.text;
                    }
                    DebugLocal child;
                    child.name = "[" + std::to_string(i) + "]";
                    child.type = elem_type;
                    child.value = rv.text;
                    child.children = std::move(rv.children);
                    children.push_back(std::move(child));
                }
                if (len > kMaxSummaryItems)
                    summary += ", ... (+" + std::to_string(len - kMaxSummaryItems) + " more)";
                summary += "]";
                if (len > kMaxCollectionItems) {
                    DebugLocal trunc;
                    trunc.name = "...";
                    trunc.value = "<truncated " + std::to_string(len - kMaxCollectionItems) + " more>";
                    children.push_back(std::move(trunc));
                }
                return {std::move(summary), std::move(children)};
            }

            if (!shape.variants.empty()) {
                if (obj.children.empty() || !std::holds_alternative<std::int32_t>(obj.children[0]))
                    return {"<opaque>"};
                const std::int32_t raw_tag = std::get<std::int32_t>(obj.children[0]);
                if (raw_tag < 0 || static_cast<std::size_t>(raw_tag) >= shape.variants.size())
                    return {"<opaque>"};
                const std::size_t tag = static_cast<std::size_t>(raw_tag);
                const std::string vname =
                    (tag < shape.variant_names.size() && !shape.variant_names[tag].empty())
                        ? shape.variant_names[tag]
                        : ("variant_" + std::to_string(tag));
                const std::string prefix = !shape.name.empty() ? (shape.name + "::") : "";
                const auto& vtypes = shape.variants[tag];
                if (vtypes.size() <= 1) return {prefix + vname};
                if (depth >= kMaxRenderDepth) return {prefix + vname + "(...)"};
                const bool is_struct_var = tag < shape.variant_is_struct.size() && shape.variant_is_struct[tag];
                std::string summary = prefix + vname + (is_struct_var ? " { " : "(");
                std::vector<DebugLocal> children;
                for (std::size_t j = 1; j < vtypes.size(); ++j) {
                    const std::string fname =
                        (tag < shape.variant_field_names.size() && j < shape.variant_field_names[tag].size())
                            ? shape.variant_field_names[tag][j]
                            : ("_" + std::to_string(j - 1));
                    const std::string_view fu =
                        (tag < shape.variant_field_units.size() && j < shape.variant_field_units[tag].size())
                            ? std::string_view(shape.variant_field_units[tag][j])
                            : "";
                    const bool fp =
                        (tag < shape.variant_field_protected.size() && j < shape.variant_field_protected[tag].size())
                            ? shape.variant_field_protected[tag][j]
                            : false;
                    RenderedValue rv =
                        j < obj.children.size()
                            ? render_value(module, obj.children[j], vtypes[j], fu, fp, depth + 1)
                            : RenderedValue{"<uninitialized>"};
                    if (j > 1) summary += ", ";
                    if (is_struct_var) summary += fname + ": ";
                    summary += rv.text;
                    DebugLocal child;
                    child.name = fname;
                    child.type = debug_type_name(module, vtypes[j], fu, fp);
                    child.value = rv.text;
                    child.children = std::move(rv.children);
                    children.push_back(std::move(child));
                }
                summary += is_struct_var ? " }" : ")";
                return {std::move(summary), std::move(children)};
            }

            if (shape.is_tuple) {
                if (shape.fields.empty()) return {"()"};
                if (depth >= kMaxRenderDepth) return {"(...)"};
                std::string summary = "(";
                std::vector<DebugLocal> children;
                const std::size_t shown = std::min(shape.fields.size(), kMaxCollectionItems);
                for (std::size_t i = 0; i < shown; ++i) {
                    const std::string_view fu =
                        i < shape.field_units.size() ? std::string_view(shape.field_units[i]) : "";
                    const bool fp = i < shape.field_protected.size() ? shape.field_protected[i] : false;
                    RenderedValue rv =
                        i < obj.children.size()
                            ? render_value(module, obj.children[i], shape.fields[i], fu, fp, depth + 1)
                            : RenderedValue{"<uninitialized>"};
                    if (i < kMaxSummaryItems) {
                        if (i > 0) summary += ", ";
                        summary += rv.text;
                    }
                    DebugLocal child;
                    child.name = "_" + std::to_string(i);
                    child.type = debug_type_name(module, shape.fields[i], fu, fp);
                    child.value = rv.text;
                    child.children = std::move(rv.children);
                    children.push_back(std::move(child));
                }
                if (shape.fields.size() == 1) summary += ",";
                else if (shape.fields.size() > kMaxSummaryItems)
                    summary += ", ... (+" + std::to_string(shape.fields.size() - kMaxSummaryItems) + " more)";
                summary.push_back(')');
                return {std::move(summary), std::move(children)};
            }

            // Preserve zero-field nominal guards/markers as <opaque>.
            if (shape.fields.empty()) return {"<opaque>"};
            if (depth >= kMaxRenderDepth)
                return {(shape.name.empty() ? std::string("struct") : shape.name) + " { ... }"};
            std::string summary = shape.name.empty() ? "{ " : (shape.name + " { ");
            std::vector<DebugLocal> children;
            const std::size_t shown = std::min(shape.fields.size(), kMaxCollectionItems);
            for (std::size_t i = 0; i < shown; ++i) {
                const std::string fname =
                    (i < shape.field_names.size() && !shape.field_names[i].empty())
                        ? shape.field_names[i]
                        : ("_" + std::to_string(i));
                const std::string_view fu =
                    i < shape.field_units.size() ? std::string_view(shape.field_units[i]) : "";
                const bool fp = i < shape.field_protected.size() ? shape.field_protected[i] : false;
                RenderedValue rv =
                    i < obj.children.size()
                        ? render_value(module, obj.children[i], shape.fields[i], fu, fp, depth + 1)
                        : RenderedValue{"<uninitialized>"};
                if (i < kMaxSummaryItems) {
                    if (i > 0) summary += ", ";
                    summary += fname + ": " + rv.text;
                }
                DebugLocal child;
                child.name = fname;
                child.type = debug_type_name(module, shape.fields[i], fu, fp);
                child.value = rv.text;
                child.children = std::move(rv.children);
                children.push_back(std::move(child));
            }
            if (shape.fields.size() > kMaxSummaryItems)
                summary += ", ... (+" + std::to_string(shape.fields.size() - kMaxSummaryItems) + " more)";
            summary += " }";
            return {std::move(summary), std::move(children)};
        }
        default: return {"<opaque>"};
        }
    }

    // 바인딩의 표시 텍스트 및 안전하게 검사 가능한 자식 목록을 만든다.
    // PHI/PatientId는 항상 마스킹되며, 일반 문자열은 show_strings_ 옵션 시에만 표시된다.
    RenderedValue render(const Frame& frame, const Binding& binding) const {
        if (binding.slot == none) return {"()"};
        if (frame.in_phi_map || binding.masked) return {"<masked>"};
        const Type type = frame.function->slots.at(binding.slot);
        const Value& value = slot(frame, binding.slot);
        if (type.kind != Type::Unit && std::holds_alternative<std::monostate>(value)) {
            return {frame.image->owns(type) ? "<moved>" : "<uninitialized>"};
        }
        if (binding.type == "task::Priority")
            return {"task::Priority::" + std::string(job_priority_names.at(std::get<std::int32_t>(value)))};
        return render_value(*frame.image, value, type, binding.unit, false, 0);
    }

    // 이 태스크의 프레임을 가장 안쪽부터 나열한다. 호출자는 자신이 중단된
    // site를 보고한다. 보이는 각 이름의 가장 안쪽 바인딩만
    // 선언 순서대로 나열한다.
    // 오류로 멈춘 경우 가장 위 프레임에 실제 실패 위치를 표시한다. 호출자의 다음 명령 위치와 혼동하지 않게 한다.
    std::vector<DebugFrame> debug_stack(std::optional<Position> fault = std::nullopt) const {
        std::vector<DebugFrame> stack;
        for (auto frame = frames_.rbegin(); frame != frames_.rend(); ++frame) {
            const Function& fn = *frame->function;
            DebugFrame entry{frame->debug_id, fn.name, fn.pos, {}, frame->revision, fn.pos.file};
            Index scope = fn.parameters > 0 && fn.bindings.size() >= fn.parameters ? fn.parameters - 1 : none;
            if (fault && frame->debug_pc != none) {
                entry.pos = frame == frames_.rbegin() ? *fault : fn.code.at(frame->debug_pc).pos;
                scope = fn.debug_scopes.at(frame->debug_pc);
            } else if (frame->site != none) {
                entry.pos = fn.code.at(frame->site).pos;
                scope = fn.code.at(frame->site).target;
            }
            std::vector<const Binding*> visible;
            for (Index b = scope; b != none; b = fn.bindings.at(b).previous) {
                const Binding& binding = fn.bindings.at(b);
                bool shadowed = false;
                for (const Binding* inner : visible) shadowed = shadowed || inner->name == binding.name;
                if (!shadowed) visible.push_back(&binding);
            }
            for (auto it = visible.rbegin(); it != visible.rend(); ++it) {
                const auto& binding = **it;
                RenderedValue rv = render(*frame, binding);
                DebugLocal local;
                local.name = binding.name;
                local.type = binding.type;
                local.value = std::move(rv.text);
                local.children = std::move(rv.children);
                if (binding.slot != none && fn.slots.at(binding.slot) == Type::Atomic) {
                    if (auto cell = std::get_if<std::int32_t>(&slot(*frame, binding.slot))) local.atomic = *cell;
                }
                entry.locals.push_back(std::move(local));
            }
            stack.push_back(std::move(entry));
        }
        return stack;
    }

    void panic(const char* kind, Position pos) {
        if (!debugger_) return;
        out_.flush();
        const DebugSite at{task_, frames_.back().debug_id, frames_.size(), pos, false, nullptr, frames_.back().revision,
                           debugger_->stop_started()};
        debugger_->panic(at, kind, unwinding_ > 0, [this, pos] { return debug_stack(pos); });
    }

    bool test_condition(const Frame& frame, const DebugPredicate& predicate) const {
        verify_condition_entry_or_throw(predicate.code, predicate.inputs.size());
        if (frame.in_phi_map) throw Diagnostic{{}, "E_DEBUG", "scalar unavailable"};
        std::vector<Value> arguments;
        for (Index index : predicate.inputs) {
            const Value& value = slot(frame, index);
            if (!std::holds_alternative<std::int32_t>(value) && !std::holds_alternative<double>(value) &&
                !std::holds_alternative<float>(value) && !std::holds_alternative<bool>(value)) throw Diagnostic{{}, "E_DEBUG", "scalar unavailable"};
            arguments.push_back(value);
        }
        std::ostringstream sink;
        Machine isolated(predicate.code, sink, sink, nullptr, nullptr);
        return std::get<bool>(isolated.run_task(predicate.code.entry, std::move(arguments)));
    }

    void site(Frame& frame, const Instruction& inst) {
        const Position previous = frame.site == none ? Position{0, 0} : frame.function->code.at(frame.site).pos;
        frame.site = frame.pc;
        if (!debugger_) return;
        out_.flush(); // 지금까지의 프로그램 출력이 정지보다 앞선다.
        const bool entry = previous.file != inst.pos.file || previous.line != inst.pos.line ||
                           inst.pos.column <= previous.column;
        debugger_->site({task_, frame.debug_id, frames_.size(), inst.pos, entry, &inst, frame.revision,
                         debugger_->stop_started()},
                        [this] { return debug_stack(); },
                        [&](const DebugPredicate& predicate) { return test_condition(frame, predicate); });
    }

    static const Value& slot(const Frame& frame, Index index) {
        if (index >= frame.slots.size()) {
            throw std::logic_error("mir::run: slot index out of range");
        }
        return frame.slots[index];
    }

    static const Value& arg(const Frame& frame, const Instruction& inst, std::size_t i) {
        if (i >= inst.args.size()) {
            throw std::logic_error("mir::run: missing instruction operand");
        }
        return slot(frame, inst.args[i]);
    }

    static void store(Frame& frame, Index dst, Value value) {
        if (dst == none) {
            return;
        }
        if (dst >= frame.slots.size()) {
            throw std::logic_error("mir::run: destination slot out of range");
        }
        frame.slots[dst] = std::move(value);
    }

    template <typename T>
    static const T& as(const Value& value) {
        if (const T* p = std::get_if<T>(&value)) {
            return *p;
        }
        throw std::logic_error("mir::run: operand has unexpected type");
    }

    static bool try_eval_builtin_crypto_extern(Frame& frame, const Instruction& inst, const Module::ExternDecl& ext) {
        if (ext.params.size() != inst.args.size()) return false;
        const auto to_crypto_kind = [&](Type t, salus::native::CryptoArgKind& out) {
            switch (t.kind) {
            case Type::Text:
            case Type::PatientId:
                out = salus::native::CryptoArgKind::Text;
                return true;
            case Type::Struct:
                if (t.shape < frame.image->structures.size() && frame.image->structures[t.shape].is_secret) {
                    out = salus::native::CryptoArgKind::Text;
                    return true;
                }
                return false;
            case Type::I64:
                out = salus::native::CryptoArgKind::I64;
                return true;
            case Type::I32:
                out = salus::native::CryptoArgKind::I32;
                return true;
            default:
                return false;
            }
        };
        salus::native::CryptoArgKind res_kind = salus::native::CryptoArgKind::Text;
        if (!to_crypto_kind(ext.result, res_kind)) return false;
        std::vector<std::string> temp_secrets;
        temp_secrets.reserve(inst.args.size());
        struct WipeTempSecrets {
            std::vector<std::string>& bufs;
            ~WipeTempSecrets() noexcept {
                for (std::string& s : bufs) {
                    if (!s.empty()) {
                        crypto_wipe(s.data(), s.size());
                        std::atomic_signal_fence(std::memory_order_seq_cst);
                        s.clear();
                    }
                }
            }
        } wipe_guard{temp_secrets};
        std::vector<salus::native::BuiltinCryptoArg> crypto_args(inst.args.size());
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            salus::native::CryptoArgKind ak = salus::native::CryptoArgKind::Text;
            if (!to_crypto_kind(ext.params[i], ak)) return false;
            crypto_args[i].kind = ak;
            const Value& v = arg(frame, inst, i);
            if (ext.params[i].kind == Type::PatientId) {
                crypto_args[i].text = &as<Protected>(v).bytes;
            } else if (ext.params[i].kind == Type::Struct) {
                const auto& obj = as<ObjectHandle>(v);
                const auto* sec = obj ? dynamic_cast<const VmSecretResource*>(obj->sync_resource.get()) : nullptr;
                temp_secrets.emplace_back(
                    sec ? std::string(reinterpret_cast<const char*>(sec->bytes.data()), sec->bytes.size())
                        : std::string{});
                crypto_args[i].text = &temp_secrets.back();
            } else if (ak == salus::native::CryptoArgKind::Text) {
                crypto_args[i].text = &as<std::string>(v);
            } else if (ak == salus::native::CryptoArgKind::I64) {
                crypto_args[i].i64 = as<std::int64_t>(v);
            } else {
                crypto_args[i].i32 = as<std::int32_t>(v);
            }
        }
        salus::native::BuiltinCryptoResult res;
        if (!salus::native::try_call_builtin_crypto_extern(
                ext.name, res_kind, crypto_args.data(), crypto_args.size(), res)) {
            return false;
        }
        if (res.is_i32) {
            store(frame, inst.dst, res.i32);
        } else {
            store(frame, inst.dst, std::move(res.text));
        }
        return true;
    }

    // -- 소유권: 이동과 비우기 -------------------------------------

    // 슬롯에서 값을 이동하고 슬롯을 비워 둔다.
    static Value take(Frame& frame, Index index) {
        if (index >= frame.slots.size()) {
            throw std::logic_error("mir::run: slot index out of range");
        }
        return std::exchange(frame.slots[index], Value{});
    }

    // 이동 전용 값은 공유 소유권 이전 표에 따라 이동하거나 빌린다.
    Value operand(Frame& frame, const Instruction& inst, std::size_t arg_index,
                  const Function* indirect_callee = nullptr) {
        if (salus::mir::arg_transfers_ownership(*frame.image, *frame.function, inst, arg_index, indirect_callee)) {
            return take(frame, inst.args.at(arg_index));
        }
        return slot(frame, inst.args.at(arg_index));
    }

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

    void drop_value(Value value) {
        if (auto* object = std::get_if<ObjectHandle>(&value)) {
            ObjectHandle handle = std::move(*object);
            release(handle);
            if (handle && handle.use_count() == 1 && object_pool_.size() < 64) {
                handle->children.clear();
                handle->retained.reset();
                handle->origin = nullptr;
                handle->released = false;
                handle->retain_gap = {};
                handle->arc.reset();
                handle->sync_resource.reset();
                object_pool_.push_back(std::move(handle));
            }
        }
        // null, 스칼라, 불변 복사 배열은 소멸이 필요 없다.
    }

    // 구조체는 빌린 self로 소멸자를 실행한 뒤 자식을 선언의 역순으로
    // 해제한다. 배열은 인덱스의 역순으로 해제한다. 깊은 재귀 소유 구조체(Box<Tree>)도
    // C++ 호출 스택을 소모하지 않도록 명시적 LIFO 작업 스택으로 반복 해제한다.
    void release(const ObjectHandle& object) {
        if (!object || object->released) {
            return;
        }
        std::vector<ObjectHandle> work;
        work.push_back(object);
        std::optional<Diagnostic> first_error;
        bool local_unwound = false;
        auto unwind_note = [&](const Diagnostic& error) {
            if (unwinding_ > 0) {
                halt(error);
            }
            first_error = error;
            ++unwinding_;
            local_unwound = true;
        };
        struct UnwindGuard {
            int& unwinding;
            bool& active;
            ~UnwindGuard() {
                if (active) --unwinding;
            }
        } guard{unwinding_, local_unwound};

        while (!work.empty()) {
            ObjectHandle cur = std::move(work.back());
            work.pop_back();
            if (!cur || cur->released) {
                continue;
            }
            cur->released = true;
            cur->resource.reset();
            if (cur->sync_resource) {
                Value dead_payload;
                bool has_dead = false;
                if (auto* vm_res = dynamic_cast<VmSyncResource*>(cur->sync_resource.get())) {
                    has_dead = vm_res->take_on_drop(unwinding_ > 0, dead_payload);
                } else {
                    cur->sync_resource->on_drop(unwinding_ > 0);
                }
                cur->sync_resource.reset();
                if (has_dead) {
                    if (auto* obj = std::get_if<ObjectHandle>(&dead_payload); obj && *obj) {
                        work.push_back(std::move(*obj));
                    }
                }
            }
            if (auto arc = std::exchange(cur->arc, {}); arc && arc->release() && arc->box) {
                work.push_back(std::move(arc->box));
            }
            Index destructor = none;
            if (cur->type.kind == Type::Struct) {
                destructor = cur->origin->structures.at(cur->type.shape).destructor;
            }
            if (destructor != none) {
                try {
                    invoke_destructor(destructor, cur);
                } catch (const Diagnostic& error) {
                    unwind_note(error);
                }
            }
            for (Value& field : cur->children) {
                Value child = std::exchange(field, Value{});
                if (auto* obj = std::get_if<ObjectHandle>(&child); obj && *obj) {
                    work.push_back(std::move(*obj));
                }
            }
            if (cur.get() != object.get() && cur.use_count() == 1 && object_pool_.size() < 64) {
                cur->children.clear();
                cur->retained.reset();
                cur->origin = nullptr;
                cur->released = false;
                cur->retain_gap = {};
                cur->arc.reset();
                cur->sync_resource.reset();
                object_pool_.push_back(std::move(cur));
            }
        }
        if (first_error) {
            throw *first_error;
        }
    }

    struct Counter {
        int& count;
        explicit Counter(int& c) : count(c) { ++count; }
        ~Counter() { --count; }
        Counter(const Counter&) = delete;
        Counter& operator=(const Counter&) = delete;
    };

    // lowering된 소멸자 프레임을 빌린 self에 대해 동기적으로 실행한다.
    void invoke_destructor(Index function_index, const ObjectHandle& self) {
        const Function& fn = self->origin->functions.at(function_index);
        hit(unwinding_ > 0 ? "mir.drop.unwind" : "mir.drop.normal", self->created);
        if (frames_.size() >= static_cast<std::size_t>(destructor_call_limit)) {
            fail("recursion", fn.pos, "recursion limit of " + std::to_string(destructor_call_limit) +
                             " nested calls exceeded in `" + fn.name + "`");
        }
        if (fn.parameters < 1 || fn.slots.empty()) {
            throw std::logic_error("mir::run: destructor `" + fn.name + "` lacks a self parameter");
        }
        const std::size_t base = frames_.size();
        const Counter active(in_destructor_);
        coop::detail::SyncRegion synchronous;
        const bool keep_origin = debugger_ && debugger_->live &&
                                 !debugger_->live->image()->functions.contains({fn.pos.file, fn.name});
        push_frame(*self->origin, function_index, none, keep_origin ? self->retained : nullptr);
        frames_.back().slots[0] = ObjectHandle(self); // 빌린 것이므로 owners에 절대 들어가지 않는다.
        run_frames(base);
    }

    // `base` 위의 프레임에서 살아 있는 모든 소유 슬롯을 가장 새 프레임부터 해제하며,
    // 각 프레임에서는 할당의 역순으로 해제하고 보호된 결과는 마지막에 해제한다.
    void unwind_frames(std::size_t base) {
        const Counter unwinding(unwinding_);
        while (frames_.size() > base) {
            Frame& frame = frames_.back();
            const Function& fn = *frame.function;
            try {
                for (auto it = fn.owners.rbegin(); it != fn.owners.rend(); ++it) {
                    if (*it != fn.protected_result) drop_value(take(frame, *it));
                }
                if (fn.protected_result != none) drop_value(take(frame, fn.protected_result));
            } catch (const Diagnostic& secondary) {
                halt(secondary);
            }
            pop_frame();
        }
    }

    bool run_fast(std::size_t base, bool stop_on_fallback = false) {
        constexpr std::int64_t kMin = std::numeric_limits<std::int32_t>::min();
        constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
        while (frames_.size() > base) {
            Frame* frame = &frames_.back();
            const Module* image = frame->image;
            const Function* fn = frame->function;
            const FastInst* code = get_fast_code(*image, *fn).data();
            const std::size_t code_size = fn->code.size();
            Value* slots = frame->slots.data();
            Index pc = frame->pc;

            for (;;) {
                if (pc >= code_size) [[unlikely]] {
                    frame->pc = pc;
                    throw std::logic_error("mir::run: control fell off the end of `" + fn->name + "`");
                }
                const FastInst& fi = code[pc];
                switch (fi.op) {
                case FastOp::ConstI8:
                    slots[fi.dst].emplace<std::int8_t>(static_cast<std::int8_t>(fi.imm.i64));
                    ++pc;
                    continue;
                case FastOp::ConstI16:
                    slots[fi.dst].emplace<std::int16_t>(static_cast<std::int16_t>(fi.imm.i64));
                    ++pc;
                    continue;
                case FastOp::ConstI32:
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(fi.imm.i64));
                    ++pc;
                    continue;
                case FastOp::ConstU8:
                    slots[fi.dst].emplace<std::uint8_t>(static_cast<std::uint8_t>(fi.imm.i64));
                    ++pc;
                    continue;
                case FastOp::ConstU16:
                    slots[fi.dst].emplace<std::uint16_t>(static_cast<std::uint16_t>(fi.imm.i64));
                    ++pc;
                    continue;
                case FastOp::ConstU32:
                    slots[fi.dst].emplace<std::uint32_t>(static_cast<std::uint32_t>(fi.imm.i64));
                    ++pc;
                    continue;
                case FastOp::ConstU64:
                    slots[fi.dst].emplace<std::uint64_t>(static_cast<std::uint64_t>(fi.imm.i64));
                    ++pc;
                    continue;
                case FastOp::ConstI64:
                    slots[fi.dst].emplace<std::int64_t>(fi.imm.i64);
                    ++pc;
                    continue;
                case FastOp::ConstString:
                    if (auto* p = std::get_if<std::string>(&slots[fi.dst])) *p = fn->code[pc].text;
                    else slots[fi.dst].emplace<std::string>(fn->code[pc].text);
                    ++pc;
                    continue;
                case FastOp::ConstF64:
                    set_f64(slots[fi.dst], fi.imm.f64);
                    ++pc;
                    continue;
                case FastOp::ConstBool:
                    set_bool(slots[fi.dst], fi.imm.i64 != 0);
                    ++pc;
                    continue;
                case FastOp::CopyScalar:
                    slots[fi.dst] = slots[fi.a];
                    ++pc;
                    continue;
                case FastOp::AddI32: {
                    const std::int64_t r = static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]))
                                         + static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.b]));
                    if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '+', fn->code[pc].pos); }
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                    ++pc;
                    continue;
                }
                case FastOp::SubI32: {
                    const std::int64_t r = static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]))
                                         - static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.b]));
                    if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '-', fn->code[pc].pos); }
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                    ++pc;
                    continue;
                }
                case FastOp::MulI32: {
                    const std::int64_t r = static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]))
                                         * static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.b]));
                    if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '*', fn->code[pc].pos); }
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                    ++pc;
                    continue;
                }
                case FastOp::DivI32: {
                    const std::int64_t a = *std::get_if<std::int32_t>(&slots[fi.a]);
                    const std::int64_t b = *std::get_if<std::int32_t>(&slots[fi.b]);
                    if (b == 0) [[unlikely]] { frame->pc = pc; i32_fail(true, '/', fn->code[pc].pos); }
                    if (a == kMin && b == -1) [[unlikely]] { frame->pc = pc; i32_fail(false, '/', fn->code[pc].pos); }
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(a / b));
                    ++pc;
                    continue;
                }
                case FastOp::ModI32: {
                    const std::int64_t a = *std::get_if<std::int32_t>(&slots[fi.a]);
                    const std::int64_t b = *std::get_if<std::int32_t>(&slots[fi.b]);
                    if (b == 0) [[unlikely]] { frame->pc = pc; i32_fail(true, '%', fn->code[pc].pos); }
                    if (a == kMin && b == -1) [[unlikely]] { frame->pc = pc; i32_fail(false, '%', fn->code[pc].pos); }
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(a % b));
                    ++pc;
                    continue;
                }
                case FastOp::NegI32: {
                    const std::int64_t r = -static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]));
                    if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '-', fn->code[pc].pos); }
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                    ++pc;
                    continue;
                }
                case FastOp::AddF64: {
                    const double r = *std::get_if<double>(&slots[fi.a]) + *std::get_if<double>(&slots[fi.b]);
                    if (!std::isfinite(r)) [[unlikely]] {
                        frame->pc = pc;
                        fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `+` is not a finite f64");
                    }
                    set_f64(slots[fi.dst], r);
                    ++pc;
                    continue;
                }
                case FastOp::SubF64: {
                    const double r = *std::get_if<double>(&slots[fi.a]) - *std::get_if<double>(&slots[fi.b]);
                    if (!std::isfinite(r)) [[unlikely]] {
                        frame->pc = pc;
                        fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `-` is not a finite f64");
                    }
                    set_f64(slots[fi.dst], r);
                    ++pc;
                    continue;
                }
                case FastOp::MulF64: {
                    const double r = *std::get_if<double>(&slots[fi.a]) * *std::get_if<double>(&slots[fi.b]);
                    if (!std::isfinite(r)) [[unlikely]] {
                        frame->pc = pc;
                        fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `*` is not a finite f64");
                    }
                    set_f64(slots[fi.dst], r);
                    ++pc;
                    continue;
                }
                case FastOp::DivF64: {
                    const double b = *std::get_if<double>(&slots[fi.b]);
                    if (b == 0.0) [[unlikely]] { frame->pc = pc; fail("division", fn->code[pc].pos, "division by zero"); }
                    const double r = *std::get_if<double>(&slots[fi.a]) / b;
                    if (!std::isfinite(r)) [[unlikely]] {
                        frame->pc = pc;
                        fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `/` is not a finite f64");
                    }
                    set_f64(slots[fi.dst], r);
                    ++pc;
                    continue;
                }
                case FastOp::NegF64:
                    set_f64(slots[fi.dst], -(*std::get_if<double>(&slots[fi.a])));
                    ++pc;
                    continue;
                case FastOp::ScaleMulF64: {
                    const double r = *std::get_if<double>(&slots[fi.a]) * fi.imm.f64;
                    if (!std::isfinite(r)) [[unlikely]] {
                        frame->pc = pc;
                        fail("overflow", fn->code[pc].pos, "numeric overflow: the unit conversion result is not a finite f64");
                    }
                    set_f64(slots[fi.dst], r);
                    ++pc;
                    continue;
                }
                case FastOp::LtI32:
                    set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) < *std::get_if<std::int32_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::LeI32:
                    set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) <= *std::get_if<std::int32_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::GtI32:
                    set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) > *std::get_if<std::int32_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::GeI32:
                    set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) >= *std::get_if<std::int32_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::EqI32:
                    set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) == *std::get_if<std::int32_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::NeI32:
                    set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) != *std::get_if<std::int32_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::LtU16:
                    set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) < *std::get_if<std::uint16_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::LeU16:
                    set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) <= *std::get_if<std::uint16_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::GtU16:
                    set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) > *std::get_if<std::uint16_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::GeU16:
                    set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) >= *std::get_if<std::uint16_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::EqU16:
                    set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) == *std::get_if<std::uint16_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::NeU16:
                    set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) != *std::get_if<std::uint16_t>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::LtF64:
                    set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) < *std::get_if<double>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::LeF64:
                    set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) <= *std::get_if<double>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::GtF64:
                    set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) > *std::get_if<double>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::GeF64:
                    set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) >= *std::get_if<double>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::EqF64:
                    set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) == *std::get_if<double>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::NeF64:
                    set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) != *std::get_if<double>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::NotBool:
                    set_bool(slots[fi.dst], !(*std::get_if<bool>(&slots[fi.a])));
                    ++pc; continue;
                case FastOp::EqBool:
                    set_bool(slots[fi.dst], *std::get_if<bool>(&slots[fi.a]) == *std::get_if<bool>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::NeBool:
                    set_bool(slots[fi.dst], *std::get_if<bool>(&slots[fi.a]) != *std::get_if<bool>(&slots[fi.b]));
                    ++pc; continue;
                case FastOp::TextParseIntOk: {
                    const bool ok = salus::text_parse_int_ok(*std::get_if<std::string>(&slots[fi.a]),
                                                             static_cast<std::int32_t>(fi.imm.i64));
                    set_bool(slots[fi.dst], ok);
                    ++pc; continue;
                }
                case FastOp::TextParseIntValue: {
                    const std::int64_t val = salus::text_parse_int_value(*std::get_if<std::string>(&slots[fi.a]),
                                                                         static_cast<std::int32_t>(fi.imm.i64));
                    switch (fi.imm.i64) {
                    case 0: slots[fi.dst].emplace<std::uint8_t>(static_cast<std::uint8_t>(val)); break;
                    case 1: slots[fi.dst].emplace<std::uint16_t>(static_cast<std::uint16_t>(val)); break;
                    case 2: slots[fi.dst].emplace<std::uint32_t>(static_cast<std::uint32_t>(val)); break;
                    case 3: set_i32(slots[fi.dst], static_cast<std::int32_t>(val)); break;
                    case 4: slots[fi.dst].emplace<std::int64_t>(val); break;
                    case 5: slots[fi.dst].emplace<float>(std::bit_cast<float>(static_cast<std::uint32_t>(val))); break;
                    case 6: slots[fi.dst].emplace<std::int8_t>(static_cast<std::int8_t>(val)); break;
                    case 7: slots[fi.dst].emplace<std::int16_t>(static_cast<std::int16_t>(val)); break;
                    default: break;
                    }
                    ++pc; continue;
                }
                case FastOp::FieldRead: {
                    const auto& obj = *std::get_if<ObjectHandle>(&slots[fi.a]);
                    slots[fi.dst] = obj->children[fi.b];
                    ++pc; continue;
                }
                case FastOp::GuardCheck:
                    if (*std::get_if<bool>(&slots[fi.a])) [[likely]] {
                        ++pc; continue;
                    }
                    frame->pc = pc;
                    if (stop_on_fallback) return false;
                    step();
                    break;
                case FastOp::BranchBool:
                    pc = *std::get_if<bool>(&slots[fi.a]) ? fi.b : fi.dst;
                    continue;
                case FastOp::Jump:
                    pc = fi.dst;
                    continue;
                case FastOp::RangeHasNext: {
                    const auto& range = *std::get_if<I32Range>(&slots[fi.a]);
                    set_bool(slots[fi.dst], range.first < range.past);
                    ++pc; continue;
                }
                case FastOp::RangeTake: {
                    auto& range = *std::get_if<I32Range>(&slots[fi.a]);
                    set_i32(slots[fi.dst], static_cast<std::int32_t>(range.first++));
                    ++pc; continue;
                }
                case FastOp::CallSimple: {
                    const int limit = in_destructor_ > 0 ? destructor_call_limit : call_limit;
                    const Index target = static_cast<Index>(fi.imm.i64);
                    if (frames_.size() >= static_cast<std::size_t>(limit)) [[unlikely]] {
                        frame->pc = pc;
                        fail("recursion", fn->code[pc].pos,
                             "recursion limit of " + std::to_string(limit) + " nested calls exceeded in `" +
                                 image->functions[target].name + "`");
                    }
                    Value arg0, arg1;
                    if (fi.argc >= 1) arg0 = slots[fi.a];
                    if (fi.argc >= 2) arg1 = slots[fi.b];
                    frame->pc = pc + 1;
                    push_frame(*image, target, fi.dst, nullptr);
                    Frame& callee_frame = frames_.back();
                    if (fi.argc >= 1) callee_frame.slots[0] = std::move(arg0);
                    if (fi.argc >= 2) callee_frame.slots[1] = std::move(arg1);
                    break;
                }
                case FastOp::ReturnSimple: {
                    Value ret = fi.argc ? std::move(slots[fi.a]) : Value{};
                    const Index result_slot = frame->result_slot;
                    pop_frame();
                    if (frames_.empty()) {
                        final_result_ = std::move(ret);
                        return true;
                    }
                    if (result_slot != none) frames_.back().slots[result_slot] = std::move(ret);
                    break;
                }
                case FastOp::Fallback:
                    frame->pc = pc;
                    if (stop_on_fallback) return false;
                    step();
                    break;
                }
                break; // reload frame pointers after CallSimple / ReturnSimple / Fallback
            }
        }
        return true;
    }

    // 이 호출이 추가한 프레임 범위만 되감는다. 언와인드 중 또 실패하면 이중 패닉 경로로 처리한다.
    // 정상 경로의 매 명령어마다 try/catch 프레임 진입 비용을 피하기 위해 루프 바깥에 둔다.
    void run_frames(std::size_t base) {
        try {
            if (!hits_ && !debugger_) {
                run_fast(base);
            } else {
                while (frames_.size() > base) {
                    step();
                }
            }
        } catch (const Diagnostic& d) {
            if (unwinding_ > 0) {
                halt(d);
            }
            unwind_frames(base);
            throw;
        }
    }

    // -- 스칼라 -------------------------------------------------------------

    [[noreturn]] void i32_fail(bool zero, char op, Position pos) {
        hit(zero ? "panic.integer-div-zero" : "panic.integer-overflow", pos);
        out_.flush();
        if (unwinding_ == 0 && panic_notifier_) {
            auto notifier = std::move(panic_notifier_);
            panic_notifier_ = {};
            notifier();
        }
        panic(zero ? "division" : "overflow", pos);
        if (zero) throw Diagnostic{pos, "E_RUNTIME", "i32 division by zero"};
        throw Diagnostic{pos, "E_RUNTIME", std::string("i32 overflow in `") + op + "`"};
    }

    std::int32_t checked_i32(char op, std::int32_t left, std::int32_t right, Position pos) {
        constexpr std::int64_t kMin = std::numeric_limits<std::int32_t>::min();
        constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
        const std::int64_t a = left;
        const std::int64_t b = right;
        std::int64_t result = 0;
        switch (op) {
        case '+': result = a + b; break;
        case '-': result = a - b; break;
        case '*': result = a * b; break;
        case '/':
            if (b == 0) i32_fail(true, op, pos);
            result = a / b;
            break;
        case '%':
            if (b == 0) i32_fail(true, op, pos);
            if (a == kMin && b == -1) i32_fail(false, op, pos);
            result = a % b;
            break;
        default:
            throw std::logic_error(std::string("eval_i32: unsupported operator '") + op + "'");
        }
        if (result < kMin || result > kMax) i32_fail(false, op, pos);
        return static_cast<std::int32_t>(result);
    }

    [[noreturn]] void integer_diag_fail(const Diagnostic& d, const char* hit_point, const char* panic_kind,
                                          Position pos) {
        hit(hit_point, pos);
        out_.flush();
        if (unwinding_ == 0 && panic_notifier_) {
            auto notifier = std::move(panic_notifier_);
            panic_notifier_ = {};
            notifier();
        }
        panic(panic_kind, pos);
        throw d;
    }

    std::int64_t checked_i64(char op, std::int64_t left, std::int64_t right, Position pos) {
        try {
            return eval_i64(op, left, right, pos);
        } catch (const Diagnostic& d) {
            const bool zero = d.message.find("division") != std::string::npos;
            integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                              zero ? "division" : "overflow", pos);
        }
    }

    std::uint32_t checked_u32(char op, std::uint32_t left, std::uint32_t right, Position pos) {
        try {
            return eval_u32(op, left, right, pos);
        } catch (const Diagnostic& d) {
            const bool zero = d.message.find("division") != std::string::npos;
            integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                              zero ? "division" : "overflow", pos);
        }
    }

    std::int8_t checked_i8(char op, std::int8_t left, std::int8_t right, Position pos) {
        try {
            return eval_i8(op, left, right, pos);
        } catch (const Diagnostic& d) {
            const bool zero = d.message.find("division") != std::string::npos;
            integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                              zero ? "division" : "overflow", pos);
        }
    }

    std::int16_t checked_i16(char op, std::int16_t left, std::int16_t right, Position pos) {
        try {
            return eval_i16(op, left, right, pos);
        } catch (const Diagnostic& d) {
            const bool zero = d.message.find("division") != std::string::npos;
            integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                              zero ? "division" : "overflow", pos);
        }
    }

    std::uint64_t checked_u64(char op, std::uint64_t left, std::uint64_t right, Position pos) {
        try {
            return eval_u64(op, left, right, pos);
        } catch (const Diagnostic& d) {
            const bool zero = d.message.find("division") != std::string::npos;
            integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                              zero ? "division" : "overflow", pos);
        }
    }

    std::uint64_t checked_usize(char op, std::uint64_t left, std::uint64_t right, Position pos) {
        try {
            return eval_usize(op, left, right, pos);
        } catch (const Diagnostic& d) {
            const bool zero = d.message.find("division") != std::string::npos;
            integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                              zero ? "division" : "overflow", pos);
        }
    }

    Value checked_bit(std::string_view op, Type lhs_type, const Value& left, const Value& right, Position pos) {
        try {
            if (const auto* a = std::get_if<std::int8_t>(&left))
                return eval_i8_bit(op, *a, as<std::int8_t>(right), pos);
            if (const auto* a = std::get_if<std::int16_t>(&left))
                return eval_i16_bit(op, *a, as<std::int16_t>(right), pos);
            if (const auto* a = std::get_if<std::int32_t>(&left))
                return eval_i32_bit(op, *a, as<std::int32_t>(right), pos);
            if (const auto* a = std::get_if<std::int64_t>(&left))
                return eval_i64_bit(op, *a, as<std::int64_t>(right), pos);
            if (const auto* a = std::get_if<std::uint8_t>(&left))
                return eval_u8_bit(op, *a, as<std::uint8_t>(right), pos);
            if (const auto* a = std::get_if<std::uint16_t>(&left))
                return eval_u16_bit(op, *a, as<std::uint16_t>(right), pos);
            if (const auto* a = std::get_if<std::uint32_t>(&left))
                return eval_u32_bit(op, *a, as<std::uint32_t>(right), pos);
            if (const auto* a = std::get_if<std::uint64_t>(&left)) {
                return lhs_type == Type::USize ? eval_usize_bit(op, *a, as<std::uint64_t>(right), pos)
                                               : eval_u64_bit(op, *a, as<std::uint64_t>(right), pos);
            }
        } catch (const Diagnostic& d) {
            integer_diag_fail(d, "panic.integer-overflow", "overflow", pos);
        }
        throw std::logic_error("mir::run: bitwise op requires integer operands");
    }

    Value unary(const Instruction& inst, const Value& operand) {
        if (inst.text == "!") {
            return !as<bool>(operand);
        }
        if (inst.text == "~") {
            if (const auto* i8 = std::get_if<std::int8_t>(&operand)) return static_cast<std::int8_t>(~*i8);
            if (const auto* i16 = std::get_if<std::int16_t>(&operand)) return static_cast<std::int16_t>(~*i16);
            if (const auto* i = std::get_if<std::int32_t>(&operand)) return ~*i;
            if (const auto* i64 = std::get_if<std::int64_t>(&operand)) return ~*i64;
            if (const auto* u8 = std::get_if<std::uint8_t>(&operand)) return static_cast<std::uint8_t>(~*u8);
            if (const auto* u16 = std::get_if<std::uint16_t>(&operand)) return static_cast<std::uint16_t>(~*u16);
            if (const auto* u = std::get_if<std::uint32_t>(&operand)) return ~*u;
            if (const auto* u64 = std::get_if<std::uint64_t>(&operand)) return ~*u64;
            throw std::logic_error("mir::run: unary ~ on unsupported operand");
        }
        if (inst.text == "+") {
            if (std::holds_alternative<std::int8_t>(operand) || std::holds_alternative<std::int16_t>(operand) ||
                std::holds_alternative<std::int32_t>(operand) || std::holds_alternative<std::int64_t>(operand) ||
                std::holds_alternative<double>(operand) || std::holds_alternative<float>(operand)) {
                return operand;
            }
            throw std::logic_error("mir::run: unary + on non-numeric operand");
        }
        if (inst.text == "-") {
            if (const auto* i8 = std::get_if<std::int8_t>(&operand)) {
                return checked_i8('-', 0, *i8, inst.pos);
            }
            if (const auto* i16 = std::get_if<std::int16_t>(&operand)) {
                return checked_i16('-', 0, *i16, inst.pos);
            }
            if (const auto* i = std::get_if<std::int32_t>(&operand)) {
                return checked_i32('-', 0, *i, inst.pos);
            }
            if (const auto* i64 = std::get_if<std::int64_t>(&operand)) {
                return checked_i64('-', 0, *i64, inst.pos);
            }
            if (const auto* f32 = std::get_if<float>(&operand)) return -*f32;
            return -as<double>(operand);
        }
        throw std::logic_error("mir::run: unsupported unary operator " + inst.text);
    }

    static std::int64_t integer_value(const Value& value) {
        if (const auto* wide = std::get_if<std::int64_t>(&value)) return *wide;
        if (const auto* u64 = std::get_if<std::uint64_t>(&value)) return static_cast<std::int64_t>(*u64);
        if (const auto* i8 = std::get_if<std::int8_t>(&value)) return *i8;
        if (const auto* i16 = std::get_if<std::int16_t>(&value)) return *i16;
        if (const auto* small = std::get_if<std::uint8_t>(&value)) return *small;
        if (const auto* large = std::get_if<std::uint16_t>(&value)) return *large;
        if (const auto* word = std::get_if<std::uint32_t>(&value)) return *word;
        return as<std::int32_t>(value);
    }

    static Value integer_slot(Type type, std::int64_t value) {
        if (type == Type::I64) return value;
        if (type == Type::RawPtr) return RawPtrValue{reinterpret_cast<void*>(static_cast<std::uintptr_t>(value))};
        if (type == Type::I8) return static_cast<std::int8_t>(value);
        if (type == Type::I16) return static_cast<std::int16_t>(value);
        if (type == Type::U64 || type == Type::USize) return static_cast<std::uint64_t>(value);
        if (type == Type::U8) return static_cast<std::uint8_t>(value);
        if (type == Type::U16) return static_cast<std::uint16_t>(value);
        if (type == Type::U32 || type == Type::Char) return static_cast<std::uint32_t>(value);
        return static_cast<std::int32_t>(value);
    }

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

    static bool is_arithmetic(std::string_view op) {
        if (op.size() != 1) return false;
        const char c = op[0];
        return c == '+' || c == '-' || c == '*' || c == '/' || c == '%';
    }

    Value binary(const Instruction& inst, Type lhs_type, const Value& left, const Value& right) {
        const std::string& op = inst.text;
        if (is_arithmetic(op)) {
            hit("mir.arithmetic", inst.pos);
            const char c = op.front();
            if (const auto* a = std::get_if<std::int8_t>(&left)) {
                return checked_i8(c, *a, as<std::int8_t>(right), inst.pos);
            }
            if (const auto* a = std::get_if<std::int16_t>(&left)) {
                return checked_i16(c, *a, as<std::int16_t>(right), inst.pos);
            }
            if (const auto* a = std::get_if<std::int32_t>(&left)) {
                return checked_i32(c, *a, as<std::int32_t>(right), inst.pos);
            }
            if (const auto* a = std::get_if<std::int64_t>(&left)) {
                return checked_i64(c, *a, as<std::int64_t>(right), inst.pos);
            }
            if (const auto* a = std::get_if<std::uint32_t>(&left)) {
                return checked_u32(c, *a, as<std::uint32_t>(right), inst.pos);
            }
            if (const auto* a = std::get_if<std::uint64_t>(&left)) {
                return lhs_type == Type::USize ? checked_usize(c, *a, as<std::uint64_t>(right), inst.pos)
                                               : checked_u64(c, *a, as<std::uint64_t>(right), inst.pos);
            }
            // 검사기는 `%`를 정수(i32/i64/u32)에만 허용한다. 실수 나머지는 잘못된 MIR이다.
            if (c == '%') throw std::logic_error("mir::run: `%` requires integer operands");
            if (const auto* a = std::get_if<float>(&left)) {
                const auto b = as<float>(right);
                if (c == '/' && b == 0.0f) fail("division", inst.pos, "division by zero");
                const auto result = float32_arithmetic(c, *a, b);
                if (!std::isfinite(result))
                    fail("overflow", inst.pos, "numeric overflow: the result of `" + op + "` is not a finite f32");
                return result;
            }
            const double a = as<double>(left);
            const double b = as<double>(right);
            double r = 0;
            switch (c) {
            case '+': r = a + b; break;
            case '-': r = a - b; break;
            case '*': r = a * b; break;
            default:
                if (b == 0) {
                    fail("division", inst.pos, "division by zero");
                }
                r = a / b;
                break;
            }
            if (!std::isfinite(r)) {
                fail("overflow", inst.pos, "numeric overflow: the result of `" + op + "` is not a finite f64");
            }
            return r;
        }
        if (is_bitwise_op(op)) {
            return checked_bit(op, lhs_type, left, right, inst.pos);
        }
        if (!salus::is_comparison(op)) {
            throw std::logic_error("mir::run: unsupported binary operator " + op);
        }
        return std::visit(
            [&](const auto& a) -> Value {
                using T = std::decay_t<decltype(a)>;
                if constexpr (std::is_integral_v<T> || std::is_floating_point_v<T> || std::is_same_v<T, std::string>) {
                    return compare<T>(op, a, as<T>(right));
                } else if constexpr (std::is_same_v<T, FnRefValue> || std::is_same_v<T, RawPtrValue>) {
                    if (op == "==") return a == as<T>(right);
                    if (op == "!=") return a != as<T>(right);
                    throw std::logic_error("mir::run: operands only support == and !=");
                } else {
                    throw std::logic_error("mir::run: operands cannot be compared");
                }
            },
            left);
    }

    // Print와 Format이 사용하는 단일 스칼라 표시이다. 검사된 슬롯
    // 타입이 렌더링 방식을 고른다. 보호 바이트, 집합체, 핸들,
    // unit 값은 절대 렌더링하지 않는다. 텍스트 바이트는 그대로 덧붙인다.
    static void display(const Module& module, std::string& text, Type type, std::string_view unit, const Value& value) {
        if (!unit.empty() && type != Type::F64 && type != Type::F32 && type != Type::I32 && type != Type::I64)
            throw std::logic_error("mir::run: unit suffix on a non-quantity display");
        switch (type.kind) {
        case Type::I8: case Type::I16: case Type::I32: case Type::I64:
            text += std::to_string(integer_value(value));
            if (!unit.empty()) { text += ' '; text += unit; }
            return;
        case Type::U8: case Type::U16: case Type::U32: text += std::to_string(integer_value(value)); return;
        case Type::U64: case Type::USize: text += std::to_string(as<std::uint64_t>(value)); return;
        case Type::Char: text += salus::encode_utf8_scalar(as<std::uint32_t>(value)); return;
        case Type::Range: text += as<I32Range>(value).text(); return;
        case Type::Bool: text += as<bool>(value) ? "true" : "false"; return;
        case Type::Text: text += as<std::string>(value); return;
        case Type::F64: case Type::F32:
            text += type == Type::F32 ? salus::format_float32(as<float>(value)) : salus::format_number(as<double>(value));
            if (!unit.empty()) {
                text += ' ';
                text += unit;
            }
            return;
        case Type::PointRas:
        case Type::PointLps:
        case Type::PointSpace:
            text += salus::format_point(module.spatial_label(type), as<Point>(value));
            return;
        case Type::AffineRasLps:
        case Type::AffineLpsRas:
            (void)as<Affine>(value);
            text += spatial_label(type);
            return;
        default: throw std::logic_error("mir::run: value cannot be displayed");
        }
    }

    void print(const Frame& frame, const Instruction& inst, const Value& value) {
        std::string line;
        display(*frame.image, line, frame.function->slots.at(inst.args.at(0)), inst.text, value);
        out_ << line << '\n';
    }

    void format(Frame& frame, const Instruction& inst) {
        if (inst.format_units.size() != inst.args.size()) {
            throw std::logic_error("mir::run: format units do not match its operands");
        }
        std::string text;
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            display(*frame.image, text, frame.function->slots.at(inst.args[i]), inst.format_units[i], arg(frame, inst, i));
        }
        store(frame, inst.dst, std::move(text));
    }

    // -- 집합체 ------------------------------------------------------------

    const ArrayShape& array_shape(const Frame& frame, Index slot) const {
        const Type type = frame.function->slots.at(slot);
        if (type.kind != Type::Array) {
            throw std::logic_error("mir::run: expected an array slot");
        }
        return frame.image->arrays.at(type.shape);
    }

    void make_object(Frame& frame, const Instruction& inst, std::size_t count) {
        ObjectHandle object;
        if (!object_pool_.empty()) {
            object = std::move(object_pool_.back());
            object_pool_.pop_back();
        } else {
            object = std::make_shared<Object>();
        }
        object->origin = frame.image;
        object->retained = frame.retained;
        object->type = frame.function->slots.at(inst.dst);
        object->created = inst.pos;
        object->children.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            object->children.push_back(operand(frame, inst, i));
        }
        store(frame, inst.dst, std::move(object));
    }

    void make_array(Frame& frame, const Instruction& inst) {
        const ArrayShape& shape = array_shape(frame, inst.dst);
        const bool repeat = inst.op == Op::RepeatArray;
        const auto operands = repeat ? std::size_t{1} : static_cast<std::size_t>(shape.length);
        if (inst.args.size() != operands) {
            throw std::logic_error("mir::run: array initializer count does not match its shape");
        }
        const Type type = frame.function->slots.at(inst.dst);
        if (frame.image->owns(type)) {
            if (repeat && shape.length > 1) {
                throw std::logic_error("mir::run: repeat of a move-only value");
            }
            // 길이가 0인 반복은 초기화 값을 문장 정리에 맡긴다.
            make_object(frame, inst, shape.length == 0 ? 0 : operands);
            return;
        }
        auto array = std::make_shared<ArrayValue>();
        if (shape.length > 0) {
            array->elements.reserve(operands);
            for (Index src : inst.args) {
                array->elements.push_back(slot(frame, src));
            }
        }
        store(frame, inst.dst, ArrayHandle(std::move(array)));
    }

    void index_array(Frame& frame, const Instruction& inst) {
        Value receiver_storage;
        const Type raw_slot_t = frame.function->slots.at(inst.args[0]);
        const bool from_ref = raw_slot_t.kind == Type::Ref;
        const Value* receiver_ptr = &arg(frame, inst, 0);
        const Type arr_type = from_ref ? frame.image->refs.at(raw_slot_t.shape).element : raw_slot_t;
        if (from_ref) {
            receiver_storage = *static_cast<Value*>(as<RawPtrValue>(*receiver_ptr).cell);
            receiver_ptr = &receiver_storage;
        }
        const Value& receiver = *receiver_ptr;
        const std::int32_t index = as<std::int32_t>(arg(frame, inst, 1));
        const auto& shape = frame.image->arrays.at(arr_type.shape);
        if (index < 0 || index >= shape.length) {
            hit("panic.index", inst.pos);
            fail("bounds", inst.pos, "array index out of bounds");
        }
        if (const auto* object = std::get_if<ObjectHandle>(&receiver)) {
            auto& cell = (*object)->children.at(static_cast<std::size_t>(index));
            Value element = inst.op == Op::TakeElement ? std::exchange(cell, Value{}) : cell;
            store(frame, inst.dst, std::move(element));
            return;
        }
        if (inst.op == Op::TakeElement) throw std::logic_error("mir::run: taking a Copy array element");
        const auto& array = as<ArrayHandle>(receiver);
        const auto physical = array->elements.size() == 1 ? 0 : static_cast<std::size_t>(index);
        Value element = array->elements.at(physical);
        store(frame, inst.dst, std::move(element));
    }

    void array_set(Frame& frame, const Instruction& inst) {
        const Value& receiver = arg(frame, inst, 0);
        const std::int32_t index = as<std::int32_t>(arg(frame, inst, 1));
        const auto& shape = array_shape(frame, inst.args[0]);
        if (index < 0 || index >= shape.length) {
            hit("panic.index", inst.pos);
            fail("bounds", inst.pos, "array index out of bounds");
        }
        if (const auto* object = std::get_if<ObjectHandle>(&receiver)) {
            Value value = operand(frame, inst, 2);
            hit("mir.bind", inst.pos);
            drop_value(std::exchange((*object)->children.at(static_cast<std::size_t>(index)), std::move(value)));
            return;
        }
        const auto& src = as<ArrayHandle>(receiver);
        const auto length = static_cast<std::size_t>(shape.length);
        Value value = operand(frame, inst, 2);
        hit("mir.bind", inst.pos);
        if (inst.dst == inst.args[0] && src.use_count() == 1 && src->elements.size() == length) {
            src->elements.at(static_cast<std::size_t>(index)) = std::move(value);
            return;
        }
        auto cloned = std::make_shared<ArrayValue>();
        if (src->elements.size() == 1) cloned->elements.assign(length, src->elements.front());
        else cloned->elements = src->elements;
        cloned->elements.at(static_cast<std::size_t>(index)) = std::move(value);
        store(frame, inst.dst, ArrayHandle(std::move(cloned)));
    }

    void make_struct(Frame& frame, const Instruction& inst) {
        const Type type = frame.function->slots.at(inst.dst);
        if (type.kind != Type::Struct) {
            throw std::logic_error("mir::run: expected a struct slot");
        }
        const StructShape& shape = frame.image->structures.at(type.shape);
        const auto& fields = shape.layout(inst.integer);
        if (inst.args.size() != fields.size()) {
            throw std::logic_error("mir::run: struct initializer count does not match its shape");
        }
        make_object(frame, inst, fields.size());
    }

    Object& struct_operand(const Frame& frame, const Instruction& inst) {
        const Value& raw = arg(frame, inst, 0);
        const ObjectHandle& object = frame.function->slots.at(inst.args[0]).kind == Type::Ref
            ? as<ObjectHandle>(*static_cast<Value*>(as<RawPtrValue>(raw).cell))
            : as<ObjectHandle>(raw);
        if (!object || object->type.kind != Type::Struct) {
            throw std::logic_error("mir::run: field access on a non-struct value");
        }
        if (inst.target >= object->children.size()) {
            throw std::logic_error("mir::run: field index out of range");
        }
        return *object;
    }

    void field(Frame& frame, const Instruction& inst) {
        Object& object = struct_operand(frame, inst);
        // 이동 전용 필드는 빌리고(공유 핸들), 복사 필드는 복사한다.
        Value value = object.children[inst.target];
        store(frame, inst.dst, std::move(value));
    }

    // 소유 필드를 꺼낸 뒤 원래 슬롯을 빈 값으로 만든다. 이후 구조체가 해제될 때 꺼내 간 필드까지 다시 정리하지 않게 한다.
    void take_field(Frame& frame, const Instruction& inst) {
        Object& object = struct_operand(frame, inst);
        Value value = std::exchange(object.children[inst.target], Value{});
        store(frame, inst.dst, std::move(value));
    }

    static Value clone_copy_value(const Value& v) {
        if (const auto* obj_ptr = std::get_if<ObjectHandle>(&v)) {
            const ObjectHandle& src = *obj_ptr;
            if (!src) return v;
            auto cloned = std::make_shared<Object>();
            cloned->origin = src->origin;
            cloned->retained = src->retained;
            cloned->type = src->type;
            cloned->created = src->created;
            cloned->children.reserve(src->children.size());
            for (const Value& child : src->children) cloned->children.push_back(clone_copy_value(child));
            return Value{std::move(cloned)};
        }
        if (const auto* arr_ptr = std::get_if<ArrayHandle>(&v)) {
            const ArrayHandle& src = *arr_ptr;
            if (!src) return v;
            auto cloned = std::make_shared<ArrayValue>();
            cloned->elements.reserve(src->elements.size());
            for (const Value& elem : src->elements) cloned->elements.push_back(clone_copy_value(elem));
            return Value{std::move(cloned)};
        }
        return v;
    }

    void guard(const Instruction& inst, const Frame& frame) {
        if (as<bool>(arg(frame, inst, 0))) {
            return;
        }
        const std::string& name = frame.function->name;
        if (inst.text == "pre") {
            hit("panic.pre", inst.pos);
            fail("pre", inst.pos, "precondition failed in `" + name + "`");
        }
        if (inst.text == "post") {
            hit("panic.post", inst.pos);
            fail("post", inst.pos, "postcondition failed in `" + name + "`");
        }
        if (inst.text == "assert") {
            hit("panic.assert", inst.pos);
            fail("assert", inst.pos, "assertion failed");
        }
        if (inst.text == "bounded") {
            hit("panic.bounded", inst.pos);
            fail("bounded", inst.pos, "bounded loop exceeded iteration limit " + std::to_string(inst.integer));
        }
        throw std::logic_error("mir::run: unknown guard kind " + inst.text);
    }

    // -- 태스크 ---------------------------------------------------------------

    void spawn(Frame&, const Instruction&) {
        throw std::logic_error("mir::run: spawn executed outside cooperative task");
    }

    void step();
};

void Machine::step() {
    Frame& frame = frames_.back();
    const auto& code = frame.function->code;
    if (frame.pc >= code.size()) {
        throw std::logic_error("mir::run: control fell off the end of `" + frame.function->name + "`");
    }
    const Instruction& inst = code[frame.pc];
    if (debugger_) frame.debug_pc = frame.pc;
    Index next = frame.pc + 1;

    switch (inst.op) {
    case Op::Integer:
        store(frame, inst.dst, integer_slot(frame.function->slots.at(inst.dst), inst.integer));
        break;
    case Op::Float:
        if (frame.function->slots.at(inst.dst) == Type::F32) {
            if (!std::isfinite(inst.number32))
                fail("overflow", inst.pos, "numeric overflow: the numeric literal is not a finite f32");
            store(frame, inst.dst, inst.number32);
            break;
        }
        if (!std::isfinite(inst.number)) {
            fail("overflow", inst.pos, "numeric overflow: the numeric literal is not a finite f64");
        }
        store(frame, inst.dst, inst.number);
        break;
    case Op::ExplicitNonfinite:
        if (frame.function->slots.at(inst.dst) == Type::F32) store(frame, inst.dst, inst.number32);
        else store(frame, inst.dst, inst.number);
        break;
    case Op::FloatMin:
    case Op::FloatMax:
        store(frame, inst.dst, float_bound(as<double>(arg(frame, inst, 0)), as<double>(arg(frame, inst, 1)),
                                           inst.op == Op::FloatMin));
        break;
    case Op::FloatIsNan:
        store(frame, inst.dst, std::isnan(as<double>(arg(frame, inst, 0))));
        break;
    case Op::FloatIsFinite:
        store(frame, inst.dst, std::isfinite(as<double>(arg(frame, inst, 0))));
        break;
    case Op::Boolean:
        store(frame, inst.dst, inst.integer != 0);
        break;
    case Op::String:
        store(frame, inst.dst, inst.text);
        break;
    case Op::Copy:
    case Op::Bind:
        if (inst.op == Op::Bind) hit("mir.bind", inst.pos);
        store(frame, inst.dst, operand(frame, inst, 0));
        break;
    case Op::Unary:
        store(frame, inst.dst, unary(inst, arg(frame, inst, 0)));
        break;
    case Op::Binary:
        store(frame, inst.dst,
              binary(inst, frame.function->slots.at(inst.args.at(0)), arg(frame, inst, 0), arg(frame, inst, 1)));
        break;
    case Op::ToFloat: {
        const auto& operand = arg(frame, inst, 0);
        if (frame.function->slots.at(inst.dst) == Type::F32)
            store(frame, inst.dst, static_cast<float>(integer_value(operand)));
        else {
            const auto* binary32 = std::get_if<float>(&operand);
            store(frame, inst.dst, binary32 ? static_cast<double>(*binary32) : static_cast<double>(integer_value(operand)));
        }
        break;
    }
    case Op::WidenSigned:
    case Op::WidenUnsigned:
        store(frame, inst.dst, integer_slot(frame.function->slots.at(inst.dst), integer_value(arg(frame, inst, 0))));
        break;
    case Op::NarrowI32U8: {
        const auto value = as<std::int32_t>(arg(frame, inst, 0));
        if (value < 0 || value > std::numeric_limits<std::uint8_t>::max())
            throw std::logic_error("mir::run: unchecked byte narrowing");
        store(frame, inst.dst, static_cast<std::uint8_t>(value));
        break;
    }
    case Op::Scale: {
        // AST 인터프리터와 같이 각각 반올림되는 곱셈 후 덧셈이다.
        const double r = convert_unit_value(as<double>(arg(frame, inst, 0)), inst.number, inst.offset);
        if (!std::isfinite(r)) {
            fail("overflow", inst.pos, "numeric overflow: the unit conversion result is not a finite f64");
        }
        store(frame, inst.dst, r);
        break;
    }
    case Op::ScaleI32:
        try { store(frame, inst.dst, eval_i32_scale(as<std::int32_t>(arg(frame, inst, 0)), inst.integer, inst.pos)); }
        catch (const Diagnostic& error) {
            hit("panic.integer-overflow", inst.pos);
            fail("overflow", inst.pos, error.message);
        }
        break;
    case Op::ScaleI64:
        try { store(frame, inst.dst, eval_i64_scale(as<std::int64_t>(arg(frame, inst, 0)), inst.i64_scale, inst.pos)); }
        catch (const Diagnostic& error) {
            hit("panic.integer-overflow", inst.pos);
            fail("overflow", inst.pos, error.message);
        }
        break;
    case Op::DurationFromSeconds: {
        std::int64_t value = 0;
        const auto error = round_duration_seconds(as<double>(arg(frame, inst, 0)), value);
        if (error != DurationError::None) {
            hit(error == DurationError::NonFinite ? "panic.float-overflow" : "panic.integer-overflow", inst.pos);
            fail("overflow", inst.pos, std::string(duration_error(error)));
        }
        store(frame, inst.dst, value);
        break;
    }
    case Op::Protect:
        store(frame, inst.dst, Protected{as<std::string>(arg(frame, inst, 0))});
        break;
    case Op::Reveal:
        store(frame, inst.dst, as<Protected>(arg(frame, inst, 0)).bytes);
        break;
    case Op::MakeRange:
        store(frame, inst.dst, I32Range::bounded(as<std::int32_t>(arg(frame, inst, 0)),
                                                 as<std::int32_t>(arg(frame, inst, 1)), inst.integer != 0));
        break;
    case Op::RangeHasNext: {
        const auto& range = as<I32Range>(arg(frame, inst, 0));
        store(frame, inst.dst, range.first < range.past);
        break;
    }
    case Op::RangeTake: {
        auto& cursor = std::get<I32Range>(frame.slots.at(inst.args.at(0)));
        store(frame, inst.dst, static_cast<std::int32_t>(cursor.first++));
        break;
    }
    case Op::MakeArray:
    case Op::RepeatArray:
        make_array(frame, inst);
        break;
    case Op::IndexArray: case Op::TakeElement:
        index_array(frame, inst);
        break;
    case Op::ArraySet:
        array_set(frame, inst);
        break;
    case Op::ArrayDetach: {
        const Value& receiver = arg(frame, inst, 0);
        const auto& shape = array_shape(frame, inst.args[0]);
        if (std::holds_alternative<ObjectHandle>(receiver)) {
            if (inst.dst != inst.args[0]) store(frame, inst.dst, receiver);
            break;
        }
        const auto& src = as<ArrayHandle>(receiver);
        const auto length = static_cast<std::size_t>(shape.length);
        if (src.use_count() == 1 && src->elements.size() == length) {
            if (inst.dst != inst.args[0]) store(frame, inst.dst, src);
            break;
        }
        auto cloned = std::make_shared<ArrayValue>();
        if (src->elements.size() == 1) cloned->elements.assign(length, src->elements.front());
        else cloned->elements = src->elements;
        store(frame, inst.dst, std::move(cloned));
        break;
    }
    case Op::MakeSlice: {
        Value deref_base;
        const Type base_slot_t = frame.function->slots.at(inst.args[0]);
        const Type base_t = base_slot_t.kind == Type::Ref ? frame.image->refs.at(base_slot_t.shape).element : base_slot_t;
        const Value& base = base_slot_t.kind == Type::Ref
            ? (deref_base = *static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell))
            : arg(frame, inst, 0);
        const std::int32_t lo = as<std::int32_t>(arg(frame, inst, 1));
        const std::int32_t hi = as<std::int32_t>(arg(frame, inst, 2));
        const bool inclusive = (inst.integer & 1) != 0;
        ArrayHandle arr;
        ObjectHandle obj;
        void* single_cell = nullptr;
        std::int32_t base_offset = 0;
        std::int32_t base_len = 0;
        if (const auto* slice_ptr = std::get_if<SliceValue>(&base)) {
            arr = slice_ptr->array;
            obj = slice_ptr->object;
            single_cell = slice_ptr->single_cell;
            if (obj) obj->retain_gap.finish(obj->children);
            base_offset = slice_ptr->offset;
            base_len = slice_ptr->length;
        } else if (const auto* obj_ptr = std::get_if<ObjectHandle>(&base)) {
            obj = *obj_ptr;
            if (base_t.kind == Type::Array) {
                base_len = frame.image->arrays.at(base_t.shape).length;
            } else {
                obj->retain_gap.finish(obj->children);
                base_len = static_cast<std::int32_t>(obj->children.size());
            }
        } else {
            arr = as<ArrayHandle>(base);
            base_len = frame.image->arrays.at(base_t.shape).length;
        }
        const bool ok = inclusive ? (lo >= 0 && hi >= lo && hi < base_len)
                                  : (lo >= 0 && hi >= lo && hi <= base_len);
        if (!ok) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice range out of bounds");
        }
        const std::int32_t new_len = inclusive ? ((hi - lo) + 1) : (hi - lo);
        if (new_len == 0) single_cell = nullptr;
        store(frame, inst.dst, SliceValue{std::move(arr), std::move(obj), single_cell, base_offset + lo, new_len});
        break;
    }
    case Op::SliceLen:
        store(frame, inst.dst, as<SliceValue>(arg(frame, inst, 0)).length);
        break;
    case Op::SliceIndex: {
        const SliceValue s = as<SliceValue>(arg(frame, inst, 0));
        const std::int32_t idx = as<std::int32_t>(arg(frame, inst, 1));
        if (idx < 0 || idx >= s.length) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice index out of bounds");
        }
        const std::size_t pos_idx = static_cast<std::size_t>(s.offset) + static_cast<std::size_t>(idx);
        if (s.single_cell) {
            store(frame, inst.dst, *static_cast<const Value*>(s.single_cell));
        } else if (s.object) {
            s.object->retain_gap.finish(s.object->children);
            store(frame, inst.dst, s.object->children.at(pos_idx));
        } else {
            const auto& elems = s.array->elements;
            store(frame, inst.dst, elems.at(elems.size() == 1 ? 0 : pos_idx));
        }
        break;
    }
    case Op::SliceSet: {
        const SliceValue s = as<SliceValue>(arg(frame, inst, 0));
        const std::int32_t idx = as<std::int32_t>(arg(frame, inst, 1));
        if (idx < 0 || idx >= s.length) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice index out of bounds");
        }
        Value val = operand(frame, inst, 2);
        hit("mir.bind", inst.pos);
        const std::size_t pos_idx = static_cast<std::size_t>(s.offset) + static_cast<std::size_t>(idx);
        if (s.single_cell) {
            drop_value(std::exchange(*static_cast<Value*>(s.single_cell), std::move(val)));
        } else if (s.object) {
            s.object->retain_gap.finish(s.object->children);
            drop_value(std::exchange(s.object->children.at(pos_idx), std::move(val)));
        } else {
            s.array->elements.at(pos_idx) = std::move(val);
        }
        break;
    }
    case Op::MakeStruct:
        make_struct(frame, inst);
        break;
    case Op::ArcWrap: case Op::ArcClone: {
        Value input_val = operand(frame, inst, 0);
        const auto& input = as<ObjectHandle>(input_val);
        auto handle = std::make_shared<Object>();
        handle->origin = frame.image;
        handle->retained = frame.retained;
        handle->type = frame.function->slots.at(inst.dst);
        handle->created = inst.pos;
        if (inst.op == Op::ArcWrap) {
            handle->arc = std::make_shared<ArcStorage<ObjectHandle>>(input);
        } else {
            handle->arc = input->arc;
            handle->arc->retain();
        }
        store(frame, inst.dst, std::move(handle));
        break;
    }
    case Op::ArcBorrow:
        store(frame, inst.dst, as<ObjectHandle>(arg(frame, inst, 0))->arc->box);
        break;
    case Op::VecLen: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        vector.retain_gap.finish(vector.children);
        store(frame, inst.dst, static_cast<std::int32_t>(vector.children.size()));
        break;
    }
    case Op::VecElement: {
        const auto& entries = as<ObjectHandle>(arg(frame, inst, 0))->children;
        const auto index = as<std::int32_t>(arg(frame, inst, 1));
        store(frame, inst.dst, entries.at(static_cast<std::size_t>(index)));
        break;
    }
    case Op::VecIndex: {
        // 배열 첨자처럼 범위를 먼저 검사한다. 원소는 옮기지 않고 빌린다.
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        vector.retain_gap.finish(vector.children);
        const auto index = as<std::int32_t>(arg(frame, inst, 1));
        if (index < 0 || static_cast<std::size_t>(index) >= vector.children.size()) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, std::string(vector_index_error));
        }
        store(frame, inst.dst, vector.children[static_cast<std::size_t>(index)]);
        break;
    }
    case Op::VecPush: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        auto& entries = vector.children;
        vector.retain_gap.finish(entries);
        const auto growth_failed = [&] {
            hit("panic.vector", inst.pos);
            fail("vector", inst.pos, std::string(vector_growth_error));
        };
        if (entries.size() >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) growth_failed();
        // 확장이 성공하기 전에는 원래 프레임의 원소를 비우지 않는다.
        try { entries.push_back(arg(frame, inst, 1)); }
        catch (const std::bad_alloc&) { growth_failed(); }
        if (salus::mir::arg_transfers_ownership(*frame.image, *frame.function, inst, 1)) {
            take(frame, inst.args[1]);
        }
        break;
    }
    case Op::VecSet: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        auto& entries = vector.children;
        vector.retain_gap.finish(entries);
        const auto index = as<std::int32_t>(arg(frame, inst, 1));
        if (index < 0 || static_cast<std::size_t>(index) >= entries.size()) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, std::string(vector_index_error));
        }
        Value value = operand(frame, inst, 2);
        hit("mir.bind", inst.pos);
        drop_value(std::exchange(entries[static_cast<std::size_t>(index)], std::move(value)));
        break;
    }
    case Op::VecRemove:
    case Op::VecSwapRemove: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        auto& entries = vector.children;
        vector.retain_gap.finish(entries);
        const auto index = static_cast<std::size_t>(as<std::int32_t>(arg(frame, inst, 1)));
        if (index >= entries.size()) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, std::string(vector_index_error));
        }
        Value value = std::move(entries[index]);
        if (inst.op == Op::VecSwapRemove) {
            if (index + 1 < entries.size()) entries[index] = std::move(entries.back());
            entries.pop_back();
        } else {
            entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
        }
        if (inst.dst == none) drop_value(std::move(value));
        else store(frame, inst.dst, std::move(value));
        break;
    }
    case Op::VecRetainKeep: case Op::VecRetainReject: case Op::VecRetainFinish: {
        auto& vector = *as<ObjectHandle>(arg(frame, inst, 0));
        if (inst.op == Op::VecRetainFinish) {
            vector.retain_gap.finish(vector.children);
        } else {
            const auto index = static_cast<std::size_t>(as<std::int32_t>(arg(frame, inst, 1)));
            if (inst.op == Op::VecRetainKeep) {
                vector.retain_gap.keep(vector.children, index);
            } else {
                Value rejected = vector.retain_gap.reject(vector.children, index);
                if (inst.dst == none) drop_value(std::move(rejected));
                else store(frame, inst.dst, std::move(rejected));
            }
        }
        break;
    }
    case Op::Field:
        field(frame, inst);
        break;
    case Op::TakeField:
        take_field(frame, inst);
        break;
    case Op::StoreField: {
        Object& object = struct_operand(frame, inst);
        Value value = operand(frame, inst, 1);
        hit("mir.bind", inst.pos);
        drop_value(std::exchange(object.children[inst.target], std::move(value)));
        break;
    }
    case Op::Drop:
        // 각 슬롯의 값을 해제하기 직전에 그 슬롯을 비운다.
        cleanup(inst.args.size(), [&](std::size_t i) { drop_value(operand(frame, inst, i)); });
        break;
    case Op::ChannelNew: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t capacity = as<std::int32_t>(arg(frame, inst, 0));
        if (capacity <= 0) session_->scheduler.fail("channel", inst.pos, "channel capacity must be positive");
        const std::int32_t handle = session_->alloc_handle();
        session_->channels.emplace(handle, std::make_shared<coop::Channel>(capacity));
        store(frame, inst.dst, handle);
        break;
    }
    case Op::Send:
    case Op::Receive:
    case Op::ScopeJoin:
    case Op::NextJob:
    case Op::ScopeClose:
    case Op::SleepUntil:
        throw std::logic_error("mir::run: suspending task operation in synchronous step");
    case Op::ScopeOpen: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t handle = session_->alloc_handle();
        session_->groups.emplace(handle, session_->scheduler.open_scope(std::nullopt, inst.pos));
        opened_scopes_.push_back(handle);
        store(frame, inst.dst, handle);
        break;
    }
    case Op::TimedOpen: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t deadline = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t handle = session_->alloc_handle();
        session_->groups.emplace(handle, session_->scheduler.open_scope(deadline, inst.pos));
        opened_scopes_.push_back(handle);
        store(frame, inst.dst, handle);
        break;
    }
    case Op::ClockNow:
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        store(frame, inst.dst, session_->scheduler.now());
        break;
    case Op::CellAddress: {
        auto& source = frame.slots.at(inst.args.front());
        auto& cell = inst.target == none ? source : std::get<ObjectHandle>(source)->children.at(inst.target);
        store(frame, inst.dst, RawPtrValue{&cell});
        break;
    }
    case Op::CellRead:
        store(frame, inst.dst, *static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell));
        break;
    case Op::CellWrite: {
        Value* cell = static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
        Value next = operand(frame, inst, 1);
        drop_value(std::exchange(*cell, std::move(next)));
        break;
    }
    case Op::CellSwap: {
        Value* cell = static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
        Value next = operand(frame, inst, 1);
        Value old = std::exchange(*cell, std::move(next));
        store(frame, inst.dst, std::move(old));
        break;
    }
    case Op::RefAddress: {
        store(frame, inst.dst, RawPtrValue{&frame.slots.at(inst.args.front()), {}, {}, 0, 1});
        break;
    }
    case Op::RefField: {
        const Type base_t = frame.function->slots.at(inst.args.front());
        ObjectHandle obj = base_t.kind == Type::Ref
            ? as<ObjectHandle>(*static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell))
            : as<ObjectHandle>(arg(frame, inst, 0));
        store(frame, inst.dst, RawPtrValue{&obj->children.at(inst.target), {}, obj, static_cast<std::int32_t>(inst.target), 1});
        break;
    }
    case Op::RefIndex: {
        const Type raw_t = frame.function->slots.at(inst.args.front());
        const bool from_ref = raw_t.kind == Type::Ref;
        Value* container_cell = from_ref ? static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell)
                                         : &frame.slots.at(inst.args.front());
        const Type seq_t = from_ref ? frame.image->refs.at(raw_t.shape).element : raw_t;
        const std::int32_t idx = as<std::int32_t>(arg(frame, inst, 1));
        if (seq_t.kind == Type::Slice) {
            const auto& sl = as<SliceValue>(*container_cell);
            if (idx < 0 || idx >= sl.length) {
                hit("panic.index", inst.pos);
                fail("index", inst.pos, "slice index out of bounds");
            }
            const auto pos_idx = static_cast<std::size_t>(sl.offset) + static_cast<std::size_t>(idx);
            const auto rem = static_cast<std::size_t>(sl.length - idx);
            if (sl.single_cell) {
                store(frame, inst.dst, RawPtrValue{sl.single_cell, {}, {}, 0, 1});
            } else if (sl.object) {
                sl.object->retain_gap.finish(sl.object->children);
                store(frame, inst.dst, RawPtrValue{&sl.object->children.at(pos_idx), {}, sl.object, static_cast<std::int32_t>(pos_idx), 1});
            } else {
                const auto& arr = sl.array;
                const auto phys = arr->elements.size() == 1 ? 0 : pos_idx;
                store(frame, inst.dst, RawPtrValue{&arr->elements.at(phys), arr, {}, static_cast<std::int32_t>(pos_idx), rem});
            }
        } else if (seq_t.kind == Type::Struct) {
            auto& vec_obj = as<ObjectHandle>(*container_cell);
            auto& vec = *vec_obj;
            vec.retain_gap.finish(vec.children);
            if (idx < 0 || static_cast<std::size_t>(idx) >= vec.children.size()) {
                hit("panic.index", inst.pos);
                fail("index", inst.pos, std::string(vector_index_error));
            }
            store(frame, inst.dst, RawPtrValue{&vec.children.at(static_cast<std::size_t>(idx)), {}, vec_obj, idx, 1});
        } else {
            const auto& ash = frame.image->arrays.at(seq_t.shape);
            if (idx < 0 || idx >= ash.length) {
                hit("panic.index", inst.pos);
                fail("bounds", inst.pos, "array index out of bounds");
            }
            const auto rem = static_cast<std::size_t>(ash.length - idx);
            if (auto* obj = std::get_if<ObjectHandle>(container_cell)) {
                store(frame, inst.dst, RawPtrValue{&(*obj)->children.at(static_cast<std::size_t>(idx)), {}, *obj, idx, rem});
            } else {
                auto& arr = std::get<ArrayHandle>(*container_cell);
                if ((inst.integer & 1) != 0 && (arr.use_count() > 1 || (arr->elements.size() == 1 && ash.length > 1))) {
                    auto copy = std::make_shared<ArrayValue>();
                    if (arr->elements.size() == 1 && ash.length > 1) {
                        copy->elements.assign(static_cast<std::size_t>(ash.length), arr->elements.front());
                    } else {
                        copy->elements = arr->elements;
                    }
                    arr = std::move(copy);
                }
                const auto phys = arr->elements.size() == 1 ? 0 : static_cast<std::size_t>(idx);
                store(frame, inst.dst, RawPtrValue{&arr->elements.at(phys), arr, {}, idx, rem});
            }
        }
        break;
    }
    case Op::RefRead: {
        const Type src_t = frame.function->slots.at(inst.args.front());
        const Value& raw = src_t.kind == Type::Struct
            ? arg(frame, inst, 0)
            : *static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
        const bool borrow_only = frame.image->owns(frame.function->slots.at(inst.dst)) &&
                                 !salus::mir::is_owner_slot(*frame.function, inst.dst);
        store(frame, inst.dst, borrow_only ? raw : clone_copy_value(raw));
        break;
    }
    case Op::RefWrite: {
        const Type target_t = frame.function->slots.at(inst.args.front());
        if (target_t.kind == Type::Struct) {
            ObjectHandle dst = as<ObjectHandle>(arg(frame, inst, 0));
            Value next = operand(frame, inst, 1);
            hit("mir.bind", inst.pos);
            ObjectHandle src = std::exchange(std::get<ObjectHandle>(next), nullptr);
            if (dst && src) {
                std::swap(dst->children, src->children);
                std::swap(dst->resource, src->resource);
                std::swap(dst->sync_resource, src->sync_resource);
                std::swap(dst->retain_gap, src->retain_gap);
                std::swap(dst->created, src->created);
                src->type = dst->type;
                src->released = false;
                drop_value(Value{std::move(src)});
            }
        } else {
            Value* cell = static_cast<Value*>(as<RawPtrValue>(arg(frame, inst, 0)).cell);
            Value next = operand(frame, inst, 1);
            hit("mir.bind", inst.pos);
            drop_value(std::exchange(*cell, std::move(next)));
        }
        break;
    }
    case Op::RawPtrFromRef: {
        const Type src_t = frame.function->slots.at(inst.args.front());
        if (src_t.kind == Type::Struct) {
            const ObjectHandle& obj = as<ObjectHandle>(arg(frame, inst, 0));
            RawPtrValue rp;
            if (obj) {
                rp.cell = obj.get();
                rp.object = obj;
                rp.extent = 1;
                rp.direct_struct = true;
            }
            store(frame, inst.dst, std::move(rp));
        } else {
            store(frame, inst.dst, as<RawPtrValue>(arg(frame, inst, 0)));
        }
        break;
    }
    case Op::RawPtrNull:
        store(frame, inst.dst, RawPtrValue{});
        break;
    case Op::RawPtrIsNull:
        store(frame, inst.dst, as<RawPtrValue>(arg(frame, inst, 0)).cell == nullptr);
        break;
    case Op::RawPtrRead: {
        const RawPtrValue rp = as<RawPtrValue>(arg(frame, inst, 0));
        if (!rp.cell) {
            hit("panic.null", inst.pos);
            fail("null", inst.pos, "null pointer dereference");
        }
        if (rp.direct_struct) {
            ObjectHandle obj = rp.object.lock();
            if (!obj) {
                hit("panic.null", inst.pos);
                fail("null", inst.pos, "dangling pointer dereference");
            }
            store(frame, inst.dst, clone_copy_value(Value{std::move(obj)}));
        } else {
            store(frame, inst.dst, clone_copy_value(*static_cast<const Value*>(rp.cell)));
        }
        break;
    }
    case Op::RawPtrWrite: {
        const RawPtrValue rp = as<RawPtrValue>(arg(frame, inst, 0));
        if (!rp.cell) {
            hit("panic.null", inst.pos);
            fail("null", inst.pos, "null pointer dereference");
        }
        Value next = operand(frame, inst, 1);
        hit("mir.bind", inst.pos);
        if (rp.direct_struct) {
            ObjectHandle dst = rp.object.lock();
            if (!dst) {
                drop_value(std::move(next));
                hit("panic.null", inst.pos);
                fail("null", inst.pos, "dangling pointer dereference");
            }
            ObjectHandle src = std::exchange(std::get<ObjectHandle>(next), nullptr);
            if (src) {
                std::swap(dst->children, src->children);
                std::swap(dst->resource, src->resource);
                std::swap(dst->sync_resource, src->sync_resource);
                std::swap(dst->retain_gap, src->retain_gap);
                std::swap(dst->created, src->created);
                src->type = dst->type;
                src->released = false;
                drop_value(Value{std::move(src)});
            }
        } else {
            drop_value(std::exchange(*static_cast<Value*>(rp.cell), std::move(next)));
        }
        break;
    }
    case Op::SliceFromRawParts: {
        const RawPtrValue rp = as<RawPtrValue>(arg(frame, inst, 0));
        const std::uint64_t len_u64 = as<std::uint64_t>(arg(frame, inst, 1));
        if (!rp.cell) {
            hit("panic.null", inst.pos);
            fail("null", inst.pos, "null pointer passed to slice::from_raw_parts");
        }
        if (len_u64 > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice::from_raw_parts length exceeds i32 range");
        }
        if (rp.extent == 0 || len_u64 > static_cast<std::uint64_t>(rp.extent)) {
            hit("panic.index", inst.pos);
            fail("index", inst.pos, "slice::from_raw_parts length exceeds accessible extent");
        }
        const auto len = static_cast<std::int32_t>(len_u64);
        if (len == 0) {
            store(frame, inst.dst, SliceValue{});
        } else if (rp.direct_struct) {
            ObjectHandle obj = rp.object.lock();
            if (!obj) {
                hit("panic.null", inst.pos);
                fail("null", inst.pos, "dangling pointer passed to slice::from_raw_parts");
            }
            auto arr = std::make_shared<ArrayValue>();
            arr->elements.push_back(Value{std::move(obj)});
            store(frame, inst.dst, SliceValue{std::move(arr), {}, nullptr, 0, 1});
        } else if (ObjectHandle obj = rp.object.lock()) {
            store(frame, inst.dst, SliceValue{{}, std::move(obj), nullptr, rp.offset, len});
        } else if (ArrayHandle arr = rp.array.lock()) {
            store(frame, inst.dst, SliceValue{std::move(arr), {}, nullptr, rp.offset, len});
        } else {
            store(frame, inst.dst, SliceValue{{}, {}, rp.cell, 0, 1});
        }
        break;
    }
    case Op::FnRef: {
        store(frame, inst.dst, FnRefValue{frame.image, inst.target, frame.retained, frame.revision});
        break;
    }
    case Op::MutexNew: {
        Value payload = operand(frame, inst, 0);
        auto state = std::make_shared<salus::MutexState<Value>>();
        state->payload = std::move(payload);
        auto handle = std::make_shared<Object>();
        handle->origin = frame.image;
        handle->retained = frame.retained;
        handle->type = frame.function->slots.at(inst.dst);
        handle->created = inst.pos;
        handle->sync_resource = std::make_unique<VmMutexObjResource>(std::move(state));
        store(frame, inst.dst, std::move(handle));
        break;
    }
    case Op::RwLockNew: {
        Value payload = operand(frame, inst, 0);
        auto state = std::make_shared<salus::RwLockState<Value>>();
        state->payload = std::move(payload);
        auto handle = std::make_shared<Object>();
        handle->origin = frame.image;
        handle->retained = frame.retained;
        handle->type = frame.function->slots.at(inst.dst);
        handle->created = inst.pos;
        handle->sync_resource = std::make_unique<VmRwLockObjResource>(std::move(state));
        store(frame, inst.dst, std::move(handle));
        break;
    }
    case Op::MutexIsPoisoned: {
        const auto& mtx = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmMutexObjResource*>(mtx->sync_resource.get())->state;
        store(frame, inst.dst, state->is_poisoned());
        break;
    }
    case Op::MutexClearPoison: {
        const auto& mtx = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmMutexObjResource*>(mtx->sync_resource.get())->state;
        state->clear_poison();
        break;
    }
    case Op::RwLockIsPoisoned: {
        const auto& rw = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmRwLockObjResource*>(rw->sync_resource.get())->state;
        store(frame, inst.dst, state->is_poisoned());
        break;
    }
    case Op::RwLockClearPoison: {
        const auto& rw = as<ObjectHandle>(arg(frame, inst, 0));
        auto& state = static_cast<VmRwLockObjResource*>(rw->sync_resource.get())->state;
        state->clear_poison();
        break;
    }
    case Op::MutexLock:
    case Op::MutexTryLock:
    case Op::MutexIntoInner:
    case Op::RwLockRead:
    case Op::RwLockTryRead:
    case Op::RwLockWrite:
    case Op::RwLockTryWrite:
    case Op::RwLockIntoInner: {
        const Type res_type = frame.function->slots.at(inst.dst);
        const auto& res_shape = frame.image->structures.at(res_type.shape);
        const Type ok_type = res_shape.variants.at(0).at(1);
        const Type err_type = res_shape.variants.at(1).at(1);
        const bool is_into = inst.op == Op::MutexIntoInner || inst.op == Op::RwLockIntoInner;
        Value consumed_lock;
        if (is_into) consumed_lock = operand(frame, inst, 0);
        const ObjectHandle& lock_obj =
            is_into ? as<ObjectHandle>(consumed_lock) : as<ObjectHandle>(arg(frame, inst, 0));
        salus::LockStatus st = salus::LockStatus::Ok;
        Value ok_val;
        if (inst.op == Op::MutexLock || inst.op == Op::MutexTryLock) {
            auto state = static_cast<VmMutexObjResource*>(lock_obj->sync_resource.get())->state;
            st = inst.op == Op::MutexTryLock ? state->try_lock() : state->lock();
            if (st == salus::LockStatus::Deadlock)
                fail("sync", inst.pos, "Mutex re-entrant lock deadlock on current thread");
            if (st == salus::LockStatus::Ok) {
                auto guard = std::make_shared<Object>();
                guard->origin = frame.image;
                guard->retained = frame.retained;
                guard->type = ok_type;
                guard->created = inst.pos;
                guard->sync_resource = std::make_unique<VmMutexGuardResource>(std::move(state));
                ok_val = std::move(guard);
            }
        } else if (inst.op == Op::MutexIntoInner) {
            auto state = static_cast<VmMutexObjResource*>(lock_obj->sync_resource.get())->state;
            st = state->take_if_unpoisoned(ok_val);
            drop_value(std::move(consumed_lock));
        } else if (inst.op == Op::RwLockIntoInner) {
            auto state = static_cast<VmRwLockObjResource*>(lock_obj->sync_resource.get())->state;
            st = state->take_if_unpoisoned(ok_val);
            drop_value(std::move(consumed_lock));
        } else {
            auto state = static_cast<VmRwLockObjResource*>(lock_obj->sync_resource.get())->state;
            const bool write = inst.op == Op::RwLockWrite || inst.op == Op::RwLockTryWrite;
            if (inst.op == Op::RwLockRead) st = state->read();
            else if (inst.op == Op::RwLockTryRead) st = state->try_read();
            else if (inst.op == Op::RwLockWrite) st = state->write();
            else st = state->try_write();
            if (st == salus::LockStatus::Deadlock)
                fail("sync", inst.pos, "RwLock re-entrant deadlock while write lock held on current thread");
            if (st == salus::LockStatus::Ok) {
                auto guard = std::make_shared<Object>();
                guard->origin = frame.image;
                guard->retained = frame.retained;
                guard->type = ok_type;
                guard->created = inst.pos;
                if (write) guard->sync_resource = std::make_unique<VmRwLockWriteGuardResource>(std::move(state));
                else guard->sync_resource = std::make_unique<VmRwLockReadGuardResource>(std::move(state));
                ok_val = std::move(guard);
            }
        }
        auto res_obj = std::make_shared<Object>();
        res_obj->origin = frame.image;
        res_obj->retained = frame.retained;
        res_obj->type = res_type;
        res_obj->created = inst.pos;
        if (st == salus::LockStatus::Ok) {
            res_obj->children = {static_cast<std::int32_t>(0), std::move(ok_val)};
        } else {
            auto err_obj = std::make_shared<Object>();
            err_obj->origin = frame.image;
            err_obj->retained = frame.retained;
            err_obj->type = err_type;
            err_obj->created = inst.pos;
            err_obj->children = {static_cast<std::int32_t>(st == salus::LockStatus::Poisoned ? 0 : 1)};
            res_obj->children = {static_cast<std::int32_t>(1), std::move(err_obj)};
        }
        store(frame, inst.dst, std::move(res_obj));
        break;
    }
    case Op::GuardGet: {
        const auto& guard = as<ObjectHandle>(arg(frame, inst, 0));
        auto* res = static_cast<VmGuardResource*>(guard->sync_resource.get());
        store(frame, inst.dst, res->get_payload());
        break;
    }
    case Op::GuardSet: {
        const auto& guard = as<ObjectHandle>(arg(frame, inst, 0));
        auto* res = static_cast<VmGuardResource*>(guard->sync_resource.get());
        Value next = operand(frame, inst, 1);
        drop_value(res->swap_payload(std::move(next)));
        break;
    }
    case Op::GuardReplace: {
        const auto& guard = as<ObjectHandle>(arg(frame, inst, 0));
        auto* res = static_cast<VmGuardResource*>(guard->sync_resource.get());
        Value next = operand(frame, inst, 1);
        store(frame, inst.dst, res->swap_payload(std::move(next)));
        break;
    }
    case Op::SecretNew: {
        const Type src_t = frame.function->slots.at(inst.args.at(0));
        std::vector<std::uint8_t> bytes;
        const auto copy_scalar_le = [&](auto v) {
            bytes.resize(sizeof(v));
            std::memcpy(bytes.data(), &v, sizeof(v));
        };
        if (src_t == Type::Text) {
            const std::string& s = as<std::string>(arg(frame, inst, 0));
            bytes.assign(reinterpret_cast<const std::uint8_t*>(s.data()),
                         reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
            if (inst.integer != 0) {
                std::string moved = as<std::string>(take(frame, inst.args.at(0)));
                if (!moved.empty()) {
                    crypto_wipe(moved.data(), moved.size());
                    std::atomic_signal_fence(std::memory_order_seq_cst);
                }
            }
        } else if (src_t.kind == Type::Struct) {
            Value moved = operand(frame, inst, 0);
            auto obj = as<ObjectHandle>(moved);
            if (obj && obj->resource) {
                (void)salus::live_io::extract_and_wipe_bytes(obj->resource.get(), bytes);
            }
            drop_value(std::move(moved));
        } else if (src_t.kind == Type::Array) {
            const auto& arr = as<ArrayHandle>(arg(frame, inst, 0));
            const std::size_t n = static_cast<std::size_t>(frame.image->arrays.at(src_t.shape).length);
            bytes.resize(n, 0u);
            if (arr && !arr->elements.empty()) {
                for (std::size_t i = 0; i < n; ++i) {
                    const Value& el = arr->elements.size() == 1 ? arr->elements[0] : arr->elements.at(i);
                    bytes[i] = as<std::uint8_t>(el);
                }
            }
        } else if (src_t == Type::I8) copy_scalar_le(as<std::int8_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U8) copy_scalar_le(as<std::uint8_t>(arg(frame, inst, 0)));
        else if (src_t == Type::I16) copy_scalar_le(as<std::int16_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U16) copy_scalar_le(as<std::uint16_t>(arg(frame, inst, 0)));
        else if (src_t == Type::I32) copy_scalar_le(as<std::int32_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U32) copy_scalar_le(as<std::uint32_t>(arg(frame, inst, 0)));
        else if (src_t == Type::I64) copy_scalar_le(as<std::int64_t>(arg(frame, inst, 0)));
        else if (src_t == Type::U64 || src_t == Type::USize) copy_scalar_le(as<std::uint64_t>(arg(frame, inst, 0)));
        else throw std::logic_error("mir::run: unsupported SecretNew operand");
        const Type dst_t = frame.function->slots.at(inst.dst);
        auto obj = std::make_shared<Object>();
        obj->retained = frame.retained;
        obj->origin = frame.image;
        obj->type = dst_t;
        obj->created = inst.pos;
        obj->sync_resource = std::make_unique<VmSecretResource>(std::move(bytes));
        store(frame, inst.dst, std::move(obj));
        break;
    }
    case Op::SecretCtEq: {
        const auto& a = as<ObjectHandle>(arg(frame, inst, 0));
        const auto& b = as<ObjectHandle>(arg(frame, inst, 1));
        const auto* ra = a ? dynamic_cast<const VmSecretResource*>(a->sync_resource.get()) : nullptr;
        const auto* rb = b ? dynamic_cast<const VmSecretResource*>(b->sync_resource.get()) : nullptr;
        const bool eq = ra && rb &&
            salus_rt_crypto_ct_eq_n(
                reinterpret_cast<const char*>(ra->bytes.data()), static_cast<std::int64_t>(ra->bytes.size()),
                reinterpret_cast<const char*>(rb->bytes.data()), static_cast<std::int64_t>(rb->bytes.size())) != 0;
        store(frame, inst.dst, eq);
        break;
    }
    case Op::SecretByteLen: {
        const auto& s = as<ObjectHandle>(arg(frame, inst, 0));
        const auto* r = s ? dynamic_cast<const VmSecretResource*>(s->sync_resource.get()) : nullptr;
        const std::size_t n = r ? r->bytes.size() : 0u;
        const std::int32_t clamped = n > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())
            ? std::numeric_limits<std::int32_t>::max()
            : static_cast<std::int32_t>(n);
        store(frame, inst.dst, clamped);
        break;
    }
    case Op::SecretTryMlock: {
        const auto& s = as<ObjectHandle>(arg(frame, inst, 0));
        auto* r = s ? dynamic_cast<VmSecretResource*>(s->sync_resource.get()) : nullptr;
        store(frame, inst.dst, r && r->try_mlock());
        break;
    }
    case Op::PatientIdNew: {
        const Type src_t = frame.function->slots.at(inst.args.at(0));
        const std::string_view raw = src_t == Type::Phi
            ? std::string_view(as<Protected>(arg(frame, inst, 0)).bytes)
            : std::string_view(as<std::string>(arg(frame, inst, 0)));
        const auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        std::size_t lo = 0, hi = raw.size();
        while (lo < hi && is_ws(raw[lo])) ++lo;
        while (hi > lo && is_ws(raw[hi - 1])) --hi;
        store(frame, inst.dst, Protected{std::string(raw.substr(lo, hi - lo))});
        break;
    }
    case Op::PatientIdEq: {
        const auto trim = [](std::string_view sv) {
            const auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
            while (!sv.empty() && is_ws(sv.front())) sv.remove_prefix(1);
            while (!sv.empty() && is_ws(sv.back())) sv.remove_suffix(1);
            return sv;
        };
        const std::string_view na = trim(as<Protected>(arg(frame, inst, 0)).bytes);
        const std::string_view nb = trim(as<Protected>(arg(frame, inst, 1)).bytes);
        const bool eq = !na.empty() && !nb.empty() &&
            salus_rt_crypto_ct_eq_n(na.data(), static_cast<std::int64_t>(na.size()),
                                    nb.data(), static_cast<std::int64_t>(nb.size())) != 0;
        store(frame, inst.dst, eq);
        break;
    }
    case Op::PatientIdIsEmpty: {
        std::string_view sv = as<Protected>(arg(frame, inst, 0)).bytes;
        const auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        while (!sv.empty() && is_ws(sv.front())) sv.remove_prefix(1);
        while (!sv.empty() && is_ws(sv.back())) sv.remove_suffix(1);
        store(frame, inst.dst, sv.empty());
        break;
    }
    case Op::AtomicNew: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t initial = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t handle = session_->alloc_handle();
        session_->atomics.try_emplace(handle, initial);
        store(frame, inst.dst, handle);
        break;
    }
    case Op::AtomicLoad: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
        store(frame, inst.dst, session_->scheduler.load(session_->atomics.at(cell), inst.pos, true).sync());
        break;
    }
    case Op::AtomicStore: {
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t value = as<std::int32_t>(arg(frame, inst, 1));
        std::optional<std::int32_t> previous;
        session_->scheduler.store(session_->atomics.at(cell), value, inst.pos, true, debugger_ ? &previous : nullptr).sync();
        if (previous && *previous != value) {
            const DebugSite at{task_, frame.debug_id, frames_.size(), inst.pos, false, &inst, frame.revision,
                               debugger_->stop_started()};
            debugger_->data_change(at, cell, *previous, value, [this, &inst] { return debug_stack(inst.pos); });
        }
        break;
    }
    case Op::JumpExpired:
        if (!session_) throw std::logic_error("mir::run: task operation outside scheduler");
        if (session_->groups.at(as<std::int32_t>(arg(frame, inst, 0)))->expired) {
            next = inst.target;
        }
        break;
    case Op::JumpCancelled:
        if (cancellation_) {
            next = inst.target;
        }
        break;
    case Op::Spawn: case Op::SpawnJob:
        spawn(frame, inst);
        break;
    case Op::Supervise: {
        const std::int32_t max_restarts = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t within_ticks = as<std::int32_t>(arg(frame, inst, 1));
        if (max_restarts < 0) fail("supervisor", inst.pos, "supervisor max_restarts must be non-negative");
        if (within_ticks < 0) fail("supervisor", inst.pos, "supervisor within_ticks must be non-negative");
        if (inst.target >= frame.image->functions.size() || inst.secondary_target >= frame.image->functions.size()) {
            throw std::logic_error("mir::run: supervise target out of range");
        }
        const Module& origin = *frame.image;
        const Index child_idx = inst.target;
        const Index fail_idx = inst.secondary_target;
        const Index dst = inst.dst;
        std::vector<Value> child_args;
        for (std::size_t i = 2; i < inst.args.size(); ++i) child_args.push_back(operand(frame, inst, i));
        struct SuperviseArgsGuard {
            Machine& vm;
            std::vector<Value>& args;
            ~SuperviseArgsGuard() {
                for (Value& v : args) vm.drop_value(std::move(v));
            }
        } sup_guard{*this, child_args};
        const auto clone_args = [&]() {
            std::vector<Value> out;
            out.reserve(child_args.size());
            for (const Value& v : child_args) {
                if (const auto* obj = std::get_if<ObjectHandle>(&v); obj && *obj && (*obj)->arc) {
                    auto copy = std::make_shared<Object>();
                    copy->origin = (*obj)->origin;
                    copy->retained = (*obj)->retained;
                    copy->type = (*obj)->type;
                    copy->created = (*obj)->created;
                    copy->arc = (*obj)->arc;
                    copy->arc->retain();
                    out.push_back(std::move(copy));
                } else {
                    out.push_back(v);
                }
            }
            return out;
        };

        std::deque<std::int32_t> failures;
        std::int32_t attempt = 0;
        bool succeeded = false;
        const std::size_t base = frames_.size();
        while (true) {
            ++attempt;
            bool failed = false;
            auto prev_notifier = std::move(panic_notifier_);
            panic_notifier_ = [this, &origin, fail_idx, attempt]() {
                const std::size_t notify_base = frames_.size();
                push_frame(origin, fail_idx, none);
                frames_.back().slots[0] = Value{attempt};
                run_frames(notify_base);
            };
            try {
                auto attempt_args = clone_args();
                push_frame(origin, child_idx, none);
                for (std::size_t i = 0; i < attempt_args.size(); ++i)
                    frames_.back().slots[i] = std::move(attempt_args[i]);
                run_frames(base);
                succeeded = true;
            } catch (const Diagnostic&) {
                failed = true;
            }
            panic_notifier_ = std::move(prev_notifier);
            if (!failed) break;
            const std::int32_t now = session_ ? session_->scheduler.now() : 0;
            failures.push_back(now);
            while (!failures.empty() && (now - failures.front()) > within_ticks) failures.pop_front();
            if (max_restarts == 0 || static_cast<std::int32_t>(failures.size()) > max_restarts) {
                succeeded = false;
                break;
            }
        }
        // `frames_` may have reallocated during child execution; re-fetch current frame.
        store(frames_.back(), dst, succeeded);
        break;
    }
    case Op::ExternCall: {
        if (inst.target < frame.image->externs.size()) {
            const auto& ext = frame.image->externs[inst.target];
            if (try_eval_builtin_crypto_extern(frame, inst, ext)) break;
        }
        const std::string callee_name =
            inst.target < frame.image->externs.size() ? frame.image->externs[inst.target].name : "";
        fail("ffi", inst.pos,
             "extern \"C\" call `" + callee_name +
             "` requires native compilation (salus build); AST/MIR interpreters do not execute C FFI");
    }
    case Op::Call: {
        hit("mir.call", inst.pos);
        if (inst.target >= frame.image->functions.size()) {
            throw std::logic_error("mir::run: call target out of range");
        }
        const Function& callee = frame.image->functions[inst.target];
        const int limit = in_destructor_ > 0 ? destructor_call_limit : call_limit;
        if (frames_.size() >= static_cast<std::size_t>(limit)) {
            fail("recursion", inst.pos, "recursion limit of " + std::to_string(limit) +
                               " nested calls exceeded in `" + callee.name + "`");
        }
        if (inst.args.size() != callee.parameters || callee.parameters > callee.slots.size()) {
            throw std::logic_error("mir::run: call arity mismatch for `" + callee.name + "`");
        }
        frame.pc = next;
        push_frame(*frame.image, inst.target, inst.dst, inst.local_closure_call ? frame.retained : nullptr);
        Frame& callee_frame = frames_.back();
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            callee_frame.slots[i] = operand(frame, inst, i);
        }
        return;
    }
    case Op::CallIndirect: {
        hit("mir.call", inst.pos);
        const FnRefValue fn_ref = as<FnRefValue>(arg(frame, inst, 0));
        if (!fn_ref.image || fn_ref.function >= fn_ref.image->functions.size()) {
            throw std::logic_error("mir::run: indirect call target out of range");
        }
        const Module& callee_image = *fn_ref.image;
        const Function& callee = callee_image.functions[fn_ref.function];
        const int limit = in_destructor_ > 0 ? destructor_call_limit : call_limit;
        if (frames_.size() >= static_cast<std::size_t>(limit)) {
            fail("recursion", inst.pos, "recursion limit of " + std::to_string(limit) +
                               " nested calls exceeded in `" + callee.name + "`");
        }
        if (inst.args.size() != 1 + callee.parameters || callee.parameters > callee.slots.size()) {
            throw std::logic_error("mir::run: indirect call arity mismatch for `" + callee.name + "`");
        }
        frame.pc = next;
        push_frame(callee_image, fn_ref.function, inst.dst, fn_ref.retained);
        Frame& caller_frame = frames_[frames_.size() - 2];
        Frame& callee_frame = frames_.back();
        for (std::size_t i = 0; i < callee.parameters; ++i) {
            callee_frame.slots[i] = operand(caller_frame, inst, 1 + i, &callee);
        }
        return;
    }
    case Op::Print:
        print(frame, inst, arg(frame, inst, 0));
        break;
    case Op::Format:
        format(frame, inst);
        break;
    case Op::MakePoint: {
        if (inst.args.size() != 3) {
            throw std::logic_error("mir::run: make_point expects three operands");
        }
        Point p{as<double>(arg(frame, inst, 0)), as<double>(arg(frame, inst, 1)),
                as<double>(arg(frame, inst, 2))};
        store(frame, inst.dst, p);
        break;
    }
    case Op::AffineFlip:
        store(frame, inst.dst, Affine{});
        break;
    case Op::ApplyAffine: {
        hit("mir.arithmetic", inst.pos);
        (void)as<Affine>(arg(frame, inst, 0));
        const Point& p = as<Point>(arg(frame, inst, 1));
        Point r{-p[0], -p[1], p[2]};
        store(frame, inst.dst, r);
        break;
    }
    case Op::Distance: {
        hit("mir.arithmetic", inst.pos);
        const Point& a = as<Point>(arg(frame, inst, 0));
        const Point& b = as<Point>(arg(frame, inst, 1));
        const double d = salus_hypot3(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
        if (!std::isfinite(d)) {
            fail("overflow", inst.pos, "numeric overflow: the distance is not a finite f64");
        }
        store(frame, inst.dst, d);
        break;
    }
    case Op::Audit: {
        const std::string& reason = as<std::string>(arg(frame, inst, 0));
        const bool is_phi = inst.text == "phi_reveal";
        if (is_phi) {
            if (const char* err = salus::validate_phi_reveal_reason(reason)) {
                fail("panic", inst.pos, err);
            }
        }
        std::string sink_err;
        if (!salus::write_structured_audit_sink(is_phi ? "phi_reveal" : "trace_audit", reason, &sink_err)) {
            fail("panic", inst.pos, sink_err);
        }
        out_.flush();
        audit_ << salus::audit_line(reason);
        audit_.flush();
        break;
    }
    case Op::DevBreakpointIf:
        if (as<bool>(arg(frame, inst, 0))) hit("dev.breakpoint", inst.pos);
        break;
    case Op::DevTrace:
        (void)as<std::string>(arg(frame, inst, 0));
        hit("dev.trace", inst.pos);
        break;
    case Op::LiveIo: {
        live_io::Scalars scalars{};
        live_io::Resources resources{};
        std::string_view text;
        std::string_view extra;
        bool has_text = false;
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            const Value& value = arg(frame, inst, i);
            if (const auto* scalar = std::get_if<std::int32_t>(&value)) scalars[i] = *scalar;
            else if (const auto* object = std::get_if<ObjectHandle>(&value)) resources[i] = (*object)->resource.get();
            else {
                if (!has_text) { text = as<std::string>(value); has_text = true; }
                else extra = as<std::string>(value);
            }
        }
        const auto op = static_cast<live_io::Op>(inst.integer);
        if (live_io::may_block(op)) out_.flush();
        try {
            auto result = live_io::call(op, scalars, resources, text, extra);
            store_live_io_result(frame, inst, std::move(result));
        } catch (const live_io::Error& error) {
            fail("binary_io", inst.pos, error.what());
        } catch (const std::bad_alloc&) {
            fail("binary_io", inst.pos, "binary I/O allocation failed");
        }
        break;
    }
    case Op::ReadLine: {
        out_.flush(); // 블로킹하기 전에 프롬프트가 보이게 한다.
        if (before_input_) (*before_input_)();
        std::string line;
        bool read = false;
        if (debugger_ && debugger_->watches_reading()) {
            // 읽는 동안의 위치와 스택을 디버거에 알린다(정지가 아니므로 순번을 세지 않는다). 입력을 기다리던 자리에서 끝난
            // 세션을 기록하거나 그 자리까지 재생한다(mir.hpp의 Debugger::reading).
            const DebugSite at{task_, frame.debug_id, frames_.size(), inst.pos, false, &inst, frame.revision,
                               debugger_->stops()};
            const DebugStack stack = [this, pos = inst.pos] { return debug_stack(pos); };
            struct Reading {
                Debugger& debugger;
                ~Reading() { debugger.reading(nullptr, nullptr); }
            };
            debugger_->reading(&at, &stack);
            const Reading scope{*debugger_};
            read = salus::read_text_line(input_stream(), line);
        } else read = salus::read_text_line(input_stream(), line);
        if (!read) {
            fail("input", inst.pos, "cannot read a UTF-8 input line");
        }
        store(frame, inst.dst, std::move(line));
        break;
    }
    case Op::TextField: {
        // 어떤 슬롯에든 덮어써 저장하기 전에 뷰를 소유 문자열로 복사한다.
        std::string field(salus::text_field(as<std::string>(arg(frame, inst, 0)),
                                            as<std::string>(arg(frame, inst, 1)),
                                            as<std::int32_t>(arg(frame, inst, 2))));
        store(frame, inst.dst, std::move(field));
        break;
    }
    case Op::TextFieldCount: {
        const std::int32_t count = salus::text_field_count(as<std::string>(arg(frame, inst, 0)),
                                                           as<std::string>(arg(frame, inst, 1)));
        store(frame, inst.dst, count);
        break;
    }
    case Op::TextByteLen: {
        const std::int32_t length = salus::text_byte_len(as<std::string>(arg(frame, inst, 0)));
        store(frame, inst.dst, length);
        break;
    }
    case Op::TextContainsOnly: {
        const bool only = salus::text_contains_only(as<std::string>(arg(frame, inst, 0)),
                                                    as<std::string>(arg(frame, inst, 1)));
        store(frame, inst.dst, only);
        break;
    }
    case Op::TextTrim: {
        store(frame, inst.dst, std::string(salus::text_trim(as<std::string>(arg(frame, inst, 0)))));
        break;
    }
    case Op::TextContains: {
        store(frame, inst.dst, salus::text_contains(as<std::string>(arg(frame, inst, 0)),
                                                    as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextStartsWith: {
        store(frame, inst.dst, salus::text_starts_with(as<std::string>(arg(frame, inst, 0)),
                                                       as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextEndsWith: {
        store(frame, inst.dst, salus::text_ends_with(as<std::string>(arg(frame, inst, 0)),
                                                     as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextReplace: {
        store(frame, inst.dst, salus::text_replace(as<std::string>(arg(frame, inst, 0)),
                                                   as<std::string>(arg(frame, inst, 1)),
                                                   as<std::string>(arg(frame, inst, 2))));
        break;
    }
    case Op::TextByteAt: {
        store(frame, inst.dst, salus::text_byte_at(as<std::string>(arg(frame, inst, 0)),
                                                   as<std::int32_t>(arg(frame, inst, 1))));
        break;
    }
    case Op::TextSlice: {
        store(frame, inst.dst, salus::text_slice(as<std::string>(arg(frame, inst, 0)),
                                                 as<std::int32_t>(arg(frame, inst, 1)),
                                                 as<std::int32_t>(arg(frame, inst, 2))));
        break;
    }
    case Op::TextIndexOf: {
        store(frame, inst.dst, salus::text_index_of(as<std::string>(arg(frame, inst, 0)),
                                                    as<std::string>(arg(frame, inst, 1))));
        break;
    }
    case Op::CodeValid:
        store(frame, inst.dst, salus::native::is_valid_terminology_code(as<std::string>(arg(frame, inst, 0)), inst.integer));
        break;
    case Op::TextParseIntOk: {
        const bool ok = salus::text_parse_int_ok(as<std::string>(arg(frame, inst, 0)),
                                                 static_cast<std::int32_t>(inst.integer));
        store(frame, inst.dst, ok);
        break;
    }
    case Op::TextParseIntValue: {
        const std::int64_t val = salus::text_parse_int_value(as<std::string>(arg(frame, inst, 0)),
                                                             static_cast<std::int32_t>(inst.integer));
        switch (inst.integer) {
        case 0: store(frame, inst.dst, static_cast<std::uint8_t>(val)); break;
        case 1: store(frame, inst.dst, static_cast<std::uint16_t>(val)); break;
        case 2: store(frame, inst.dst, static_cast<std::uint32_t>(val)); break;
        case 3: store(frame, inst.dst, static_cast<std::int32_t>(val)); break;
        case 4: store(frame, inst.dst, val); break;
        case 5: store(frame, inst.dst, std::bit_cast<float>(static_cast<std::uint32_t>(val))); break;
        case 6: store(frame, inst.dst, static_cast<std::int8_t>(val)); break;
        case 7: store(frame, inst.dst, static_cast<std::int16_t>(val)); break;
        default: throw std::logic_error("invalid scalar kind in MIR VM");
        }
        break;
    }
    case Op::IntUnitConvertOk: {
        const bool round = inst.args.size() == 2;
        const std::int32_t mode = round ? as<std::int32_t>(arg(frame, inst, 1)) : 0;
        const std::int32_t overflow = static_cast<std::int32_t>(inst.integer);
        const Value& raw = arg(frame, inst, 0);
        bool ok = false;
        if (std::holds_alternative<std::int64_t>(raw)) {
            std::int64_t out = 0;
            ok = round
                ? eval_int_round_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out);
        } else {
            std::int32_t out = 0;
            ok = round
                ? eval_int_round_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out);
        }
        store(frame, inst.dst, ok);
        break;
    }
    case Op::IntUnitConvertValue: {
        const bool round = inst.args.size() == 2;
        const std::int32_t mode = round ? as<std::int32_t>(arg(frame, inst, 1)) : 0;
        const std::int32_t overflow = static_cast<std::int32_t>(inst.integer);
        const Value& raw = arg(frame, inst, 0);
        if (std::holds_alternative<std::int64_t>(raw)) {
            std::int64_t out = 0;
            (void)(round
                ? eval_int_round_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(std::get<std::int64_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out));
            store(frame, inst.dst, out);
        } else {
            std::int32_t out = 0;
            (void)(round
                ? eval_int_round_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                         overflow, mode, out)
                : eval_int_checked_convert(as<std::int32_t>(raw), inst.unit_ratio_num, inst.unit_ratio_den,
                                           overflow, out));
            store(frame, inst.dst, out);
        }
        break;
    }
    case Op::Guard:
        guard(inst, frame);
        break;
    case Op::Site:
        site(frame, inst);
        break;
    case Op::Branch:
        if (as<bool>(arg(frame, inst, 0))) {
            hit("mir.branch.true", inst.pos);
            next = inst.target;
        } else {
            hit("mir.branch.false", inst.pos);
            next = inst.otherwise;
        }
        break;
    case Op::Jump:
        next = inst.target;
        break;
    case Op::Unreachable:
        throw std::logic_error("entered an unreachable MIR instruction");
    case Op::CancelReturn:
    case Op::Return: {
        // 취소된 호출은 빈 결과를 담는다. 호출자는 그 슬롯을 읽기 전에 토큰을
        // 검사한다. 정상적인 소유 결과는 호출자에게 이전된다.
        if (inst.op == Op::Return) hit("mir.return", inst.pos);
        Value value = inst.args.empty() ? Value{} : operand(frame, inst, 0);
        const Index result_slot = frame.result_slot;
        pop_frame(); // `frame`을 무효화한다.
        if (frames_.empty()) {
            final_result_ = std::move(value);
            return;
        }
        store(frames_.back(), result_slot, std::move(value));
        return;
    }
    }
    frame.pc = next;
}

Value Machine::run_task(Index function_index, std::vector<Value> arguments,
                        std::shared_ptr<const CodeRevision> local_image) {
    // 디버그 중인 태스크는 반환, 패닉, 취소 중 어떤 방식으로 끝나든 종료를 보고한다.
    struct Finish {
        Debugger* debugger;
        std::uint64_t task;
        ~Finish() {
            if (debugger) debugger->task_finished(task);
        }
    };
    if (debugger_) {
        task_ = debugger_->task_started();
    }
    const Finish finish{debugger_, task_};
    push_frame(module_, function_index, none, std::move(local_image));
    Frame& root = frames_.back();
    if (arguments.size() != root.function->parameters) {
        throw std::logic_error("mir::run: task arity mismatch for `" + root.function->name + "`");
    }
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        root.slots[i] = std::move(arguments[i]);
    }
    run_frames(0);
    return std::move(final_result_);
}

coop::Routine<int> run_mir_task(
    MirTaskSession* session,
    const Module* origin,
    Index function_index,
    std::vector<Value> arguments,
    std::shared_ptr<const CodeRevision> local_image,
    std::shared_ptr<const CodeRevision> job_image,
    std::shared_ptr<int> lease,
    bool is_job,
    bool is_entry) {
    (void)lease;
    Machine machine(session->module, session->out, session->audit, session->hits,
                    session->debugger, session->before_input, std::move(job_image), session);
    struct TaskGuard {
        Machine& machine;
        bool started_debug = false;
        ~TaskGuard() {
            machine.finish_task_scopes();
            if (started_debug) machine.finish_debug_task();
        }
    } guard{machine, false};
    if (session->debugger) {
        machine.start_debug_task([&] {
            guard.started_debug = true;
            if (session->module.tasks || session->debugger->live) {
                session->scheduler.observe_panics([&machine](const char* kind, Position pos) {
                    machine.debug_panic(kind, pos);
                });
            }
        });
    }
    machine.push_root_frame(*origin, function_index, std::move(local_image));
    Frame& root = machine.back_frame();
    if (arguments.size() != root.function->parameters) {
        throw std::logic_error("mir::run: task arity mismatch for `" + root.function->name + "`");
    }
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        root.slots[i] = std::move(arguments[i]);
    }
    co_await machine.run_frames_async(0);
    if (machine.cancellation()) throw coop::Cancelled{machine.cancellation()};
    Value value = std::move(machine.final_result_ref());
    if (is_entry) {
        if (session->module.result_main) {
            const auto tag = std::get<std::int32_t>(std::get<ObjectHandle>(value)->children.front());
            machine.drop_entry_value(std::move(value));
            machine.drain_session_channels();
            co_return tag;
        }
        const int code = session->module.entry_kind() == EntryKind::I32 ? std::get<std::int32_t>(value) : 0;
        machine.drain_session_channels();
        co_return code;
    }
    co_return is_job ? std::get<std::int32_t>(value) : 0;
}

coop::Routine<int> Machine::run_frames_async(std::size_t base) {
    try {
        while (frames_.size() > base) {
            if (!hits_ && !debugger_) {
                if (run_fast(base, true)) break;
                if (frames_.size() <= base) break;
            }
            Frame& frame = frames_.back();
            const auto& code = frame.function->code;
            if (frame.pc >= code.size()) {
                throw std::logic_error("mir::run: control fell off the end of `" + frame.function->name + "`");
            }
            const Instruction& inst = code[frame.pc];
            if (debugger_) frame.debug_pc = frame.pc;
            const Index pc = frame.pc;
            const Index next = pc + 1;

            switch (inst.op) {
            case Op::Send: {
                const std::int32_t channel = as<std::int32_t>(arg(frame, inst, 0));
                Value payload = operand(frame, inst, 1);
                auto boxed = std::make_shared<Value>(std::move(payload));
                try {
                    co_await session_->scheduler.send_payload(session_->channels.at(channel), {0, boxed}, inst.pos);
                } catch (const coop::Cancelled& cancel) {
                    drop_value(std::move(*boxed));
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::Receive: {
                const std::int32_t channel = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                try {
                    auto raw = co_await session_->scheduler.receive_payload(
                        session_->channels.at(channel), inst.pos);
                    store(frames_.back(), dst, std::move(*std::static_pointer_cast<Value>(raw.boxed)));
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::ScopeJoin: {
                const std::int32_t scope = as<std::int32_t>(arg(frame, inst, 0));
                try {
                    co_await session_->scheduler.join(session_->groups.at(scope), inst.pos);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::ScopeClose: {
                const std::int32_t id = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                const Position pos = inst.pos;
                if (opened_scopes_.empty() || opened_scopes_.back() != id) {
                    throw std::logic_error("invalid scope close order");
                }
                auto group = session_->groups.at(id);
                session_->scheduler.leave_scope(group);
                opened_scopes_.pop_back();
                session_->groups.erase(id);
                bool completed = false;
                if (!cancellation_ || cancellation_ == group) {
                    cancellation_.reset();
                    try {
                        if (group->expired) co_await session_->scheduler.join(group, pos);
                        completed = !group->expired;
                    } catch (const coop::Cancelled& cancel) {
                        cancellation_ = cancel.group;
                    }
                }
                store(frames_.back(), dst, completed);
                frames_.back().pc = next;
                break;
            }
            case Op::NextJob: {
                const std::int32_t scope = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                try {
                    const std::int32_t val = co_await session_->scheduler.next_job(
                        session_->groups.at(scope), inst.pos);
                    store(frames_.back(), dst, val);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::SleepUntil: {
                const std::int32_t tick = as<std::int32_t>(arg(frame, inst, 0));
                try {
                    co_await session_->scheduler.sleep_until(tick, inst.pos);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::AtomicLoad: {
                const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
                const Index dst = inst.dst;
                try {
                    const std::int32_t val = co_await session_->scheduler.load(
                        session_->atomics.at(cell), inst.pos, in_destructor_ > 0);
                    store(frames_.back(), dst, val);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                frames_.back().pc = next;
                break;
            }
            case Op::AtomicStore: {
                const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
                const std::int32_t value = as<std::int32_t>(arg(frame, inst, 1));
                const Position pos = inst.pos;
                const Instruction* inst_ptr = &inst;
                std::optional<std::int32_t> previous;
                try {
                    co_await session_->scheduler.store(
                        session_->atomics.at(cell), value, pos, in_destructor_ > 0,
                        debugger_ ? &previous : nullptr);
                } catch (const coop::Cancelled& cancel) {
                    cancellation_ = cancel.group;
                }
                if (previous && *previous != value) {
                    Frame& cur = frames_.back();
                    const DebugSite at{task_, cur.debug_id, frames_.size(), pos, false, inst_ptr, cur.revision,
                                       debugger_->stop_started()};
                    debugger_->data_change(at, cell, *previous, value, [this, pos] { return debug_stack(pos); });
                }
                frames_.back().pc = next;
                break;
            }
            case Op::Spawn:
            case Op::SpawnJob: {
                if (inst.args.empty()) throw std::logic_error("mir::run: spawn lacks a scope operand");
                if (inst.target >= frame.image->functions.size()) {
                    throw std::logic_error("mir::run: spawn target out of range");
                }
                const Function& callee = frame.image->functions[inst.target];
                const bool job = inst.op == Op::SpawnJob;
                if (inst.args.size() != 1 + callee.parameters + job || callee.parameters > callee.slots.size()) {
                    throw std::logic_error("mir::run: spawn arity mismatch for `" + callee.name + "`");
                }
                const std::int32_t scope = as<std::int32_t>(arg(frame, inst, 0));
                std::vector<Value> captured;
                captured.reserve(callee.parameters);
                for (std::size_t i = 1; i <= callee.parameters; ++i) {
                    captured.push_back(operand(frame, inst, i));
                }
                auto lease = debugger_ && debugger_->live
                    ? debugger_->live->retain_async(callee.pos.file, callee.name)
                    : nullptr;
                const Position pos = inst.pos;
                if (job) {
                    const auto priority = as<std::int32_t>(arg(frame, inst, inst.args.size() - 1));
                    if (session_->options.job_workers != 0) {
                        const Module& child_mod = *frame.image;
                        std::function<int()> kernel = [&child_mod, out = &out_, audit = &audit_, hits = hits_,
                                                       dbg = debugger_, bi = before_input_, target = inst.target,
                                                       retained = frame.retained, lease = std::move(lease),
                                                       arguments = std::move(captured)]() mutable -> int {
                            (void)lease;
                            Machine child(child_mod, *out, *audit, hits, dbg, bi, retained, nullptr);
                            Value result = child.run_task(target, std::move(arguments), nullptr);
                            return std::get<std::int32_t>(result);
                        };
                        try {
                            co_await session_->scheduler.spawn_job(
                                session_->groups.at(scope), {}, pos, static_cast<JobPriority>(priority),
                                0, std::move(kernel), false);
                        } catch (const coop::Cancelled& cancel) {
                            cancellation_ = cancel.group;
                        }
                    } else {
                        auto child = run_mir_task(
                            session_, frame.image, inst.target, std::move(captured),
                            inst.local_closure_call ? frame.retained : nullptr, frame.retained,
                            std::move(lease), true, false);
                        try {
                            co_await session_->scheduler.spawn_job(
                                session_->groups.at(scope), std::move(child), pos,
                                static_cast<JobPriority>(priority), 0, {}, false);
                        } catch (const coop::Cancelled& cancel) {
                            cancellation_ = cancel.group;
                        }
                    }
                } else {
                    auto child = run_mir_task(
                        session_, frame.image, inst.target, std::move(captured),
                        inst.local_closure_call ? frame.retained : nullptr, nullptr,
                        std::move(lease), false, false);
                    try {
                        co_await session_->scheduler.spawn(session_->groups.at(scope), std::move(child), pos);
                    } catch (const coop::Cancelled& cancel) {
                        cancellation_ = cancel.group;
                    }
                }
                frames_.back().pc = next;
                break;
            }
            case Op::Supervise: {
                const std::int32_t max_restarts = as<std::int32_t>(arg(frame, inst, 0));
                const std::int32_t within_ticks = as<std::int32_t>(arg(frame, inst, 1));
                if (max_restarts < 0) fail("supervisor", inst.pos, "supervisor max_restarts must be non-negative");
                if (within_ticks < 0) fail("supervisor", inst.pos, "supervisor within_ticks must be non-negative");
                if (inst.target >= frame.image->functions.size() ||
                    inst.secondary_target >= frame.image->functions.size()) {
                    throw std::logic_error("mir::run: supervise target out of range");
                }
                const Module& origin = *frame.image;
                const Index child_idx = inst.target;
                const Index fail_idx = inst.secondary_target;
                const Index dst = inst.dst;
                std::vector<Value> child_args;
                for (std::size_t i = 2; i < inst.args.size(); ++i) child_args.push_back(operand(frame, inst, i));
                struct SuperviseArgsGuard {
                    Machine& vm;
                    std::vector<Value>& args;
                    ~SuperviseArgsGuard() {
                        for (Value& v : args) vm.drop_value(std::move(v));
                    }
                } sup_guard{*this, child_args};
                const auto clone_args = [&]() {
                    std::vector<Value> out;
                    out.reserve(child_args.size());
                    for (const Value& v : child_args) {
                        if (const auto* obj = std::get_if<ObjectHandle>(&v); obj && *obj && (*obj)->arc) {
                            auto copy = std::make_shared<Object>();
                            copy->origin = (*obj)->origin;
                            copy->retained = (*obj)->retained;
                            copy->type = (*obj)->type;
                            copy->created = (*obj)->created;
                            copy->arc = (*obj)->arc;
                            copy->arc->retain();
                            out.push_back(std::move(copy));
                        } else {
                            out.push_back(v);
                        }
                    }
                    return out;
                };

                std::deque<std::int32_t> failures;
                std::int32_t attempt = 0;
                bool succeeded = false;
                const std::size_t child_base = frames_.size();
                const std::size_t saved_scopes = opened_scopes_.size();
                while (true) {
                    ++attempt;
                    bool failed = false;
                    auto prev_notifier = std::move(panic_notifier_);
                    panic_notifier_ = [this, &origin, fail_idx, attempt]() {
                        const std::size_t notify_base = frames_.size();
                        push_frame(origin, fail_idx, none);
                        frames_.back().slots[0] = Value{attempt};
                        run_frames(notify_base);
                    };
                    try {
                        auto attempt_args = clone_args();
                        push_frame(origin, child_idx, none);
                        for (std::size_t i = 0; i < attempt_args.size(); ++i)
                            frames_.back().slots[i] = std::move(attempt_args[i]);
                        co_await run_frames_async(child_base);
                        succeeded = true;
                    } catch (const Diagnostic&) {
                        unwind_scopes_to(saved_scopes);
                        if (session_->scheduler.is_aborting()) {
                            panic_notifier_ = std::move(prev_notifier);
                            throw;
                        }
                        failed = true;
                    }
                    panic_notifier_ = std::move(prev_notifier);
                    if (!failed) break;
                    const std::int32_t now = session_->scheduler.now();
                    failures.push_back(now);
                    while (!failures.empty() && (now - failures.front()) > within_ticks) failures.pop_front();
                    if (max_restarts == 0 || static_cast<std::int32_t>(failures.size()) > max_restarts) {
                        succeeded = false;
                        break;
                    }
                }
                store(frames_.back(), dst, succeeded);
                frames_.back().pc = next;
                break;
            }
            case Op::LiveIo: {
                const auto op = static_cast<live_io::Op>(inst.integer);
                if (live_io::is_async_socket_op(op) && in_destructor_ == 0) {
                    live_io::Scalars scalars{};
                    live_io::Resources resources{};
                    std::string text;
                    std::string extra;
                    bool has_text = false;
                    for (std::size_t i = 0; i < inst.args.size(); ++i) {
                        const Value& val = arg(frame, inst, i);
                        if (const auto* scalar = std::get_if<std::int32_t>(&val)) scalars[i] = *scalar;
                        else if (const auto* object = std::get_if<ObjectHandle>(&val)) {
                            resources[i] = (*object)->resource.get();
                        } else {
                            if (!has_text) { text = as<std::string>(val); has_text = true; }
                            else extra = as<std::string>(val);
                        }
                    }
                    out_.flush();
                    const Position pos = inst.pos;
                    const Instruction* inst_ptr = &inst;
                    try {
                        auto result = co_await session_->scheduler.live_io_call(
                            op, scalars, resources, std::move(text), std::move(extra));
                        store_live_io_result(frames_.back(), *inst_ptr, std::move(result));
                    } catch (const live_io::Error& error) {
                        fail("binary_io", pos, error.what());
                    } catch (const std::bad_alloc&) {
                        fail("binary_io", pos, "binary I/O allocation failed");
                    }
                    frames_.back().pc = next;
                    break;
                }
                step();
                break;
            }
            default:
                step();
                break;
            }
        }
    } catch (const Diagnostic& d) {
        if (unwinding_ > 0) {
            halt(d);
        }
        unwind_frames(base);
        throw;
    }
    co_return 0;
}

} // namespace

int Machine::run_entry() {
    Value value = run_task(module_.entry, {});
    if (cancellation_) return 0;
    if (module_.result_main) {
        const auto tag = std::get<std::int32_t>(std::get<ObjectHandle>(value)->children.front());
        drop_value(std::move(value));
        return tag;
    }
    return module_.entry_kind() == EntryKind::I32 ? std::get<std::int32_t>(value) : 0;
}

EntryOutcome run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, const RunOptions& options, Debugger* debugger) {
    verify_entry_or_throw(module);
    const auto& entry = module.functions.at(module.entry);
    if (module.live_io && (options.tape || options.choices || debugger))
        throw Diagnostic{entry.pos, "E_RUNTIME", "binary I/O is unavailable in recording, replay, debugging or schedule exploration"};
    int value;
    try {
        if (module.tasks || options.choices || options.input || (debugger && debugger->live)) {
            coop::TaskHit observe;
            // 스케줄러가 고른 대기자·타이머·취소·원자 연산의 위치는 그 연산의 원래 파일을 유지한다.
            if (hits) observe = [&](const char* name, Position pos) { write_hit(module, out, *hits, name, pos); };
            MirTaskSession session(module, options, std::move(observe), out, audit, hits, debugger,
                                   options.before_input ? &options.before_input : nullptr);
            value = session.scheduler.run(
                run_mir_task(&session, &module, module.entry, {}, nullptr, nullptr, nullptr, false, true),
                entry.pos);
        } else {
            Machine machine(module, out, audit, hits, debugger,
                            options.before_input ? &options.before_input : nullptr,
                            {}, nullptr, options.debug_show_strings);
            value = machine.run_entry();
        }
    } catch (const coop::Halt& halted) {
        throw halted.diagnostic;
    }
    out.flush();
    const EntryOutcome outcome{module.entry_kind(), value};
    report_entry_outcome(outcome, audit, options.result_trace);
    return outcome;
}

} // namespace salus::mir
