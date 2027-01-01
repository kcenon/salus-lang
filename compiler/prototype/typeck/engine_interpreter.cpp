#include "engine_interpreter.hpp"
#include "engine_internal.hpp"
#include "arc_storage.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "integer_unit_convert.hpp"
#include "live_io.hpp"
#include "native_text.hpp"
#include "scalar_io.hpp"
#include "spatial.hpp"
#include "sync_storage.hpp"
#include "vector_retain.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus {
namespace {

using namespace detail;
using namespace engine_detail;

// ---------------------------------------------------------------------------
// 인터프리터
// ---------------------------------------------------------------------------

struct Object;

struct Value {
    double number = 0.0;
    float number32 = 0.0f;
    std::int32_t integer = 0; // i32 값이며 절대 double을 거치지 않는다.
    std::int8_t i8 = 0;
    std::int16_t i16 = 0;
    std::uint8_t u8 = 0;
    std::uint16_t u16 = 0;
    std::uint32_t u32 = 0;
    std::uint64_t u64 = 0;
    std::int64_t i64 = 0;
    std::uint32_t ch = 0;
    std::shared_ptr<Object> cell_box; // 어휘적 대여는 소유 셀의 저장 위치를 넘지 않는다.
    I32Range range{};
    bool boolean = false;
    std::string text; // 일반 텍스트 또는 보호된 데이터의 (절대 표시되지 않는) 내용이다.
    std::array<double, 3> xyz{};
    struct SliceData {
        std::shared_ptr<std::vector<Value>> items;
        std::shared_ptr<Object> object;
        std::int32_t offset = 0;
        std::int32_t length = 0;
    };
    std::shared_ptr<SliceData> slice;
    // 소유 원소가 없는 배열은 공유 중에 불변이다.
    // 복사는 얕다. 반복 `[v; N]`은 단일 값 v를 저장하며,
    // 논리적 길이는 타입에 있다.
    std::shared_ptr<std::vector<Value>> items;
    // 구조체 또는 소유 원소의 배열이다. 정확히 소유된 값만 객체를
    // 가진다. 소유권은 명시적이며(Object::owner), 공유 포인터는 대여와 낡은 등록을 위해
    // 저장소를 살려 둘 뿐 절대 해제하지 않는다.
    std::shared_ptr<Object> object;
    // 복사 가능한 태스크 핸들이다. 공유되므로 모든 보유자가 대상을 살려 둔다.
    std::shared_ptr<coop::Channel> channel;
    std::shared_ptr<coop::Group> group;
    std::shared_ptr<coop::AtomicI32> atomic; // 복사본과 복제본은 셀을 공유한다.
    const Function* fn_ptr = nullptr;
    Value* ref_cell = nullptr;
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
    std::unique_ptr<salus::SyncResource> sync_resource;
};

struct InterpSyncResource : salus::SyncResource {
    virtual bool take_on_drop(bool is_unwinding, Value& out_payload) noexcept {
        (void)out_payload;
        on_drop(is_unwinding);
        return false;
    }
};

struct InterpGuardResource : InterpSyncResource {
    virtual Value get_payload() const = 0;
    virtual Value swap_payload(Value&& next) = 0;
};

struct InterpMutexObjResource final : InterpSyncResource {
    explicit InterpMutexObjResource(std::shared_ptr<salus::MutexState<Value>> s) : state(std::move(s)) {}
    bool take_on_drop(bool is_unwinding, Value& out_payload) noexcept override {
        (void)is_unwinding;
        if (state.use_count() == 1) {
            std::lock_guard<std::mutex> lk(state->mu);
            out_payload = std::exchange(state->payload, Value{});
            return out_payload.object != nullptr;
        }
        return false;
    }
    std::shared_ptr<salus::MutexState<Value>> state;
};

struct InterpMutexGuardResource final : InterpGuardResource {
    explicit InterpMutexGuardResource(std::shared_ptr<salus::MutexState<Value>> s) : state(std::move(s)) {}
    ~InterpMutexGuardResource() override { on_drop(false); }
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

struct InterpRwLockObjResource final : InterpSyncResource {
    explicit InterpRwLockObjResource(std::shared_ptr<salus::RwLockState<Value>> s) : state(std::move(s)) {}
    bool take_on_drop(bool is_unwinding, Value& out_payload) noexcept override {
        (void)is_unwinding;
        if (state.use_count() == 1) {
            std::lock_guard<std::mutex> lk(state->mu);
            out_payload = std::exchange(state->payload, Value{});
            return out_payload.object != nullptr;
        }
        return false;
    }
    std::shared_ptr<salus::RwLockState<Value>> state;
};

struct InterpRwLockReadGuardResource final : InterpGuardResource {
    explicit InterpRwLockReadGuardResource(std::shared_ptr<salus::RwLockState<Value>> s) : state(std::move(s)) {}
    ~InterpRwLockReadGuardResource() override { on_drop(false); }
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

struct InterpRwLockWriteGuardResource final : InterpGuardResource {
    explicit InterpRwLockWriteGuardResource(std::shared_ptr<salus::RwLockState<Value>> s) : state(std::move(s)) {}
    ~InterpRwLockWriteGuardResource() override { on_drop(false); }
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

// 소유권을 등록할 때의 토큰을 보관한다. 소유자가 바뀌면 기존 토큰으로 객체를 해제할 수 없다.
struct Owned {
    std::shared_ptr<Object> object;
    std::uint64_t token = 0;
    bool live() const { return object && object->owner == token && !object->released; }
};

std::uint64_t unsigned_value(const Value& value, Kind kind) {
    if (kind == Kind::UInt8) return value.u8;
    if (kind == Kind::UInt16) return value.u16;
    if (kind == Kind::UInt32) return value.u32;
    return value.u64;
}

std::int64_t to_i64(const Value& value, Kind source) {
    if (source == Kind::Int8) return value.i8;
    if (source == Kind::Int16) return value.i16;
    if (source == Kind::Int64) return value.i64;
    if (source == Kind::Int32) return value.integer;
    return static_cast<std::int64_t>(unsigned_value(value, source));
}

Value make_unsigned(std::uint64_t value, Kind kind) {
    Value result;
    if (kind == Kind::UInt8) result.u8 = static_cast<std::uint8_t>(value);
    else if (kind == Kind::UInt16) result.u16 = static_cast<std::uint16_t>(value);
    else if (kind == Kind::UInt32) result.u32 = static_cast<std::uint32_t>(value);
    else result.u64 = value;
    return result;
}

using coop::Halt;

// 한 줄에 감사 이벤트 하나다. 백슬래시와 모든 제어 바이트를 이스케이프한다.
std::string display(const Value& value, const Type& type) {
    const Type& t = type.referent();
    switch (t.kind) {
    case Kind::Float32:
        return format_float32(value.number32) + (t.unit.symbols.empty() ? "" : " " + unit_text(t.unit));
    case Kind::Number: {
        std::string s = format_number(value.number);
        if (!t.unit.symbols.empty()) {
            s += " " + unit_text(t.unit);
        }
        return s;
    }
    case Kind::Int8:
        return std::to_string(value.i8);
    case Kind::Int16:
        return std::to_string(value.i16);
    case Kind::Int32:
        return std::to_string(value.integer) + (t.unit.symbols.empty() ? "" : " " + unit_text(t.unit));
    case Kind::Int64:
        return std::to_string(value.i64) + (t.unit.symbols.empty() ? "" : " " + unit_text(t.unit));
    case Kind::UInt8: case Kind::UInt16: case Kind::UInt32: case Kind::UInt64: case Kind::USize:
        return std::to_string(unsigned_value(value, t.kind));
    case Kind::Char:
        return encode_utf8_scalar(value.ch);
    case Kind::RangeValue:
        return display(value, t.structure->bounded_range()->base);
    case Kind::Range:
        return value.range.text();
    case Kind::Bool:
        return value.boolean ? "true" : "false";
    case Kind::Text: case Kind::LoincCode: case Kind::SnomedCode: case Kind::Kcd8Code: case Kind::Kcd9Code:
        return value.text;
    case Kind::Point:
        return format_point(type_text(t), value.xyz);
    case Kind::Affine:
        return "Affine<" + frame_name(t.frame) + "," + frame_name(t.target) + ">::flip_xy";
    default:
        // 검사된 프로그램에서는 도달할 수 없다. 보호된 내용을 절대 드러내지 않는다.
        return "<redacted>";
    }
}

std::string console_value(const Value& value, const Type& type) {
    const Type& t = type.referent();
    switch (t.kind) {
    case Kind::Int8: case Kind::Int16: case Kind::USize:
    case Kind::UInt8: case Kind::UInt16: case Kind::UInt32: case Kind::UInt64: case Kind::Int64: case Kind::RangeValue:
    case Kind::Number: case Kind::Float32: case Kind::Int32: case Kind::Range: case Kind::Bool: case Kind::Point: case Kind::Affine:
        return display(value, t);
    case Kind::Char:
        return format_char_literal(value.ch);
    case Kind::Void: return {};
    case Kind::JobPriority: return "task::Priority::" + std::string(job_priority_names.at(value.integer));
    case Kind::RoundingMode: return "RoundingMode::" + std::string(rounding_mode_names.at(value.integer));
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
                coop::Scheduler& scheduler, bool mask_output = false,
                std::vector<std::shared_ptr<coop::Channel>>* channels = nullptr)
        : analysis_(analysis), in_(in), out_(out), audit_(audit), scheduler_(scheduler), mask_output_(mask_output),
          channels_(channels) {}

    static coop::Routine<int> task(const Analysis& analysis, std::istream& in, std::ostream& out, std::ostream& audit,
                                   coop::Scheduler& scheduler, const Function& fn,
                                   std::vector<Value> args, Position pos, bool mask_output = false,
                                   std::vector<std::shared_ptr<coop::Channel>>* channels = nullptr) {
        Interpreter interpreter(analysis, in, out, audit, scheduler, mask_output, channels);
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
        if (object.sync_resource) {
            Value dead_payload;
            bool has_dead = false;
            if (auto* interp = dynamic_cast<InterpSyncResource*>(object.sync_resource.get())) {
                has_dead = interp->take_on_drop(unwinding_ > 0, dead_payload);
            } else {
                object.sync_resource->on_drop(unwinding_ > 0);
            }
            object.sync_resource.reset();
            if (has_dead && dead_payload.object) {
                release(Owned{dead_payload.object, dead_payload.object->owner});
            }
        }
        if (auto arc = std::exchange(object.arc, {}); arc && arc->release())
            release(Owned{arc->box, object.children});
        const Function* destructor = object.structure ? object.structure->effective_destructor() : nullptr;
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
            if (!fn.params[i].type.is_live_handle_borrow() && !parameters[i].is_borrowed_value())
                adopt(args[i]);
            env.locals.emplace(fn.params[i].name, std::move(args[i]));
        }
        if (sync_eval_depth_ < sync_expression_limit && is_sync_fn(fn))
            co_return invoke_sync(fn, env, frame);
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
            const bool borrowed_result = analysis_.signatures.at(&fn).result.is_borrowed_value();
            Value result;
            try {
                Env body{&env, {}};
                result = co_await eval_block(fn.body, body);
                const Type& result_type = analysis_.signatures.at(&fn).result;
                if (!result.object && is_unit_result(result_type))
                    result = make_variant(result_type.structure, 0, {});
                if (!borrowed_result) adopt_at(frame, result);
            } catch (FunctionReturn& returned) {
                result = std::move(returned.value);
                const Owned pending = std::exchange(returns_.back(), Owned{});
                if (!borrowed_result && result.object) {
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
            drain(frame + (!borrowed_result && result.object ? 1 : 0));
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
        const auto local_it = analysis_.locals.find(&st);
        const bool borrowed_local = local_it != analysis_.locals.end() && local_it->second.is_borrowed_value();
        if (!borrowed_local) adopt_at(mark, v);
        drain(mark + (!borrowed_local && v.object ? 1 : 0));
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
            const bool borrowed_tail = !statements.empty() && statements.back().kind == Statement::Kind::Tail &&
                analysis_.exprs.contains(&statements.back().values.front()) &&
                analysis_.exprs.at(&statements.back().values.front()).type.is_borrowed_value();
            if (!borrowed_tail) adopt_at(mark, result);
            drain(mark + (!borrowed_tail && result.object ? 1 : 0));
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

    static bool uses_borrowed_struct_interp(const Type& ref_ty) {
        return ref_ty.kind == Kind::Ref && !ref_ty.is_str_ref() && !ref_ty.is_cell_ref() &&
               ref_ty.element &&
               (ref_ty.element->kind == Kind::Struct ||
                ref_ty.element->kind == Kind::Closure ||
                ref_ty.element->kind == Kind::PatientId) &&
               !(ref_ty.is_mut() && ref_ty.element->structure && ref_ty.element->structure->is_arc());
    }

    static void detach_copy_array(Value& v, std::int32_t logical_len) {
        if (!v.items) return;
        const std::size_t len = static_cast<std::size_t>(logical_len > 0 ? logical_len : 0);
        if (v.items.use_count() > 1 || (v.items->size() == 1 && len > 1)) {
            v.items = v.items->size() == 1
                ? std::make_shared<std::vector<Value>>(len, v.items->front())
                : std::make_shared<std::vector<Value>>(*v.items);
        }
    }

    Value clone_copy_value(const Value& src, const Type& raw_type) {
        const Type& t = raw_type.referent();
        if (src.object) {
            std::vector<Value> cloned_slots;
            cloned_slots.reserve(src.object->slots.size());
            if (!src.object->structure) {
                const Type elem_t = t.element ? *t.element : Type{};
                for (const Value& el : src.object->slots) {
                    cloned_slots.push_back(clone_copy_value(el, elem_t));
                }
                return own(nullptr, std::move(cloned_slots));
            }
            if (!t.structure->variants.empty()) {
                const std::int32_t tag = src.object->slots.front().integer;
                cloned_slots.push_back(src.object->slots.front());
                const auto& vfields = t.structure->variants.at(static_cast<std::size_t>(tag)).fields;
                for (std::size_t i = 0; i < vfields.size() && 1 + i < src.object->slots.size(); ++i) {
                    cloned_slots.push_back(clone_copy_value(src.object->slots[1 + i], vfields[i]));
                }
                return own(t.structure, std::move(cloned_slots));
            }
            const auto& fields = t.structure->fields;
            for (std::size_t i = 0; i < src.object->slots.size(); ++i) {
                const Type ft = i < fields.size() ? fields[i] : Type{};
                cloned_slots.push_back(clone_copy_value(src.object->slots[i], ft));
            }
            return own(t.structure, std::move(cloned_slots));
        }
        if (src.items) {
            const Type elem_t = t.element ? *t.element : Type{};
            auto copy = std::make_shared<std::vector<Value>>();
            copy->reserve(src.items->size());
            for (const Value& el : *src.items) {
                copy->push_back(clone_copy_value(el, elem_t));
            }
            Value v;
            v.items = std::move(copy);
            return v;
        }
        return src;
    }

    Value read_through_ref(const Value& ref_val, const Type& elem_type) {
        if (ref_val.ref_cell != nullptr) return clone_copy_value(*ref_val.ref_cell, elem_type);
        return clone_copy_value(ref_val, elem_type);
    }

    static void swap_object_contents(const std::shared_ptr<Object>& dst, const std::shared_ptr<Object>& src) {
        std::swap(dst->slots, src->slots);
        std::swap(dst->resource, src->resource);
        std::swap(dst->sync_resource, src->sync_resource);
        std::swap(dst->retain_gap, src->retain_gap);
        std::swap(dst->arc, src->arc);
        for (Value& child : dst->slots) {
            if (child.object) child.object->owner = dst->children;
        }
        for (Value& child : src->slots) {
            if (child.object) child.object->owner = src->children;
        }
    }

    void write_through_ref(const Value& ref_val, Value next) {
        if (ref_val.ref_cell != nullptr) {
            if (next.object && ref_val.ref_cell->object) {
                swap_object_contents(ref_val.ref_cell->object, next.object);
                release(Owned{next.object, next.object->owner});
                return;
            }
            *ref_val.ref_cell = std::move(next);
            return;
        }
        if (ref_val.object && next.object) {
            swap_object_contents(ref_val.object, next.object);
            release(Owned{next.object, next.object->owner});
        }
    }

    coop::Routine<Value*> resolve_place_cell(const Expr& place, Env& env, bool is_mut) {
        if (place.kind == Expr::Kind::Name) {
            Local* local = env.find(place.text);
            if (!local) fail(place.pos, "E_RUNTIME", "no value for checked binding `" + place.text + "`");
            Value* cell = local->value.ref_cell ? local->value.ref_cell : &local->value;
            const Type& pt = info(place).type.referent();
            if (is_mut && pt.kind == Kind::Array && !is_owned(pt)) detach_copy_array(*cell, pt.length);
            co_return cell;
        }
        if (place.kind == Expr::Kind::Unary && place.text == "*") {
            const Value inner = co_await eval(place.args[0], env);
            if (!inner.ref_cell) fail(place.pos, "E_RUNTIME", "cannot resolve non-cell dereference place");
            const Type& pt = info(place).type.referent();
            if (is_mut && pt.kind == Kind::Array && !is_owned(pt)) detach_copy_array(*inner.ref_cell, pt.length);
            co_return inner.ref_cell;
        }
        if (place.kind == Expr::Kind::Field) {
            const Value receiver = co_await borrow(place.args[0], env);
            Value* cell = &receiver.object->slots.at(info(place).field_index);
            const Type& ft = info(place).type.referent();
            if (is_mut && ft.kind == Kind::Array && !is_owned(ft)) detach_copy_array(*cell, ft.length);
            co_return cell;
        }
        if (place.kind == Expr::Kind::Index) {
            const Type& seq_ty = info(place.args[0]).type.referent();
            if (seq_ty.kind == Kind::Slice) {
                Value seq_val = co_await borrow(place.args[0], env);
                if (seq_val.ref_cell) seq_val = *seq_val.ref_cell;
                const Value idx_v = co_await eval(place.args[1], env);
                const std::int32_t idx = idx_v.integer;
                const auto& sl = *seq_val.slice;
                if (idx < 0 || idx >= sl.length) fail(place.pos, "E_RUNTIME", "slice index out of bounds");
                const std::size_t pos_idx = static_cast<std::size_t>(sl.offset) + static_cast<std::size_t>(idx);
                if (sl.object) {
                    sl.object->retain_gap.finish(sl.object->slots);
                    co_return &sl.object->slots.at(pos_idx);
                }
                const std::size_t phys = sl.items->size() == 1 ? 0 : pos_idx;
                co_return &sl.items->at(phys);
            }
            if (seq_ty.kind == Kind::Struct) {
                Value seq_val = co_await borrow(place.args[0], env);
                if (seq_val.ref_cell) seq_val = *seq_val.ref_cell;
                const Value idx_v = co_await eval(place.args[1], env);
                const std::int32_t idx = idx_v.integer;
                seq_val.object->retain_gap.finish(seq_val.object->slots);
                if (idx < 0 || static_cast<std::size_t>(idx) >= seq_val.object->slots.size())
                    fail(place.pos, "E_RUNTIME", std::string(vector_index_error));
                co_return &seq_val.object->slots.at(static_cast<std::size_t>(idx));
            }
            Value* arr_cell = co_await resolve_place_cell(place.args[0], env, is_mut);
            const Value idx_v = co_await eval(place.args[1], env);
            const std::int32_t idx = idx_v.integer;
            if (idx < 0 || idx >= seq_ty.length) fail(place.pos, "E_RUNTIME", "array index out of bounds");
            if (arr_cell->object) co_return &arr_cell->object->slots.at(static_cast<std::size_t>(idx));
            if (is_mut) detach_copy_array(*arr_cell, seq_ty.length);
            const std::size_t phys = arr_cell->items->size() == 1 ? 0 : static_cast<std::size_t>(idx);
            Value* elem = &arr_cell->items->at(phys);
            const Type& et = info(place).type.referent();
            if (is_mut && et.kind == Kind::Array && !is_owned(et)) detach_copy_array(*elem, et.length);
            co_return elem;
        }
        fail(place.pos, "E_RUNTIME", "unsupported reference place");
    }

    Value* resolve_place_cell_sync(const Expr& place, Env& env, bool is_mut) {
        if (place.kind == Expr::Kind::Name) {
            Local* local = env.find(place.text);
            if (!local) fail(place.pos, "E_RUNTIME", "no value for checked binding `" + place.text + "`");
            Value* cell = local->value.ref_cell ? local->value.ref_cell : &local->value;
            const Type& pt = info(place).type.referent();
            if (is_mut && pt.kind == Kind::Array && !is_owned(pt)) detach_copy_array(*cell, pt.length);
            return cell;
        }
        if (place.kind == Expr::Kind::Unary && place.text == "*") {
            const Value inner = eval_sync(place.args[0], env);
            if (!inner.ref_cell) fail(place.pos, "E_RUNTIME", "cannot resolve non-cell dereference place");
            const Type& pt = info(place).type.referent();
            if (is_mut && pt.kind == Kind::Array && !is_owned(pt)) detach_copy_array(*inner.ref_cell, pt.length);
            return inner.ref_cell;
        }
        if (place.kind == Expr::Kind::Field) {
            const Value receiver = borrow_sync(place.args[0], env);
            Value* cell = &receiver.object->slots.at(info(place).field_index);
            const Type& ft = info(place).type.referent();
            if (is_mut && ft.kind == Kind::Array && !is_owned(ft)) detach_copy_array(*cell, ft.length);
            return cell;
        }
        if (place.kind == Expr::Kind::Index) {
            const Type& seq_ty = info(place.args[0]).type.referent();
            if (seq_ty.kind == Kind::Slice) {
                Value seq_val = borrow_sync(place.args[0], env);
                if (seq_val.ref_cell) seq_val = *seq_val.ref_cell;
                const std::int32_t idx = eval_sync(place.args[1], env).integer;
                const auto& sl = *seq_val.slice;
                if (idx < 0 || idx >= sl.length) fail(place.pos, "E_RUNTIME", "slice index out of bounds");
                const std::size_t pos_idx = static_cast<std::size_t>(sl.offset) + static_cast<std::size_t>(idx);
                if (sl.object) {
                    sl.object->retain_gap.finish(sl.object->slots);
                    return &sl.object->slots.at(pos_idx);
                }
                const std::size_t phys = sl.items->size() == 1 ? 0 : pos_idx;
                return &sl.items->at(phys);
            }
            if (seq_ty.kind == Kind::Struct) {
                Value seq_val = borrow_sync(place.args[0], env);
                if (seq_val.ref_cell) seq_val = *seq_val.ref_cell;
                const std::int32_t idx = eval_sync(place.args[1], env).integer;
                seq_val.object->retain_gap.finish(seq_val.object->slots);
                if (idx < 0 || static_cast<std::size_t>(idx) >= seq_val.object->slots.size())
                    fail(place.pos, "E_RUNTIME", std::string(vector_index_error));
                return &seq_val.object->slots.at(static_cast<std::size_t>(idx));
            }
            Value* arr_cell = resolve_place_cell_sync(place.args[0], env, is_mut);
            const std::int32_t idx = eval_sync(place.args[1], env).integer;
            if (idx < 0 || idx >= seq_ty.length) fail(place.pos, "E_RUNTIME", "array index out of bounds");
            if (arr_cell->object) return &arr_cell->object->slots.at(static_cast<std::size_t>(idx));
            if (is_mut) detach_copy_array(*arr_cell, seq_ty.length);
            const std::size_t phys = arr_cell->items->size() == 1 ? 0 : static_cast<std::size_t>(idx);
            Value* elem = &arr_cell->items->at(phys);
            const Type& et = info(place).type.referent();
            if (is_mut && et.kind == Kind::Array && !is_owned(et)) detach_copy_array(*elem, et.length);
            return elem;
        }
        fail(place.pos, "E_RUNTIME", "unsupported reference place");
    }

    // 소유권을 가져가지 않고 수신자를 평가한다. 바인딩, 필드,
    // 원소는 제자리에서 대여하고, 다른 표현식은 임시값을 낸다.
    coop::Routine<Value> borrow(const Expr& e, Env& env) {
        const ExprInfo& meta = info(e);
        if (meta.variant || meta.constant || meta.explicit_nonfinite) co_return co_await eval(e, env);
        switch (e.kind) {
        case Expr::Kind::Name:
            if (meta.type.kind == Kind::FnPtr && meta.callee) {
                Value fnv;
                fnv.fn_ptr = meta.callee;
                co_return fnv;
            }
            if (const Local* local = env.find(e.text)) {
                Value copy = local->value;
                co_return copy;
            }
            fail(e.pos, "E_RUNTIME", "no value for checked binding `" + e.text + "`");
        case Expr::Kind::Unary:
            if (e.text == "*" && info(e.args[0]).type.kind == Kind::Ref) {
                const Value inner = co_await eval(e.args[0], env);
                if (inner.ref_cell) co_return *inner.ref_cell;
                co_return inner;
            }
            co_return co_await eval(e, env);
        case Expr::Kind::Field: {
            const Value receiver = co_await borrow(e.args[0], env);
            Value slot = receiver.object->slots.at(meta.field_index);
            co_return slot;
        }
        case Expr::Kind::Index: {
            co_return co_await eval_index(e, env);
        }
        default: {
            co_return co_await eval(e, env);
        }
        }
    }

    [[noreturn]] void return_value(Value value, bool borrowed = false) {
        if (!borrowed && value.object) returns_.back() = Owned{value.object, claim(*value.object)};
        throw FunctionReturn{std::move(value)};
    }

    coop::Routine<Value> eval_return(const std::vector<Expr>& values, Env& env) {
        Value value;
        const bool borrowed = !values.empty() && analysis_.exprs.contains(&values.front()) &&
            analysis_.exprs.at(&values.front()).type.is_borrowed_value();
        if (!values.empty()) value = co_await eval(values.front(), env);
        return_value(std::move(value), borrowed);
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
        case Pattern::Kind::Char:
        case Pattern::Kind::Boolean: case Pattern::Kind::Integer:
        case Pattern::Kind::JobPriority: case Pattern::Kind::RoundingMode: {
            std::int64_t tag = subject.integer;
            if (p.kind == Pattern::Kind::Boolean) tag = subject.boolean ? 1 : 0;
            else if (p.kind == Pattern::Kind::Char) tag = static_cast<std::int64_t>(subject.ch);
            else if (p.kind == Pattern::Kind::Integer) {
                const Kind kind = analysis_.patterns.at(&p).scalar_kind;
                if (kind == Kind::Int8) tag = subject.i8;
                else if (kind == Kind::Int16) tag = subject.i16;
            }
            return static_cast<std::int64_t>(p.lo) <= tag && tag <= static_cast<std::int64_t>(p.hi);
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
            drain(project(*p, subject, env, mark, info(st.values.front()).type.is_borrowed_value()));
        } else {
            drain(mark); // 실패 블록에 들어가기 전에 일치하지 않은 값을 해제한다.
            co_await eval(st.values.at(1), env);
            throw std::logic_error("checked let-else failure block returned");
        }
        co_return Value{};
    }

    void notify_ast_panic() {
        if (unwinding_ == 0 && ast_panic_notifier && *ast_panic_notifier) {
            auto notifier = std::move(*ast_panic_notifier);
            *ast_panic_notifier = {};
            notifier();
        }
    }

    template<class Fn>
    auto run_checked_int(Fn&& fn) {
        try {
            return fn();
        } catch (const Diagnostic& d) {
            if (d.code == "E_RUNTIME") notify_ast_panic();
            throw;
        }
    }

    void check_loop_bound(const Expr& e, std::int64_t& iter, std::size_t mark) {
        if (!e.loop_bound) return;
        if (iter >= *e.loop_bound) {
            notify_ast_panic();
            drain(mark);
            throw Diagnostic{e.pos, "E_RUNTIME",
                             "bounded loop exceeded iteration limit " + std::to_string(*e.loop_bound)};
        }
        ++iter;
    }

    coop::Routine<Value> eval_while(const Expr& e, Env& env) {
        const std::size_t mark = owned_.size();
        std::int64_t iter = 0;
        for (;;) {
            try {
                Value subject = co_await eval(e.args.front(), env);
                Env local{&env, {}};
                if (e.kind == Expr::Kind::WhileLet) {
                    const Pattern* p = selected(e.arms.front().patterns, subject);
                    if (!p) { drain(mark); break; }
                    drain(project(*p, subject, local, mark, info(e.args.front()).type.is_borrowed_value()));
                } else {
                    drain(mark);
                    if (!subject.boolean) break;
                }
                check_loop_bound(e, iter, mark);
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
        std::int64_t iter = 0;
        for (;;) {
            bool stop = false;
            try {
                check_loop_bound(e, iter, mark);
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
        const bool is_slice = type.kind == Kind::Slice;
        const bool shared = type.is_borrowed_value();
        Value sequence = co_await eval(iterable, env);
        if (!shared) adopt_at(base, sequence);
        const std::size_t iteration = base + (sequence.object && !shared ? 1 : 0);
        drain(iteration);
        const auto& patterns = e.arms.front().patterns;
        const bool range = type.kind == Kind::Range;
        if (is_slice) {
            if (sequence.slice->object) sequence.slice->object->retain_gap.finish(sequence.slice->object->slots);
        } else if (shared) {
            sequence.object->retain_gap.finish(sequence.object->slots);
        }
        const std::int64_t past = range ? sequence.range.past
            : is_slice ? static_cast<std::int64_t>(sequence.slice->length)
            : shared ? static_cast<std::int64_t>(sequence.object->slots.size())
                     : type.length;
        std::int64_t iter = 0;
        for (std::int64_t i = range ? sequence.range.first : 0; i < past; ++i) {
            check_loop_bound(e, iter, base);
            Value item;
            if (range) {
                item.integer = static_cast<std::int32_t>(i);
            } else if (is_slice) {
                const auto& sl = *sequence.slice;
                const std::size_t idx = static_cast<std::size_t>(sl.offset) + static_cast<std::size_t>(i);
                if (sl.object) item = sl.object->slots.at(idx);
                else item = sl.items->at(sl.items->size() == 1 ? 0 : idx);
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
            drain(project(*pattern, item, local, iteration, shared || is_slice));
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
        const bool shared = info(e.args.front()).type.is_borrowed_value();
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
        if (meta.type.kind == Kind::FnPtr && meta.callee &&
            (e.kind == Expr::Kind::Name || e.kind == Expr::Kind::Closure)) {
            Value v;
            v.fn_ptr = meta.callee;
            co_return v;
        }
        if (meta.variant) co_return co_await construct(e, meta, env);
        if (meta.unit_result_argument) co_return co_await eval(e.args.front(), env);
        if (meta.i8_literal) {
            Value v;
            v.i8 = *meta.i8_literal;
            co_return v;
        }
        if (meta.i16_literal) {
            Value v;
            v.i16 = *meta.i16_literal;
            co_return v;
        }
        if (meta.i64_literal) {
            Value v;
            v.i64 = *meta.i64_literal;
            co_return v;
        }
        if (meta.char_literal) {
            Value v;
            v.ch = *meta.char_literal;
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
        case Expr::Kind::Char: {
            Value v;
            v.ch = e.char_value;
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
                if (value.object && !info(e.args.front()).type.is_borrowed_value())
                    break_owner_ = Owned{value.object, claim(*value.object)};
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
            if (!meta.type.is_borrowed_value()) adopt(v); // 소유 값만 바인딩에서 이동해 나간다.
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
            if (meta.callee || meta.indirect_call) co_return co_await eval_call(e, meta, env);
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
            if (e.text == "&" || e.text == "&mut") {
                if (meta.type.kind == Kind::Slice || meta.slice_source != ExprInfo::SliceSource::None)
                    co_return co_await eval_slice_borrow(e, meta, env);
                if (meta.type.is_str_ref() || meta.type.kind == Kind::Text) co_return co_await eval(e.args.front(), env);
                if (meta.type.is_cell_ref()) {
                    Value reference;
                    auto& owner = env.find(e.args.front().text)->value;
                    reference.cell_box = owner.cell_box ? owner.cell_box : owner.object;
                    co_return reference;
                }
                const Expr& operand = e.args.front();
                if (uses_borrowed_struct_interp(meta.type)) {
                    if (operand.kind == Expr::Kind::Unary && operand.text == "*")
                        co_return co_await eval(operand.args.front(), env);
                    co_return co_await borrow(operand, env);
                }
                if (operand.kind == Expr::Kind::Unary && operand.text == "*") {
                    co_return co_await eval(operand.args.front(), env);
                }
                Value reference;
                reference.ref_cell = co_await resolve_place_cell(operand, env, e.text == "&mut");
                co_return reference;
            }
            Value v = co_await eval(e.args[0], env);
            if (e.text == "*") {
                if (info(e.args[0]).type.kind == Kind::Ref) {
                    co_return read_through_ref(v, meta.type);
                }
                co_return v;
            }
            if (e.text == "!") {
                v.boolean = !v.boolean;
            } else if (e.text == "~") {
                if (meta.type.kind == Kind::Int8) {
                    v.i8 = static_cast<std::int8_t>(~v.i8);
                } else if (meta.type.kind == Kind::Int16) {
                    v.i16 = static_cast<std::int16_t>(~v.i16);
                } else if (meta.type.kind == Kind::Int32) {
                    v.integer = ~v.integer;
                } else if (meta.type.kind == Kind::Int64) {
                    v.i64 = ~v.i64;
                } else if (meta.type.kind == Kind::UInt8) {
                    v.u8 = static_cast<std::uint8_t>(~v.u8);
                } else if (meta.type.kind == Kind::UInt16) {
                    v.u16 = static_cast<std::uint16_t>(~v.u16);
                } else if (meta.type.kind == Kind::UInt32) {
                    v.u32 = ~v.u32;
                } else {
                    v.u64 = ~v.u64;
                }
            } else if (e.text == "-") {
                if (meta.type.kind == Kind::Int8) {
                    v.i8 = run_checked_int([&] { return eval_i8('-', 0, v.i8, e.pos); });
                } else if (meta.type.kind == Kind::Int16) {
                    v.i16 = run_checked_int([&] { return eval_i16('-', 0, v.i16, e.pos); });
                } else if (meta.type.kind == Kind::Int32) {
                    v.integer = run_checked_int([&] { return eval_i32('-', 0, v.integer, e.pos); });
                } else if (meta.type.kind == Kind::Int64) {
                    v.i64 = run_checked_int([&] { return eval_i64('-', 0, v.i64, e.pos); });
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
            if (target.kind == Expr::Kind::Unary && target.text == "*") {
                const Value ref_val = co_await eval(target.args.front(), env);
                Value next;
                if (e.text == "=") {
                    next = co_await eval(e.args[1], env);
                } else {
                    const Value lhs_val = read_through_ref(ref_val, info(target).type);
                    const Value rhs_val = co_await eval(e.args[1], env);
                    next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                               info(target).type.kind, lhs_val, rhs_val);
                }
                write_through_ref(ref_val, std::move(next));
                co_return Value{};
            }
            if (target.kind == Expr::Kind::Index) {
                const Expr* root_expr = nullptr;
                const auto steps = index_assign_steps(target, root_expr);
                if (root_expr->kind == Expr::Kind::Unary && root_expr->text == "*" &&
                    info(root_expr->args.front()).type.kind == Kind::Ref &&
                    !uses_borrowed_struct_interp(info(root_expr->args.front()).type)) {
                    Value* cell = co_await resolve_place_cell(target, env, true);
                    Value next;
                    if (e.text == "=") {
                        next = co_await eval(e.args[1], env);
                    } else {
                        const Value rhs_val = co_await eval(e.args[1], env);
                        next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                                   info(target).type.kind, *cell, rhs_val);
                    }
                    Value ref_wrap;
                    ref_wrap.ref_cell = cell;
                    write_through_ref(ref_wrap, std::move(next));
                    co_return Value{};
                }
                std::vector<Value> containers(steps.size());
                std::vector<std::int32_t> indices(steps.size(), 0);
                if (root_expr->kind == Expr::Kind::Unary && root_expr->text == "*") {
                    containers[0] = co_await eval(root_expr->args.front(), env);
                } else {
                    const Local* root_local = root_expr->kind == Expr::Kind::Name ? env.find(root_expr->text) : nullptr;
                    if (!root_local) fail(root_expr->pos, "E_RUNTIME", "no value for checked binding `" + root_expr->text + "`");
                    containers[0] = root_local->value;
                }
                for (std::size_t k = 0; k + 1 < steps.size(); ++k) {
                    const Expr& step = *steps[k];
                    if (step.kind == Expr::Kind::Field) {
                        containers[k + 1] = containers[k].object->slots.at(info(step).field_index);
                    } else {
                        const Value idx_val = co_await eval(step.args[1], env);
                        indices[k] = idx_val.integer;
                        containers[k + 1] = read_indexed_element(step, containers[k], indices[k]);
                    }
                }
                const std::size_t leaf = steps.size() - 1;
                indices[leaf] = (co_await eval(target.args[1], env)).integer;
                Value next;
                if (e.text == "=") {
                    next = co_await eval(e.args[1], env);
                } else {
                    const Value lhs_val = read_indexed_element(target, containers[leaf], indices[leaf]);
                    const Value rhs_val = co_await eval(e.args[1], env);
                    next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                               info(target).type.kind, lhs_val, rhs_val);
                }
                writeback_indexed_assign(env, *root_expr, steps, containers, indices, std::move(next));
                co_return Value{};
            }
            if (target.kind == Expr::Kind::Field) {
                const Value receiver = co_await borrow(target.args.front(), env);
                auto& parent = *receiver.object;
                const std::size_t field_idx = info(target).field_index;
                Value next;
                if (e.text == "=") {
                    next = co_await eval(e.args[1], env);
                } else {
                    const Value lhs_val = parent.slots.at(field_idx);
                    const Value rhs_val = co_await eval(e.args[1], env);
                    next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                               info(target).type.kind, lhs_val, rhs_val);
                }
                if (next.object) next.object->owner = parent.children;
                const Value old = std::exchange(parent.slots.at(field_idx), std::move(next));
                if (old.object) release(Owned{old.object, parent.children});
                co_return Value{};
            }
            Value next;
            if (e.text == "=") next = co_await eval(e.args[1], env);
            else next = co_await eval_binary(e, env, e.text.substr(0, e.text.size() - 1), info(target).type.kind);
            Local& local = *env.find(target.text);
            if (next.object && !info(target).type.is_borrowed_value()) {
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
                v.integer = run_checked_int([&] { return eval_i32_scale(v.integer, meta.i32_scale, e.pos); });
                co_return v;
            }
            if (meta.type.kind == Kind::Int64) {
                v.i64 = run_checked_int([&] { return eval_i64_scale(to_i64(v, source), meta.i64_scale, e.pos); });
                co_return v;
            }
            if (is_unsigned_integer(source)) {
                const auto value = unsigned_value(v, source);
                if (is_unsigned_integer(meta.type.kind)) co_return make_unsigned(value, meta.type.kind);
                if (meta.type.kind == Kind::Int16) v.i16 = static_cast<std::int16_t>(value);
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(value);
                if (meta.type.kind == Kind::Char) v.ch = static_cast<std::uint32_t>(value);
                if (meta.type.kind == Kind::Number) v.number = static_cast<double>(value);
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(value);
                co_return v;
            }
            if (source == Kind::Char) {
                if (meta.type.kind == Kind::UInt32) v.u32 = v.ch;
                if (meta.type.kind == Kind::UInt64 || meta.type.kind == Kind::USize) v.u64 = v.ch;
                co_return v;
            }
            if (source == Kind::Int8) {
                if (meta.type.kind == Kind::Int16) v.i16 = static_cast<std::int16_t>(v.i8);
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(v.i8);
                if (meta.type.kind == Kind::Number) v.number = static_cast<double>(v.i8);
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(v.i8);
                co_return v;
            }
            if (source == Kind::Int16) {
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(v.i16);
                if (meta.type.kind == Kind::Number) v.number = static_cast<double>(v.i16);
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(v.i16);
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
            v.items = std::make_shared<std::vector<Value>>(std::move(elements));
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
        for (Value& arg : args) {
            if (arg.object) claim(*arg.object);
        }
        auto child = task(analysis_, in_, out_, audit_, scheduler_, *checked.callee, std::move(args), call.pos,
                          mask_output_, channels_);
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

    Value read_slice_element(const Expr& e, const Value::SliceData& slice, std::int32_t index) {
        if (index < 0 || index >= slice.length) {
            fail(e.pos, "E_RUNTIME", "slice index out of bounds");
        }
        const std::size_t idx = static_cast<std::size_t>(slice.offset) + static_cast<std::size_t>(index);
        if (slice.object) {
            slice.object->retain_gap.finish(slice.object->slots);
            return slice.object->slots.at(idx);
        }
        return slice.items->at(slice.items->size() == 1 ? 0 : idx);
    }

    Value read_indexed_element(const Expr& e, const Value& receiver, std::int32_t index) {
        const Type& sequence = info(e.args[0]).type.referent();
        if (sequence.kind == Kind::Slice) {
            return read_slice_element(e, *receiver.slice, index);
        }
        if (sequence.kind == Kind::Struct) {
            // Vec: retain이 남긴 빈 구간을 먼저 정리하고, 원소를 옮기지 않고 빌린다.
            auto& entries = receiver.object->slots;
            receiver.object->retain_gap.finish(entries);
            if (index < 0 || static_cast<std::size_t>(index) >= entries.size())
                fail(e.pos, "E_RUNTIME", std::string(vector_index_error));
            return entries[static_cast<std::size_t>(index)];
        }
        const std::int32_t length = sequence.length;
        if (index < 0 || index >= length) {
            fail(e.pos, "E_RUNTIME", "array index out of bounds");
        }
        if (receiver.object) {
            return receiver.object->slots.at(static_cast<std::size_t>(index));
        }
        const std::vector<Value>& items = *receiver.items;
        const std::size_t slot = items.size() == 1 ? 0 : static_cast<std::size_t>(index);
        return items.at(slot);
    }

    static std::vector<const Expr*> index_assign_steps(const Expr& target, const Expr*& root_out) {
        std::vector<const Expr*> steps;
        const Expr* cur = &target;
        while (cur->kind == Expr::Kind::Field || cur->kind == Expr::Kind::Index) {
            steps.push_back(cur);
            cur = &cur->args.front();
        }
        std::reverse(steps.begin(), steps.end());
        root_out = cur;
        return steps;
    }

    void writeback_indexed_assign(Env& env, const Expr& root_expr, const std::vector<const Expr*>& steps,
                                  std::vector<Value>& containers, const std::vector<std::int32_t>& indices,
                                  Value written) {
        for (std::size_t k = steps.size(); k-- > 0; ) {
            const Expr& step = *steps[k];
            if (step.kind == Expr::Kind::Field) {
                auto& parent = *containers[k].object;
                if (written.object) written.object->owner = parent.children;
                const Value old = std::exchange(parent.slots.at(info(step).field_index), std::move(written));
                if (old.object) release(Owned{old.object, parent.children});
                return;
            }
            const std::int32_t idx = indices[k];
            const Type& seq_type = info(step.args.front()).type.referent();
            if (seq_type.kind == Kind::Slice) {
                const auto& sl = *containers[k].slice;
                if (idx < 0 || idx >= sl.length) {
                    fail(step.pos, "E_RUNTIME", "slice index out of bounds");
                }
                const std::size_t pos_idx = static_cast<std::size_t>(sl.offset) + static_cast<std::size_t>(idx);
                if (sl.object) {
                    auto& parent = *sl.object;
                    parent.retain_gap.finish(parent.slots);
                    if (written.object) written.object->owner = parent.children;
                    const Value old = std::exchange(parent.slots.at(pos_idx), std::move(written));
                    if (old.object) release(Owned{old.object, parent.children});
                    return;
                }
                sl.items->at(pos_idx) = std::move(written);
                return;
            }
            if (seq_type.kind == Kind::Struct) {
                auto& parent = *containers[k].object;
                parent.retain_gap.finish(parent.slots);
                if (idx < 0 || static_cast<std::size_t>(idx) >= parent.slots.size())
                    fail(step.pos, "E_RUNTIME", std::string(vector_index_error));
                if (written.object) written.object->owner = parent.children;
                const Value old = std::exchange(parent.slots[static_cast<std::size_t>(idx)], std::move(written));
                if (old.object) release(Owned{old.object, parent.children});
                return;
            }
            if (idx < 0 || idx >= seq_type.length) {
                fail(step.pos, "E_RUNTIME", "array index out of bounds");
            }
            if (containers[k].object) {
                auto& parent = *containers[k].object;
                if (written.object) written.object->owner = parent.children;
                const Value old = std::exchange(parent.slots.at(static_cast<std::size_t>(idx)), std::move(written));
                if (old.object) release(Owned{old.object, parent.children});
                return;
            }
            const auto length = static_cast<std::size_t>(seq_type.length);
            auto& source = containers[k].items;
            if (k == 0) {
                auto& root = env.find(root_expr.text)->value.items;
                // 루트 슬롯과 이번 대입의 임시 복사본만 참조할 때만 제자리에서 쓴다.
                if (root == source && source.use_count() == 2 && source->size() == length) {
                    source->at(static_cast<std::size_t>(idx)) = std::move(written);
                    return;
                }
            }
            Value updated;
            updated.items = source->size() == 1
                ? std::make_shared<std::vector<Value>>(length, source->front())
                : std::make_shared<std::vector<Value>>(*source);
            updated.items->at(static_cast<std::size_t>(idx)) = std::move(written);
            if (k == 0) {
                env.find(root_expr.text)->value = std::move(updated);
                return;
            }
            written = std::move(updated);
        }
    }

    coop::Routine<Value> eval_index(const Expr& e, Env& env) {
        Value receiver = co_await borrow(e.args[0], env);
        if (receiver.ref_cell) receiver = *receiver.ref_cell;
        const Value index = co_await eval(e.args[1], env);
        co_return read_indexed_element(e, receiver, index.integer);
    }

    coop::Routine<Value> eval_slice_borrow(const Expr& e, const ExprInfo&, Env& env) {
        const Expr& operand = e.args.front();
        const bool has_range = operand.kind == Expr::Kind::Index && operand.args.size() == 2 &&
                               operand.args[1].kind == Expr::Kind::Range;
        const Expr& base = has_range ? operand.args[0] : operand;
        const bool is_mut = e.text == "&mut";
        const Type& base_type = info(base).type.referent();
        Value base_val;
        if (is_mut && base_type.kind == Kind::Array && !is_owned(base_type)) {
            const Expr* root_expr = nullptr;
            const auto steps = index_assign_steps(base, root_expr);
            const std::size_t len = static_cast<std::size_t>(base_type.length);
            if (root_expr->kind == Expr::Kind::Unary && root_expr->text == "*") {
                Value* cell = co_await resolve_place_cell(base, env, true);
                base_val = *cell;
            } else if (steps.empty()) {
                Local* local = env.find(root_expr->text);
                Value& target_v = local->value.ref_cell ? *local->value.ref_cell : local->value;
                detach_copy_array(target_v, base_type.length);
                base_val = target_v;
            } else {
                std::vector<Value> containers(steps.size() + 1);
                std::vector<std::int32_t> indices(steps.size(), 0);
                containers[0] = co_await borrow(*root_expr, env);
                for (std::size_t k = 0; k < steps.size(); ++k) {
                    const Expr& step = *steps[k];
                    if (step.kind == Expr::Kind::Field) {
                        containers[k + 1] = containers[k].object->slots.at(info(step).field_index);
                    } else {
                        const Value idx_val = co_await eval(step.args[1], env);
                        indices[k] = idx_val.integer;
                        containers[k + 1] = read_indexed_element(step, containers[k], indices[k]);
                    }
                }
                const Value& leaf = containers.back();
                Value updated;
                updated.items = leaf.items->size() == 1
                    ? std::make_shared<std::vector<Value>>(len, leaf.items->front())
                    : std::make_shared<std::vector<Value>>(*leaf.items);
                Value holder = updated;
                writeback_indexed_assign(env, *root_expr, steps, containers, indices, std::move(holder));
                base_val = std::move(updated);
            }
        } else {
            base_val = co_await borrow(base, env);
            if (base_val.ref_cell) base_val = *base_val.ref_cell;
        }
        std::shared_ptr<std::vector<Value>> items;
        std::shared_ptr<Object> object;
        std::int32_t base_offset = 0;
        std::int32_t base_len = 0;
        if (base_type.kind == Kind::Array) {
            base_len = base_type.length;
            object = base_val.object;
            items = base_val.items;
        } else if (base_type.kind == Kind::Struct && base_type.structure && base_type.structure->is_vector()) {
            object = base_val.object;
            object->retain_gap.finish(object->slots);
            base_len = static_cast<std::int32_t>(object->slots.size());
        } else {
            const auto& parent = *base_val.slice;
            items = parent.items;
            object = parent.object;
            if (object) object->retain_gap.finish(object->slots);
            base_offset = parent.offset;
            base_len = parent.length;
        }
        std::int32_t lo = 0;
        std::int32_t hi = base_len;
        bool inclusive = false;
        if (has_range) {
            const Expr& range = operand.args[1];
            inclusive = is_inclusive_range(range.text);
            std::size_t arg_idx = 0;
            if (!range.range_open_start) {
                lo = (co_await eval(range.args[arg_idx++], env)).integer;
            }
            if (!range.range_open_end) {
                hi = (co_await eval(range.args[arg_idx++], env)).integer;
            }
        }
        const bool ok = inclusive ? (lo >= 0 && hi >= lo && hi < base_len)
                                  : (lo >= 0 && hi >= lo && hi <= base_len);
        if (!ok) fail(e.pos, "E_RUNTIME", "slice range out of bounds");
        const std::int32_t new_len = inclusive ? ((hi - lo) + 1) : (hi - lo);
        Value out;
        out.slice = std::make_shared<Value::SliceData>(
            Value::SliceData{std::move(items), std::move(object), base_offset + lo, new_len});
        co_return out;
    }

    coop::Routine<Value> eval_call(const Expr& e, const ExprInfo& meta, Env& env) {
        switch (meta.builtin) {
        case Builtin::BoxNew:
        case Builtin::PtrFromRef:
        case Builtin::PtrFromMut:
        case Builtin::PtrNull:
        case Builtin::PtrNullMut:
        case Builtin::SliceFromRawParts:
        case Builtin::SliceFromRawPartsMut:
        case Builtin::SecretNew:
        case Builtin::PatientIdNew:
        case Builtin::PatientIdFromPhi:
        case Builtin::PhiAggregateCount:
        case Builtin::PhiAggregateSumI32:
            fail(e.pos, "E_AST", "unsupported post-freeze builtin in frozen AST interpreter");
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
        case Builtin::MutexNew: {
            Value payload = co_await eval(e.args.front(), env);
            if (payload.object) claim(*payload.object);
            auto state = std::make_shared<salus::MutexState<Value>>();
            state->payload = std::move(payload);
            Value handle = own(meta.type.structure, {});
            handle.object->sync_resource = std::make_unique<InterpMutexObjResource>(std::move(state));
            co_return handle;
        }
        case Builtin::RwLockNew: {
            Value payload = co_await eval(e.args.front(), env);
            if (payload.object) claim(*payload.object);
            auto state = std::make_shared<salus::RwLockState<Value>>();
            state->payload = std::move(payload);
            Value handle = own(meta.type.structure, {});
            handle.object->sync_resource = std::make_unique<InterpRwLockObjResource>(std::move(state));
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
            const auto& range = *result_success_type(*meta.type.structure).structure->bounded_range();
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
            co_return eval_bounded_range_from_str(meta, input.text);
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
            std::array<Value, 4> kept_values{};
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
                if (info(arg).type.is_text()) {
                    if (!has_text) { text = value.text; has_text = true; }
                    else extra = value.text;
                }
                if (i < kept_values.size()) kept_values[i] = std::move(value);
            }
            if (live_io::may_block(meta.live_op)) out_.flush();
            try {
                const bool use_coop = live_io::is_async_socket_op(meta.live_op) &&
                                      sync_eval_depth_ == 0 && coop::detail::sync_depth() == 0 && scheduler_.in_task();
                auto result = use_coop
                    ? co_await scheduler_.live_io_call(meta.live_op, scalars, resources, text, extra)
                    : live_io::call(meta.live_op, scalars, resources, text, extra);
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
            const std::string recorded = mask_output_ ? std::string("<masked>") : label.text;
            std::string sink_err;
            if (!salus::write_structured_audit_sink("trace_audit", recorded, &sink_err)) {
                fail(e.pos, "E_RUNTIME", sink_err);
            }
            out_.flush(); // 앞선 출력이 먼저 온다.
            audit_ << audit_line(recorded);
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
            for (const Expr& a : child_expr.args) {
                Value val = co_await eval(a, env);
                if (val.object) claim(*val.object);
                child_args.push_back(std::move(val));
            }
            struct ChildArgsGuard {
                Interpreter& self;
                std::vector<Value>& args;
                ~ChildArgsGuard() {
                    for (Value& a : args) {
                        if (a.object) self.release(Owned{a.object, a.object->owner});
                    }
                }
            } child_guard{*this, child_args};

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
                    std::vector<Value> attempt_args;
                    attempt_args.reserve(child_args.size());
                    for (const Value& a : child_args) {
                        if (a.object && a.object->arc) {
                            Value copy;
                            auto obj = std::make_shared<Object>();
                            obj->structure = a.object->structure;
                            obj->children = a.object->children;
                            obj->arc = a.object->arc;
                            obj->arc->retain();
                            copy.object = std::move(obj);
                            attempt_args.push_back(std::move(copy));
                        } else {
                            attempt_args.push_back(a);
                        }
                    }
                    (void)co_await call(*child_fn, std::move(attempt_args), child_expr.pos);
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
            if (channels_) channels_->push_back(v.channel);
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
        case Builtin::CellNew: {
            Value initial = co_await eval(e.args.front(), env);
            co_return own(nullptr, {std::move(initial)});
        }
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
        case Builtin::TextByteAt: {
            const Value value = co_await eval(e.args[0], env);
            const Value idx = co_await eval(e.args[1], env);
            Value v;
            v.integer = text_byte_at(value.text, idx.integer);
            co_return v;
        }
        case Builtin::TextSlice: {
            const Value value = co_await eval(e.args[0], env);
            const Value start = co_await eval(e.args[1], env);
            const Value end = co_await eval(e.args[2], env);
            Value v;
            v.text = text_slice(value.text, start.integer, end.integer);
            co_return v;
        }
        case Builtin::TextIndexOf: {
            const Value value = co_await eval(e.args[0], env);
            const Value needle = co_await eval(e.args[1], env);
            Value v;
            v.integer = text_index_of(value.text, needle.text);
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
        if (!meta.extern_callee.empty()) {
            std::vector<Value> eval_args;
            eval_args.reserve(e.args.size());
            for (const Expr& arg : e.args) {
                const Type& arg_type = info(arg).type;
                if (arg_type.is_borrowed_value()) {
                    eval_args.push_back(co_await borrow(arg, env));
                } else {
                    eval_args.push_back(co_await eval(arg, env));
                }
            }
            const auto to_crypto_kind = [](Kind k, salus::native::CryptoArgKind& out) {
                switch (k) {
                case Kind::Text:
                    out = salus::native::CryptoArgKind::Text;
                    return true;
                case Kind::Int64:
                    out = salus::native::CryptoArgKind::I64;
                    return true;
                case Kind::Int32:
                    out = salus::native::CryptoArgKind::I32;
                    return true;
                default:
                    return false;
                }
            };
            salus::native::CryptoArgKind res_kind = salus::native::CryptoArgKind::Text;
            if (to_crypto_kind(meta.type.referent().kind, res_kind)) {
                std::vector<salus::native::BuiltinCryptoArg> crypto_args(eval_args.size());
                bool args_ok = true;
                for (std::size_t i = 0; i < eval_args.size(); ++i) {
                    salus::native::CryptoArgKind ak = salus::native::CryptoArgKind::Text;
                    if (!to_crypto_kind(info(e.args[i]).type.referent().kind, ak)) {
                        args_ok = false;
                        break;
                    }
                    crypto_args[i].kind = ak;
                    if (ak == salus::native::CryptoArgKind::Text) {
                        crypto_args[i].text = &eval_args[i].text;
                    } else if (ak == salus::native::CryptoArgKind::I64) {
                        crypto_args[i].i64 = eval_args[i].i64;
                    } else {
                        crypto_args[i].i32 = eval_args[i].integer;
                    }
                }
                salus::native::BuiltinCryptoResult crypto_res;
                if (args_ok && salus::native::try_call_builtin_crypto_extern(
                                   meta.extern_callee, res_kind, crypto_args.data(), crypto_args.size(), crypto_res)) {
                    Value out;
                    if (crypto_res.is_i32) {
                        out.integer = crypto_res.i32;
                    } else {
                        out.text = std::move(crypto_res.text);
                    }
                    co_return out;
                }
            }
            fail(e.pos, "E_RUNTIME",
                 "extern \"C\" call `" + meta.extern_callee +
                 "` requires native compilation (salus build); AST/MIR interpreters do not execute C FFI");
        }
        if (meta.indirect_call) {
            Value fn_val;
            std::size_t arg_offset = 0;
            if (e.indirect_call) {
                fn_val = co_await eval(e.args.at(0), env);
                arg_offset = 1;
            } else if (meta.ref_field_call) {
                const Value recv = co_await borrow(e.args.at(0), env);
                fn_val = recv.object->slots.at(meta.field_index);
                arg_offset = 1;
            } else {
                const Local* local = env.find(e.text);
                if (!local) fail(e.pos, "E_RUNTIME", "missing local function pointer `" + e.text + "`");
                fn_val = local->value;
            }
            if (!fn_val.fn_ptr) fail(e.pos, "E_RUNTIME", "missing function pointer target in indirect call");
            const Function& callee = *fn_val.fn_ptr;
            const auto& parameters = analysis_.signatures.at(&callee).params;
            if (e.args.size() - arg_offset != parameters.size())
                fail(e.pos, "E_RUNTIME", "indirect call arity mismatch");
            std::vector<Value> args;
            args.reserve(parameters.size());
            for (std::size_t k = 0; k < parameters.size(); ++k) {
                const Expr& arg = e.args[arg_offset + k];
                args.push_back(parameters[k].is_borrowed_value()
                    ? co_await borrow(arg, env)
                    : co_await eval(arg, env));
            }
            if (sync_eval_depth_ < sync_expression_limit && is_sync_fn(callee))
                co_return call_sync(callee, std::move(args), e.pos);
            co_return co_await call(callee, std::move(args), e.pos);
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
            if ((i == 0 && meta.callee->borrowed_receiver()) || (type.is_ref() && type.referent().kind == Kind::Closure) ||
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
        if (consume && environment) take_field(*environment);
        const auto& signature = analysis_.signatures.at(meta.callee);
        for (std::size_t i = 0; i < hidden; ++i) {
            auto& captured = captures->slots[i];
            const Type& parameter = signature.params[i];
            if (parameter.is_cell_ref()) {
                Value reference;
                reference.cell_box = captured.object;
                args[i] = std::move(reference);
            } else {
                args[i] = consume && !parameter.is_borrowed_value() ? take_field(captured) : captured;
            }
        }
        if (meta.discarded_async_call) co_return Value{};
        if (sync_eval_depth_ < sync_expression_limit && is_sync_fn(*meta.callee))
            co_return call_sync(*meta.callee, std::move(args), e.pos);
        co_return co_await call(*meta.callee, std::move(args), e.pos);
    }

    coop::Routine<Value> clone_runtime_value(Value src, const Type& raw_type, Position pos) {
        const Type& type = raw_type.referent();
        if (type.kind == Kind::Phi) {
            if (!type.element) co_return src;
            co_return co_await clone_runtime_value(std::move(src), *type.element, pos);
        }
        if (type.kind == Kind::PatientId || !is_owned(type) || (type.kind == Kind::Text && type.owned_text)) {
            co_return src;
        }
        if (is_arc(type)) {
            std::vector<Value> empty;
            Value clone = own(type.structure, std::move(empty));
            clone.object->children = src.object->children;
            clone.object->arc = src.object->arc;
            clone.object->arc->retain();
            co_return clone;
        }
        if (type.kind == Kind::Struct && type.structure && type.structure->is_vector()) {
            src.object->retain_gap.finish(src.object->slots);
            const std::size_t count = src.object->slots.size();
            std::vector<Value> cloned_slots;
            cloned_slots.reserve(count);
            const Type elem_type = *type.structure->vector_element();
            for (std::size_t i = 0; i < count; ++i) {
                Value elem = src.object->slots[i];
                Value cloned_elem = co_await clone_runtime_value(std::move(elem), elem_type, pos);
                cloned_slots.push_back(std::move(cloned_elem));
            }
            co_return own(type.structure, std::move(cloned_slots));
        }
        if (is_option(type)) {
            const auto tag = src.object->slots.front().integer;
            if (tag != 0) {
                Value none_tag;
                none_tag.integer = 1;
                std::vector<Value> slots;
                slots.push_back(none_tag);
                co_return own(type.structure, std::move(slots));
            }
            Value some_tag;
            some_tag.integer = 0;
            const Type payload_type = type.structure->variants.front().fields.front();
            Value payload = src.object->slots.at(1);
            Value cloned_payload = co_await clone_runtime_value(std::move(payload), payload_type, pos);
            std::vector<Value> slots;
            slots.push_back(some_tag);
            slots.push_back(std::move(cloned_payload));
            co_return own(type.structure, std::move(slots));
        }
        const Function* clone_fn = nullptr;
        if (type.kind == Kind::Struct && type.structure) {
            const auto it = analysis_.element_clone_methods.find(type.structure);
            if (it != analysis_.element_clone_methods.end()) {
                clone_fn = it->second;
            }
        }
        if (clone_fn) {
            std::vector<Value> args;
            args.push_back(std::move(src));
            Value cloned = co_await call(*clone_fn, std::move(args), pos);
            co_return cloned;
        }
        fail(pos, "E_RUNTIME", "cannot clone value at runtime");
    }

    coop::Routine<Value> eval_method(const Expr& e, const ExprInfo& meta, Env& env) {
        if (meta.method == Method::Spawn || meta.method == Method::SpawnJob) {
            // 여기서 자식 호출을 평가하기 전에 가로챈다.
            co_return co_await eval_spawn(e, env);
        }
        const bool consume_receiver = meta.method == Method::PhiReveal || meta.method == Method::PhiMap ||
            meta.method == Method::CellIntoInner || meta.method == Method::MutexIntoInner ||
            meta.method == Method::RwLockIntoInner;
        Value receiver = consume_receiver ? co_await eval(e.args[0], env)
                                          : co_await borrow(e.args[0], env);
        if (meta.arc_receiver &&
            (meta.method == Method::MutexLock || meta.method == Method::MutexTryLock ||
             meta.method == Method::MutexIsPoisoned || meta.method == Method::MutexClearPoison ||
             meta.method == Method::RwLockRead || meta.method == Method::RwLockTryRead ||
             meta.method == Method::RwLockWrite || meta.method == Method::RwLockTryWrite ||
             meta.method == Method::RwLockIsPoisoned || meta.method == Method::RwLockClearPoison)) {
            while (receiver.object && receiver.object->arc) {
                receiver = receiver.object->arc->box->slots.front();
            }
        }
        if (meta.method == Method::VecClone || meta.method == Method::OptionClone ||
            meta.method == Method::PhiClone) {
            const Type recv_type = info(e.args[0]).type;
            Value cloned = co_await clone_runtime_value(std::move(receiver), recv_type, e.pos);
            co_return cloned;
        }
        if (meta.method == Method::ArcClone) {
            Value clone = own(meta.type.structure, {});
            clone.object->children = receiver.object->children;
            clone.object->arc = receiver.object->arc;
            clone.object->arc->retain();
            co_return clone;
        }
        if (meta.builtin == Builtin::StringFrom) co_return receiver;
        if (meta.method == Method::PhiMap) {
            std::vector<Value> input;
            input.reserve(meta.closure->captures.size() + 1);
            for (const auto& capture : meta.closure->captures) {
                input.push_back(env.find(capture.name)->value);
            }
            input.push_back(receiver);
            co_return co_await call(meta.closure->body, std::move(input), e.pos);
        }
        if (meta.method == Method::OptionIsSome || meta.method == Method::ResultIsOk) {
            Value out;
            out.boolean = receiver.object->slots.front().integer == 0;
            co_return out;
        }
        if (meta.method == Method::OptionIsNone || meta.method == Method::ResultIsErr) {
            Value out;
            out.boolean = receiver.object->slots.front().integer != 0;
            co_return out;
        }
        if (meta.method == Method::OptionUnwrapOr || meta.method == Method::ResultUnwrapOr) {
            Value fallback = co_await eval(e.args[1], env);
            if (receiver.object->slots.front().integer == 0)
                co_return take_first_payload(receiver);
            co_return fallback;
        }
        if (meta.method == Method::OptionAndThen) {
            if (receiver.object->slots.front().integer != 0) {
                Value none_tag;
                none_tag.integer = 1;
                co_return own(meta.type.structure, {none_tag});
            }
            std::vector<Value> input;
            input.reserve(meta.closure->captures.size() + 1);
            for (const auto& capture : meta.closure->captures)
                input.push_back(env.find(capture.name)->value);
            input.push_back(take_first_payload(receiver));
            co_return co_await call(meta.closure->body, std::move(input), e.pos);
        }
        if (meta.method == Method::ResultAndThen) {
            if (receiver.object->slots.front().integer != 0) {
                Value err_tag;
                err_tag.integer = 1;
                co_return own(meta.type.structure, {err_tag, take_first_payload(receiver)});
            }
            std::vector<Value> input;
            input.reserve(meta.closure->captures.size() + 1);
            for (const auto& capture : meta.closure->captures)
                input.push_back(env.find(capture.name)->value);
            input.push_back(take_first_payload(receiver));
            co_return co_await call(meta.closure->body, std::move(input), e.pos);
        }
        if (meta.method == Method::ResultMapErr) {
            if (receiver.object->slots.front().integer == 0) {
                Value ok_tag;
                ok_tag.integer = 0;
                if (receiver.object->slots.size() < 2)
                    co_return own(meta.type.structure, {ok_tag});
                co_return own(meta.type.structure, {ok_tag, take_first_payload(receiver)});
            }
            std::vector<Value> input;
            input.reserve(meta.closure->captures.size() + 1);
            for (const auto& capture : meta.closure->captures)
                input.push_back(env.find(capture.name)->value);
            input.push_back(take_first_payload(receiver));
            Value mapped = co_await call(meta.closure->body, std::move(input), e.pos);
            Value err_tag;
            err_tag.integer = 1;
            co_return own(meta.type.structure, {err_tag, std::move(mapped)});
        }
        if (meta.method == Method::VecIsEmpty) {
            auto& object = *receiver.object;
            object.retain_gap.finish(object.slots);
            Value out;
            out.boolean = object.slots.empty();
            co_return out;
        }
        if (meta.method == Method::VecPop) {
            auto& object = *receiver.object;
            object.retain_gap.finish(object.slots);
            if (object.slots.empty()) {
                Value none_tag;
                none_tag.integer = 1;
                co_return own(meta.type.structure, {none_tag});
            }
            Value removed = std::move(object.slots.back());
            object.slots.pop_back();
            Value some_tag;
            some_tag.integer = 0;
            co_return own(meta.type.structure, {some_tag, std::move(removed)});
        }
        if (meta.method == Method::VecClear) {
            auto& object = *receiver.object;
            object.retain_gap.finish(object.slots);
            while (!object.slots.empty()) {
                Value removed = std::move(object.slots.back());
                object.slots.pop_back();
                if (removed.object) release(Owned{removed.object, object.children});
            }
            co_return Value{};
        }
        if (meta.method == Method::VecFold) {
            auto& object = *receiver.object;
            object.retain_gap.finish(object.slots);
            Value acc = co_await eval(e.args[1], env);
            for (std::size_t i = 0; i < object.slots.size(); ++i) {
                std::vector<Value> input;
                input.reserve(meta.closure->captures.size() + 2);
                for (const auto& capture : meta.closure->captures)
                    input.push_back(env.find(capture.name)->value);
                input.push_back(std::move(acc));
                input.push_back(object.slots[i]);
                acc = co_await call(meta.closure->body, std::move(input), e.pos);
            }
            co_return acc;
        }
        if (meta.method == Method::VecAny || meta.method == Method::VecAll) {
            const bool is_any = meta.method == Method::VecAny;
            auto& object = *receiver.object;
            object.retain_gap.finish(object.slots);
            Value out;
            out.boolean = !is_any;
            for (std::size_t i = 0; i < object.slots.size(); ++i) {
                std::vector<Value> input;
                input.reserve(meta.closure->captures.size() + 1);
                for (const auto& capture : meta.closure->captures)
                    input.push_back(env.find(capture.name)->value);
                input.push_back(object.slots[i]);
                const Value matched = co_await call(meta.closure->body, std::move(input), e.pos);
                if (is_any && matched.boolean) { out.boolean = true; break; }
                if (!is_any && !matched.boolean) { out.boolean = false; break; }
            }
            co_return out;
        }
        if (meta.method == Method::OptionMap) {
            const auto tag = receiver.object->slots.front().integer;
            if (tag != 0) {
                Value none_tag;
                none_tag.integer = 1;
                co_return own(meta.type.structure, {none_tag});
            }
            std::vector<Value> input;
            input.reserve(meta.closure->captures.size() + 1);
            for (const auto& capture : meta.closure->captures) {
                input.push_back(env.find(capture.name)->value);
            }
            input.push_back(take_first_payload(receiver));
            Value mapped = co_await call(meta.closure->body, std::move(input), e.pos);
            Value some_tag;
            some_tag.integer = 0;
            co_return own(meta.type.structure, {some_tag, std::move(mapped)});
        }
        if (meta.method == Method::ResultMap) {
            const auto tag = receiver.object->slots.front().integer;
            if (tag != 0) {
                Value err_tag;
                err_tag.integer = 1;
                co_return own(meta.type.structure, {err_tag, take_first_payload(receiver)});
            }
            std::vector<Value> input;
            input.reserve(meta.closure->captures.size() + 1);
            for (const auto& capture : meta.closure->captures) {
                input.push_back(env.find(capture.name)->value);
            }
            input.push_back(take_first_payload(receiver));
            Value mapped = co_await call(meta.closure->body, std::move(input), e.pos);
            Value ok_tag;
            ok_tag.integer = 0;
            co_return own(meta.type.structure, {ok_tag, std::move(mapped)});
        }
        if (meta.method == Method::ResultMapOr) {
            Value fallback = co_await eval(e.args[1], env);
            const auto tag = receiver.object->slots.front().integer;
            if (tag != 0) co_return fallback;
            const Type& ok_type = result_success_type(*info(e.args[0]).type.structure);
            std::vector<Value> input;
            input.reserve(meta.closure->captures.size() + 1);
            for (const auto& capture : meta.closure->captures) {
                input.push_back(env.find(capture.name)->value);
            }
            input.push_back(is_owned(ok_type) ? take_first_payload(receiver) : receiver.object->slots.at(1));
            co_return co_await call(meta.closure->body, std::move(input), e.pos);
        }
        if (meta.method == Method::VecMap) {
            auto& object = *receiver.object;
            std::vector<Value> out_slots;
            out_slots.reserve(object.slots.size());
            for (std::size_t i = 0; i < object.slots.size(); ++i) {
                std::vector<Value> input;
                input.reserve(meta.closure->captures.size() + 1);
                for (const auto& capture : meta.closure->captures) {
                    input.push_back(env.find(capture.name)->value);
                }
                input.push_back(object.slots[i]);
                out_slots.push_back(co_await call(meta.closure->body, std::move(input), e.pos));
            }
            co_return own(meta.type.structure, std::move(out_slots));
        }
        if (meta.method == Method::VecFilter) {
            auto& object = *receiver.object;
            std::vector<Value> out_slots;
            for (std::size_t i = 0; i < object.slots.size(); ++i) {
                std::vector<Value> input;
                input.reserve(meta.closure->captures.size() + 1);
                for (const auto& capture : meta.closure->captures) {
                    input.push_back(env.find(capture.name)->value);
                }
                input.push_back(object.slots[i]);
                const Value kept = co_await call(meta.closure->body, std::move(input), e.pos);
                if (kept.boolean) out_slots.push_back(object.slots[i]);
            }
            co_return own(meta.type.structure, std::move(out_slots));
        }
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
        case Method::VecRemove:
        case Method::VecSwapRemove: {
            auto& entries = receiver.object->slots;
            receiver.object->retain_gap.finish(entries);
            const auto index = static_cast<std::size_t>(args.front().integer);
            if (index >= entries.size()) fail(e.pos, "E_RUNTIME", std::string(vector_index_error));
            Value value = std::move(entries[index]);
            if (meta.method == Method::VecSwapRemove) {
                if (index + 1 < entries.size()) entries[index] = std::move(entries.back());
                entries.pop_back();
            } else {
                entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(index));
            }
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
            n.integer = info(e.args[0]).type.referent().length;
            co_return n;
        }
        case Method::ChannelSend: {
            Value payload = std::move(args.at(0));
            if (payload.object) claim(*payload.object);
            auto boxed = std::make_shared<Value>(std::move(payload));
            try {
                co_await scheduler_.send_payload(receiver.channel, {0, boxed}, e.pos);
            } catch (...) {
                if (boxed->object) release(Owned{boxed->object, boxed->object->owner});
                throw;
            }
            co_return Value{};
        }
        case Method::ChannelRecv: {
            auto raw = co_await scheduler_.receive_payload(receiver.channel, e.pos);
            Value v = std::move(*std::static_pointer_cast<Value>(raw.boxed));
            adopt(v);
            co_return v;
        }
        case Method::NextJob: {
            Value v;
            v.integer = co_await scheduler_.next_job(receiver.group, e.pos);
            co_return v;
        }
        case Method::CellGet: {
            Object& box = receiver.cell_box ? *receiver.cell_box : *receiver.object;
            co_return box.slots.at(0);
        }
        case Method::CellSet: {
            Object& box = receiver.cell_box ? *receiver.cell_box : *receiver.object;
            if (args.front().object) args.front().object->owner = box.children;
            Value old = std::exchange(box.slots.at(0), std::move(args.front()));
            if (old.object) release(Owned{old.object, box.children});
            co_return Value{};
        }
        case Method::CellReplace: {
            Object& box = receiver.cell_box ? *receiver.cell_box : *receiver.object;
            if (args.front().object) args.front().object->owner = box.children;
            Value old = std::exchange(box.slots.at(0), std::move(args.front()));
            adopt(old);
            co_return old;
        }
        case Method::CellIntoInner: {
            Value inner = std::exchange(receiver.object->slots.at(0), Value{});
            adopt(inner);
            co_return inner;
        }
        case Method::MutexLock:
        case Method::MutexTryLock: {
            auto state = static_cast<InterpMutexObjResource*>(receiver.object->sync_resource.get())->state;
            const LockStatus st = meta.method == Method::MutexTryLock ? state->try_lock() : state->lock();
            if (st == LockStatus::Deadlock)
                fail(e.pos, "E_RUNTIME", "Mutex re-entrant lock deadlock on current thread");
            if (st == LockStatus::Ok) {
                Value guard = own(result_success_type(*meta.type.structure).structure, {});
                guard.object->sync_resource = std::make_unique<InterpMutexGuardResource>(std::move(state));
                co_return make_variant(meta.type.structure, 0, {std::move(guard)});
            }
            co_return make_variant(meta.type.structure, 1,
                {make_variant(lock_error_type().structure, st == LockStatus::Poisoned ? 0 : 1, {})});
        }
        case Method::MutexIsPoisoned: {
            auto& state = static_cast<InterpMutexObjResource*>(receiver.object->sync_resource.get())->state;
            Value b;
            b.boolean = state->is_poisoned();
            co_return b;
        }
        case Method::MutexClearPoison: {
            auto& state = static_cast<InterpMutexObjResource*>(receiver.object->sync_resource.get())->state;
            state->clear_poison();
            co_return Value{};
        }
        case Method::MutexIntoInner: {
            auto state = static_cast<InterpMutexObjResource*>(receiver.object->sync_resource.get())->state;
            Value inner;
            const LockStatus st = state->take_if_unpoisoned(inner);
            release(Owned{receiver.object, receiver.object->owner});
            if (st == LockStatus::Ok) co_return make_variant(meta.type.structure, 0, {std::move(inner)});
            co_return make_variant(meta.type.structure, 1,
                {make_variant(lock_error_type().structure, st == LockStatus::Poisoned ? 0 : 1, {})});
        }
        case Method::RwLockRead:
        case Method::RwLockTryRead:
        case Method::RwLockWrite:
        case Method::RwLockTryWrite: {
            auto state = static_cast<InterpRwLockObjResource*>(receiver.object->sync_resource.get())->state;
            LockStatus st = LockStatus::Ok;
            const bool write = meta.method == Method::RwLockWrite || meta.method == Method::RwLockTryWrite;
            if (meta.method == Method::RwLockRead) st = state->read();
            else if (meta.method == Method::RwLockTryRead) st = state->try_read();
            else if (meta.method == Method::RwLockWrite) st = state->write();
            else st = state->try_write();
            if (st == LockStatus::Deadlock)
                fail(e.pos, "E_RUNTIME", "RwLock re-entrant deadlock while write lock held on current thread");
            if (st == LockStatus::Ok) {
                Value guard = own(result_success_type(*meta.type.structure).structure, {});
                if (write) guard.object->sync_resource = std::make_unique<InterpRwLockWriteGuardResource>(std::move(state));
                else guard.object->sync_resource = std::make_unique<InterpRwLockReadGuardResource>(std::move(state));
                co_return make_variant(meta.type.structure, 0, {std::move(guard)});
            }
            co_return make_variant(meta.type.structure, 1,
                {make_variant(lock_error_type().structure, st == LockStatus::Poisoned ? 0 : 1, {})});
        }
        case Method::RwLockIsPoisoned: {
            auto& state = static_cast<InterpRwLockObjResource*>(receiver.object->sync_resource.get())->state;
            Value b;
            b.boolean = state->is_poisoned();
            co_return b;
        }
        case Method::RwLockClearPoison: {
            auto& state = static_cast<InterpRwLockObjResource*>(receiver.object->sync_resource.get())->state;
            state->clear_poison();
            co_return Value{};
        }
        case Method::RwLockIntoInner: {
            auto state = static_cast<InterpRwLockObjResource*>(receiver.object->sync_resource.get())->state;
            Value inner;
            const LockStatus st = state->take_if_unpoisoned(inner);
            release(Owned{receiver.object, receiver.object->owner});
            if (st == LockStatus::Ok) co_return make_variant(meta.type.structure, 0, {std::move(inner)});
            co_return make_variant(meta.type.structure, 1,
                {make_variant(lock_error_type().structure, st == LockStatus::Poisoned ? 0 : 1, {})});
        }
        case Method::GuardGet: {
            auto* guard = static_cast<InterpGuardResource*>(receiver.object->sync_resource.get());
            co_return guard->get_payload();
        }
        case Method::GuardSet: {
            auto* guard = static_cast<InterpGuardResource*>(receiver.object->sync_resource.get());
            if (args.front().object) claim(*args.front().object);
            Value old = guard->swap_payload(std::move(args.front()));
            if (old.object) release(Owned{old.object, old.object->owner});
            co_return Value{};
        }
        case Method::GuardReplace: {
            auto* guard = static_cast<InterpGuardResource*>(receiver.object->sync_resource.get());
            if (args.front().object) claim(*args.front().object);
            Value old = guard->swap_payload(std::move(args.front()));
            adopt(old);
            co_return old;
        }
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
            if (const char* err = salus::validate_phi_reveal_reason(args.at(0).text)) {
                fail(e.pos, "E_RUNTIME", err);
            }
            std::string sink_err;
            if (!salus::write_structured_audit_sink("phi_reveal", args.at(0).text, &sink_err)) {
                fail(e.pos, "E_RUNTIME", sink_err);
            }
            out_.flush();
            audit_ << salus::audit_line(args.at(0).text);
            audit_.flush();
            co_return receiver;
        }
        case Method::BoxClone:
        case Method::PtrCast:
        case Method::PtrIsNull:
        case Method::SecretCtEq:
        case Method::SecretByteLen:
        case Method::SecretIsEmpty:
        case Method::SecretTryMlock:
        case Method::PatientIdMatches:
        case Method::PatientIdIsEmpty:
        case Method::CodeAsStr:
            fail(e.pos, "E_AST", "unsupported post-freeze method in frozen AST interpreter");
        case Method::Clone:
        case Method::None: case Method::ArcClone:
            break;
        case Method::Spawn: case Method::SpawnJob: case Method::VecRetain: case Method::PhiMap:
        case Method::OptionMap: case Method::OptionIsSome: case Method::OptionIsNone:
        case Method::OptionUnwrapOr: case Method::OptionAndThen:
        case Method::ResultMap: case Method::ResultMapOr: case Method::ResultIsOk: case Method::ResultIsErr:
        case Method::ResultUnwrapOr: case Method::ResultAndThen: case Method::ResultMapErr:
        case Method::VecMap: case Method::VecFilter: case Method::VecClone: case Method::VecIsEmpty:
        case Method::VecPop: case Method::VecClear: case Method::VecFold:
        case Method::VecAny: case Method::VecAll: case Method::OptionClone: case Method::PhiClone:
            // 별도 실행 경로에서 인수를 처리한다.
            break;
        case Method::SliceLen: {
            Value len;
            len.integer = receiver.slice->length;
            co_return len;
        }
        case Method::SliceIsEmpty: {
            Value empty;
            empty.boolean = receiver.slice->length == 0;
            co_return empty;
        }
        case Method::SliceGet: {
            const std::int32_t idx = args.front().integer;
            const auto& sl = *receiver.slice;
            if (idx < 0 || idx >= sl.length) {
                co_return make_variant(meta.type.structure, 1, {});
            }
            Value elem = read_slice_element(e, sl, idx);
            co_return make_variant(meta.type.structure, 0, {std::move(elem)});
        }
        case Method::SliceFirst: {
            const auto& sl = *receiver.slice;
            if (sl.length == 0) co_return make_variant(meta.type.structure, 1, {});
            Value elem = read_slice_element(e, sl, 0);
            co_return make_variant(meta.type.structure, 0, {std::move(elem)});
        }
        case Method::SliceLast: {
            const auto& sl = *receiver.slice;
            if (sl.length == 0) co_return make_variant(meta.type.structure, 1, {});
            Value elem = read_slice_element(e, sl, sl.length - 1);
            co_return make_variant(meta.type.structure, 0, {std::move(elem)});
        }
        case Method::CheckedDiv:
            fail(e.pos, "E_AST", "unsupported post-freeze method in frozen AST interpreter");
        case Method::CheckedConvert:
        case Method::RoundConvert: {
            const bool round = meta.method == Method::RoundConvert;
            const std::int32_t mode = round ? args.front().integer : 0;
            bool ok = false;
            Value out;
            if (info(e.args[0]).type.kind == Kind::Int64) {
                ok = round
                    ? eval_int_round_convert(receiver.i64, meta.unit_ratio_num, meta.unit_ratio_den,
                                             meta.unit_ratio_overflow, mode, out.i64)
                    : eval_int_checked_convert(receiver.i64, meta.unit_ratio_num, meta.unit_ratio_den,
                                               meta.unit_ratio_overflow, out.i64);
            } else {
                ok = round
                    ? eval_int_round_convert(receiver.integer, meta.unit_ratio_num, meta.unit_ratio_den,
                                             meta.unit_ratio_overflow, mode, out.integer)
                    : eval_int_checked_convert(receiver.integer, meta.unit_ratio_num, meta.unit_ratio_den,
                                               meta.unit_ratio_overflow, out.integer);
            }
            if (!ok) {
                Value none_tag;
                none_tag.integer = 1;
                co_return own(meta.type.structure, {none_tag});
            }
            Value some_tag;
            some_tag.integer = 0;
            co_return own(meta.type.structure, {some_tag, std::move(out)});
        }
        }
        co_return receiver;
    }

    coop::Routine<Value> eval_binary(const Expr& e, Env& env, std::string op, Kind result) {
        const Type& operand_type = info(e.args[0]).type;
        if (is_option(operand_type) || is_checked_result(operand_type) || is_unit_enum(operand_type)) {
            const Value left = co_await borrow(e.args[0], env);
            const Value right = co_await borrow(e.args[1], env);
            Value out;
            out.boolean = equal_values(operand_type, left, right) == (op == "==");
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
        co_return apply_binary_scalar(e.pos, op, result, left, right);
    }

    Value apply_binary_scalar(Position pos, std::string_view op, Kind result, const Value& left, const Value& right) {
        try {
            Value v;
            if (result == Kind::Int8) {
                v.i8 = is_bitwise_op(op) ? eval_i8_bit(op, left.i8, right.i8, pos)
                                         : eval_i8(op.front(), left.i8, right.i8, pos);
                return v;
            }
            if (result == Kind::Int16) {
                v.i16 = is_bitwise_op(op) ? eval_i16_bit(op, left.i16, right.i16, pos)
                                          : eval_i16(op.front(), left.i16, right.i16, pos);
                return v;
            }
            if (result == Kind::Int32) {
                v.integer = is_bitwise_op(op) ? eval_i32_bit(op, left.integer, right.integer, pos)
                                              : eval_i32(op.front(), left.integer, right.integer, pos);
                return v;
            }
            if (result == Kind::Int64) {
                v.i64 = is_bitwise_op(op) ? eval_i64_bit(op, left.i64, right.i64, pos)
                                          : eval_i64(op.front(), left.i64, right.i64, pos);
                return v;
            }
            if (result == Kind::UInt8) {
                v.u8 = eval_u8_bit(op, left.u8, right.u8, pos);
                return v;
            }
            if (result == Kind::UInt16) {
                v.u16 = eval_u16_bit(op, left.u16, right.u16, pos);
                return v;
            }
            if (result == Kind::UInt32) {
                v.u32 = is_bitwise_op(op) ? eval_u32_bit(op, left.u32, right.u32, pos)
                                          : eval_u32(op.front(), left.u32, right.u32, pos);
                return v;
            }
            if (result == Kind::UInt64) {
                v.u64 = is_bitwise_op(op) ? eval_u64_bit(op, left.u64, right.u64, pos)
                                          : eval_u64(op.front(), left.u64, right.u64, pos);
                return v;
            }
            if (result == Kind::USize) {
                v.u64 = is_bitwise_op(op) ? eval_usize_bit(op, left.u64, right.u64, pos)
                                          : eval_usize(op.front(), left.u64, right.u64, pos);
                return v;
            }
            if (result == Kind::Float32) {
                if (op == "/" && right.number32 == 0.0f) fail(pos, "E_RUNTIME", "division by zero");
                v.number32 = finite(float32_arithmetic(op.front(), left.number32, right.number32), pos,
                                    "the result of `" + std::string(op) + "`");
                return v;
            }
            if (op == "+") v.number = left.number + right.number;
            else if (op == "-") v.number = left.number - right.number;
            else if (op == "*") v.number = left.number * right.number;
            else {
                if (right.number == 0.0) fail(pos, "E_RUNTIME", "division by zero");
                v.number = left.number / right.number;
            }
            v.number = finite(v.number, pos, "the result of `" + std::string(op) + "`");
            return v;
        } catch (const Diagnostic& d) {
            if (d.code == "E_RUNTIME") notify_ast_panic();
            throw;
        }
    }

    static bool compare_scalar(std::string_view op, Kind kind, const Value& left, const Value& right) {
        if (kind == Kind::Int8) return compare_numbers(op, left.i8, right.i8);
        if (kind == Kind::Int16) return compare_numbers(op, left.i16, right.i16);
        if (kind == Kind::Int32 || kind == Kind::JobPriority || kind == Kind::RoundingMode)
            return compare_numbers(op, left.integer, right.integer);
        if (kind == Kind::Int64 || kind == Kind::RawPtr) return compare_numbers(op, left.i64, right.i64);
        if (kind == Kind::Char) return compare_numbers(op, left.ch, right.ch);
        if (is_unsigned_integer(kind)) return compare_numbers(op, unsigned_value(left, kind), unsigned_value(right, kind));
        if (kind == Kind::Number) return compare_numbers(op, left.number, right.number);
        if (kind == Kind::Float32) return compare_numbers(op, left.number32, right.number32);
        if (kind == Kind::FnPtr) return (left.fn_ptr == right.fn_ptr) == (op == "==");
        const bool equal = kind == Kind::Bool ? left.boolean == right.boolean : left.text == right.text;
        return equal == (op == "==");
    }

    static bool equal_values(const Type& raw_type, const Value& left, const Value& right) {
        const Type& type = raw_type.referent();
        if (is_option(type)) {
            const auto tag = left.object->slots.front().integer;
            if (tag != right.object->slots.front().integer) return false;
            if (tag != 0) return true;
            return equal_values(option_payload(*type.structure),
                                left.object->slots.at(1), right.object->slots.at(1));
        }
        if (is_checked_result(type)) {
            const auto tag = left.object->slots.front().integer;
            if (tag != right.object->slots.front().integer) return false;
            if (tag == 0) {
                const Type& ok = result_success_type(*type.structure);
                if (ok.kind == Kind::Void) return true;
                return equal_values(ok, left.object->slots.at(1), right.object->slots.at(1));
            }
            return equal_values(result_error_type(*type.structure),
                                left.object->slots.at(1), right.object->slots.at(1));
        }
        if (is_unit_enum(type)) {
            return left.object->slots.front().integer == right.object->slots.front().integer;
        }
        return compare_scalar("==", scalar_storage_kind(type), left, right);
    }

    // -- 동기 AST 고속 경로(코루틴 프레임 힙 할당 제거) -----------------------

    bool is_sync_fn(const Function& fn) {
        if (fn.is_async) return false;
        if (const auto cached = sync_fn_cache_.find(&fn); cached != sync_fn_cache_.end())
            return cached->second;

        struct SyncClassifier {
            struct Frame {
                const Function* node = nullptr;
                std::size_t idx = 0;
                std::size_t low = 0;
                bool ok = true;
                std::vector<const Function*> edges;
                std::size_t edge_pos = 0;
            };

            Interpreter& self_;
            std::size_t next_index_ = 0;
            std::unordered_map<const Function*, std::size_t> index_;
            std::unordered_map<const Function*, bool> node_ok_;
            std::vector<const Function*> tarjan_stack_;
            std::unordered_set<const Function*> on_stack_;
            std::vector<Frame> dfs_frames_;

            explicit SyncClassifier(Interpreter& self) : self_(self) {}

            static bool is_async_method(Method method) {
                switch (method) {
                case Method::Spawn:
                case Method::SpawnJob:
                case Method::ChannelSend:
                case Method::ChannelRecv:
                case Method::CellGet:
                case Method::CellSet:
                case Method::CellReplace:
                case Method::CellIntoInner:
                case Method::VecSwapRemove:
                case Method::MutexLock:
                case Method::MutexTryLock:
                case Method::MutexIsPoisoned:
                case Method::MutexClearPoison:
                case Method::MutexIntoInner:
                case Method::RwLockRead:
                case Method::RwLockTryRead:
                case Method::RwLockWrite:
                case Method::RwLockTryWrite:
                case Method::RwLockIsPoisoned:
                case Method::RwLockClearPoison:
                case Method::RwLockIntoInner:
                case Method::GuardGet:
                case Method::GuardSet:
                case Method::GuardReplace:
                case Method::NextJob:
                case Method::AtomicLoad:
                case Method::AtomicStore:
                case Method::VecRetain:
                case Method::PhiMap:
                case Method::OptionMap:
                case Method::OptionIsSome:
                case Method::OptionIsNone:
                case Method::OptionUnwrapOr:
                case Method::OptionAndThen:
                case Method::ResultMap:
                case Method::ResultMapOr:
                case Method::ResultIsOk:
                case Method::ResultIsErr:
                case Method::ResultUnwrapOr:
                case Method::ResultAndThen:
                case Method::ResultMapErr:
                case Method::VecMap:
                case Method::VecFilter:
                case Method::VecClone:
                case Method::VecIsEmpty:
                case Method::VecPop:
                case Method::VecClear:
                case Method::VecFold:
                case Method::VecAny:
                case Method::VecAll:
                case Method::OptionClone:
                case Method::PhiClone:
                case Method::SliceLen:
                case Method::SliceIsEmpty:
                case Method::SliceGet:
                case Method::SliceFirst:
                case Method::SliceLast:
                    return true;
                default:
                    return false;
                }
            }

            void push_frame(const Function* node) {
                const std::size_t idx = next_index_++;
                index_.emplace(node, idx);
                tarjan_stack_.push_back(node);
                on_stack_.insert(node);

                bool ok = !node->is_async;
                if (const auto sig_it = self_.analysis_.signatures.find(node);
                    sig_it != self_.analysis_.signatures.end()) {
                    if (sig_it->second.result.kind == Kind::Slice ||
                        std::ranges::any_of(sig_it->second.params,
                                            [](const Type& p) { return p.kind == Kind::Slice; })) {
                        ok = false;
                    }
                }

                std::vector<const Function*> edges;
                std::unordered_set<const Function*> seen_edges;
                auto add_edge = [&](const Function* dep) {
                    if (dep == nullptr) return;
                    if (dep->is_async) {
                        ok = false;
                        return;
                    }
                    if (const auto cached = self_.sync_fn_cache_.find(dep);
                        cached != self_.sync_fn_cache_.end()) {
                        if (!cached->second) ok = false;
                        return;
                    }
                    if (seen_edges.insert(dep).second) edges.push_back(dep);
                };

                std::vector<const Expr*> expr_worklist;
                for (const Statement& st : node->body) {
                    for (const Expr& v : st.values) expr_worklist.push_back(&v);
                }
                while (!expr_worklist.empty()) {
                    const Expr* e = expr_worklist.back();
                    expr_worklist.pop_back();
                    if (e->closure_async) ok = false;
                    switch (e->kind) {
                    case Expr::Kind::Scope:
                    case Expr::Kind::Timeout:
                    case Expr::Kind::Await:
                    case Expr::Kind::AsyncMove:
                        ok = false;
                        break;
                    case Expr::Kind::For:
                        if (e->for_await) ok = false;
                        break;
                    default:
                        break;
                    }
                    const auto it = self_.analysis_.exprs.find(e);
                    if (it != self_.analysis_.exprs.end()) {
                        const ExprInfo& meta = it->second;
                        if (meta.builtin == Builtin::SleepUntil || meta.builtin == Builtin::TaskSupervise ||
                            meta.builtin == Builtin::CellNew || meta.builtin == Builtin::MutexNew ||
                            meta.builtin == Builtin::RwLockNew ||
                            (meta.builtin == Builtin::LiveIo && live_io::is_async_socket_op(meta.live_op))) {
                            ok = false;
                        }
                        if (meta.type.kind == Kind::Cell || meta.type.is_cell_ref() ||
                            meta.type.kind == Kind::Channel || meta.type.kind == Kind::Slice ||
                            meta.slice_source != ExprInfo::SliceSource::None ||
                            meta.indirect_call || meta.ref_field_call ||
                            (meta.type.kind == Kind::Ref && !meta.type.is_str_ref() &&
                             !uses_borrowed_struct_interp(meta.type))) {
                            ok = false;
                        }
                        if (is_async_method(meta.method)) ok = false;
                        add_edge(meta.callee);
                        for (const auto& entry : meta.default_arguments) add_edge(entry.second);
                    }
                    for (const Expr& arg : e->args) expr_worklist.push_back(&arg);
                    for (const Statement& st : e->body) {
                        for (const Expr& v : st.values) expr_worklist.push_back(&v);
                    }
                }
                dfs_frames_.push_back(Frame{node, idx, idx, ok, std::move(edges), 0});
            }

            void run(const Function& root) {
                push_frame(&root);
                while (!dfs_frames_.empty()) {
                    Frame& top = dfs_frames_.back();
                    if (top.edge_pos < top.edges.size()) {
                        const Function* dep = top.edges[top.edge_pos++];
                        if (const auto cached = self_.sync_fn_cache_.find(dep);
                            cached != self_.sync_fn_cache_.end()) {
                            if (!cached->second) top.ok = false;
                            continue;
                        }
                        if (!index_.contains(dep)) {
                            push_frame(dep);
                            continue;
                        }
                        if (on_stack_.contains(dep)) {
                            top.low = std::min(top.low, index_.at(dep));
                        }
                        continue;
                    }
                    const Function* node = top.node;
                    const std::size_t idx = top.idx;
                    const std::size_t low = top.low;
                    const bool ok = top.ok;
                    node_ok_[node] = ok;
                    dfs_frames_.pop_back();
                    if (low == idx) {
                        std::vector<const Function*> scc;
                        bool scc_ok = true;
                        for (;;) {
                            const Function* member = tarjan_stack_.back();
                            tarjan_stack_.pop_back();
                            on_stack_.erase(member);
                            scc.push_back(member);
                            if (!node_ok_.at(member)) scc_ok = false;
                            if (member == node) break;
                        }
                        for (const Function* member : scc) self_.sync_fn_cache_.emplace(member, scc_ok);
                    }
                    if (!dfs_frames_.empty()) {
                        Frame& parent = dfs_frames_.back();
                        parent.low = std::min(parent.low, low);
                        if (const auto cached = self_.sync_fn_cache_.find(node);
                            cached != self_.sync_fn_cache_.end()) {
                            if (!cached->second) parent.ok = false;
                        } else if (!ok) {
                            parent.ok = false;
                        }
                    }
                }
            }
        };

        SyncClassifier classifier(*this);
        classifier.run(fn);
        return sync_fn_cache_.at(&fn);
    }

    Value call_sync(const Function& fn, std::vector<Value> args, Position pos) {
        const Depth depth(depth_, fn, pos, cleanup_calls_ ? call_limit + cleanup_call_reserve : call_limit);
        const std::size_t frame = owned_.size();
        Env env;
        const auto& parameters = analysis_.signatures.at(&fn).params;
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            if (!fn.params[i].type.is_live_handle_borrow() && !parameters[i].is_borrowed_value())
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
            const bool borrowed_result = analysis_.signatures.at(&fn).result.is_borrowed_value();
            Value result;
            try {
                Env body{&env, {}};
                result = eval_block_sync(fn.body, body);
                const Type& result_type = analysis_.signatures.at(&fn).result;
                if (!result.object && is_unit_result(result_type))
                    result = make_variant(result_type.structure, 0, {});
                if (!borrowed_result) adopt_at(frame, result);
            } catch (FunctionReturn& returned) {
                result = std::move(returned.value);
                const Owned pending = std::exchange(returns_.back(), Owned{});
                if (!borrowed_result && result.object) {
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
            drain(frame + (!borrowed_result && result.object ? 1 : 0));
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
                        drain(project(*p, subject, env, temps, info(st.values.front()).type.is_borrowed_value()));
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
                    const bool borrowed = !st.values.empty() && analysis_.exprs.contains(&st.values.front()) &&
                        analysis_.exprs.at(&st.values.front()).type.is_borrowed_value();
                    if (!st.values.empty()) value = eval_sync(st.values.front(), env);
                    return_value(std::move(value), borrowed);
                }
                case Statement::Kind::Tail:
                    result = eval_sync(st.values.front(), env);
                    break;
                }
            }
            const bool borrowed_tail = !statements.empty() && statements.back().kind == Statement::Kind::Tail &&
                analysis_.exprs.contains(&statements.back().values.front()) &&
                analysis_.exprs.at(&statements.back().values.front()).type.is_borrowed_value();
            if (!borrowed_tail) adopt_at(mark, result);
            drain(mark + (!borrowed_tail && result.object ? 1 : 0));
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
            if (meta.type.kind == Kind::FnPtr && meta.callee) {
                Value fnv;
                fnv.fn_ptr = meta.callee;
                return fnv;
            }
            if (const Local* local = env.find(e.text)) return local->value;
            fail(e.pos, "E_RUNTIME", "no value for checked binding `" + e.text + "`");
        case Expr::Kind::Unary:
            if (e.text == "*" && info(e.args[0]).type.kind == Kind::Ref) {
                const Value inner = eval_sync(e.args[0], env);
                if (inner.ref_cell) return *inner.ref_cell;
                return inner;
            }
            return eval_sync(e, env);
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
        std::int64_t iter = 0;
        for (;;) {
            try {
                Value subject = eval_sync(e.args.front(), env);
                if (is_while_let) {
                    Env local{&env, {}};
                    const Pattern* p = selected(e.arms.front().patterns, subject);
                    if (!p) { drain(mark); break; }
                    drain(project(*p, subject, local, mark, info(e.args.front()).type.is_borrowed_value()));
                    check_loop_bound(e, iter, mark);
                    eval_sync(e.args.back(), local);
                } else {
                    drain(mark);
                    if (!subject.boolean) break;
                    check_loop_bound(e, iter, mark);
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
        const bool shared = type.is_borrowed_value();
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
        std::int64_t iter = 0;
        if (simple_range_binding) {
            Env local{&env, {}};
            Local& iter_local = local.locals.emplace(patterns.front().path, Local(Value{}, iteration)).first->second;
            for (std::int64_t i = sequence.range.first; i < past; ++i) {
                check_loop_bound(e, iter, base);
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
            check_loop_bound(e, iter, base);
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
        const bool shared = info(e.args.front()).type.is_borrowed_value();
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
        if (is_option(operand_type) || is_checked_result(operand_type) || is_unit_enum(operand_type)) {
            const Value left = borrow_sync(e.args[0], env);
            const Value right = borrow_sync(e.args[1], env);
            Value out;
            out.boolean = equal_values(operand_type, left, right) == (op == "==");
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
        return apply_binary_scalar(e.pos, op, result, left, right);
    }

    Value eval_bounded_range_from_str(const ExprInfo& meta, std::string_view input_text) {
        const auto& range = *result_success_type(*meta.type.structure).structure->bounded_range();
        std::int32_t scalar_kind = -1;
        switch (range.base.kind) {
        case Kind::UInt8: scalar_kind = 0; break;
        case Kind::UInt16: scalar_kind = 1; break;
        case Kind::UInt32: scalar_kind = 2; break;
        case Kind::Int32: scalar_kind = 3; break;
        case Kind::Int64: scalar_kind = 4; break;
        case Kind::Float32: scalar_kind = 5; break;
        case Kind::Int8: scalar_kind = 6; break;
        case Kind::Int16: scalar_kind = 7; break;
        default: break;
        }
        const auto parsed = parse_decimal_scalar(input_text, scalar_kind);
        if (!parsed) {
            return make_variant(meta.type.structure, 1,
                                {make_variant(parse_error_type().structure, 0, {})});
        }
        Value scalar;
        if (const auto* floating = std::get_if<RangeBounds<float>>(&range.bounds)) {
            const float value = std::bit_cast<float>(static_cast<std::uint32_t>(*parsed));
            if (!floating->contains(value)) {
                return make_variant(meta.type.structure, 1,
                                    {make_variant(parse_error_type().structure, 1, {})});
            }
            scalar.number32 = value;
        } else {
            if (!std::get<RangeBounds<std::int64_t>>(range.bounds).contains(*parsed)) {
                return make_variant(meta.type.structure, 1,
                                    {make_variant(parse_error_type().structure, 1, {})});
            }
            switch (range.base.kind) {
            case Kind::Int8: scalar.i8 = static_cast<std::int8_t>(*parsed); break;
            case Kind::Int16: scalar.i16 = static_cast<std::int16_t>(*parsed); break;
            case Kind::UInt8: scalar.u8 = static_cast<std::uint8_t>(*parsed); break;
            case Kind::UInt16: scalar.u16 = static_cast<std::uint16_t>(*parsed); break;
            case Kind::UInt32: scalar.u32 = static_cast<std::uint32_t>(*parsed); break;
            case Kind::Int32: scalar.integer = static_cast<std::int32_t>(*parsed); break;
            case Kind::Int64: scalar.i64 = *parsed; break;
            default: break;
            }
        }
        return make_variant(meta.type.structure, 0, {scalar});
    }

    Value eval_live_io_sync(const Expr& e, const ExprInfo& meta, Env& env) {
        live_io::Scalars scalars{};
        live_io::Resources resources{};
        std::array<std::shared_ptr<Object>, 4> kept_objects{};
        std::string text;
        std::string extra;
        bool has_text = false;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const Expr& arg = e.args[i];
            Value value = (i < meta.borrowed_args.size() && meta.borrowed_args[i])
                ? borrow_sync(arg, env)
                : eval_sync(arg, env);
            scalars[i] = value.integer;
            if (info(arg).type.is_text()) {
                if (!has_text) { text = std::move(value.text); has_text = true; }
                else extra = std::move(value.text);
            }
            if (value.object) {
                resources[i] = value.object->resource.get();
                if (i < kept_objects.size()) kept_objects[i] = std::move(value.object);
            }
        }
        if (live_io::may_block(meta.live_op)) out_.flush();
        try {
            auto result = live_io::call(meta.live_op, scalars, resources, text, extra);
            if (result.resource) {
                Value value = own(nullptr, {});
                value.object->resource = std::move(result.resource);
                return value;
            }
            Value value;
            value.integer = result.integer;
            if (result.has_i64) value.i64 = result.integer64;
            if (result.text) value.text = std::move(*result.text);
            return value;
        } catch (const live_io::Error& error) {
            fail(e.pos, "E_RUNTIME", error.what());
        } catch (const std::bad_alloc&) {
            fail(e.pos, "E_RUNTIME", "binary I/O allocation failed");
        }
    }

    Value eval_call_sync(const Expr& e, const ExprInfo& meta, Env& env) {
        if (meta.indirect_call) return eval_call(e, meta, env).sync();
        if (meta.builtin == Builtin::LiveIo && !live_io::is_async_socket_op(meta.live_op)) {
            return eval_live_io_sync(e, meta, env);
        }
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
            return eval_bounded_range_from_str(meta, input.text);
        }
        if (sync_eval_depth_ < sync_expression_limit && meta.builtin == Builtin::None &&
            meta.callee != nullptr && !meta.closure && meta.default_arguments.empty() &&
            !meta.arc_receiver && !meta.discarded_async_call) {
            std::vector<Value> args(e.args.size());
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                const Expr& arg = e.args[i];
                const Type& type = info(arg).type;
                if ((i == 0 && meta.callee->borrowed_receiver()) || (type.is_ref() && type.referent().kind == Kind::Closure) ||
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
        // 동기 평가 한 번에 여러 C++ 스택 프레임을 쓴다. 깊은 식이나 재귀 호출은
        // 코루틴으로 이어서 평가한다. Salus 호출 한도와 소멸자 예비는 Depth가 그대로 센다.
        if (sync_eval_depth_ >= sync_expression_limit) return eval(e, env).sync();
        const ScopedCount nesting(sync_eval_depth_);
        const ExprInfo& meta = info(e);
        if (meta.type.kind == Kind::FnPtr && meta.callee &&
            (e.kind == Expr::Kind::Name || e.kind == Expr::Kind::Closure)) {
            Value v;
            v.fn_ptr = meta.callee;
            return v;
        }
        if (meta.variant) return eval(e, env).sync();
        if (meta.unit_result_argument) return eval_sync(e.args.front(), env);
        if (meta.i8_literal) { Value v; v.i8 = *meta.i8_literal; return v; }
        if (meta.i16_literal) { Value v; v.i16 = *meta.i16_literal; return v; }
        if (meta.i64_literal) { Value v; v.i64 = *meta.i64_literal; return v; }
        if (meta.char_literal) { Value v; v.ch = *meta.char_literal; return v; }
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
        case Expr::Kind::Char: {
            Value v;
            v.ch = e.char_value;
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
            if (!meta.type.is_borrowed_value()) adopt(v);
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
                if (value.object && !info(e.args.front()).type.is_borrowed_value())
                    break_owner_ = Owned{value.object, claim(*value.object)};
                break_value_ = std::move(value);
            }
            throw LoopJump::Break;
        case Expr::Kind::Continue:
            throw LoopJump::Continue;
        case Expr::Kind::Return: {
            Value value;
            const bool borrowed = !e.args.empty() && analysis_.exprs.contains(&e.args.front()) &&
                analysis_.exprs.at(&e.args.front()).type.is_borrowed_value();
            if (!e.args.empty()) value = eval_sync(e.args.front(), env);
            return_value(std::move(value), borrowed);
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
            if (e.text == "&" || e.text == "&mut") {
                if (meta.type.is_str_ref() || meta.type.kind == Kind::Text) return eval_sync(e.args.front(), env);
                if (meta.type.is_cell_ref()) {
                    Value reference;
                    auto& owner = env.find(e.args.front().text)->value;
                    reference.cell_box = owner.cell_box ? owner.cell_box : owner.object;
                    return reference;
                }
                const Expr& operand = e.args.front();
                if (uses_borrowed_struct_interp(meta.type)) {
                    if (operand.kind == Expr::Kind::Unary && operand.text == "*")
                        return eval_sync(operand.args.front(), env);
                    return borrow_sync(operand, env);
                }
                if (operand.kind == Expr::Kind::Unary && operand.text == "*") {
                    return eval_sync(operand.args.front(), env);
                }
                Value reference;
                reference.ref_cell = resolve_place_cell_sync(operand, env, e.text == "&mut");
                return reference;
            }
            Value v = eval_sync(e.args[0], env);
            if (e.text == "*") {
                if (info(e.args[0]).type.kind == Kind::Ref) {
                    return read_through_ref(v, meta.type);
                }
                return v;
            }
            if (e.text == "!") v.boolean = !v.boolean;
            else if (e.text == "~") {
                if (meta.type.kind == Kind::Int8) v.i8 = static_cast<std::int8_t>(~v.i8);
                else if (meta.type.kind == Kind::Int16) v.i16 = static_cast<std::int16_t>(~v.i16);
                else if (meta.type.kind == Kind::Int32) v.integer = ~v.integer;
                else if (meta.type.kind == Kind::Int64) v.i64 = ~v.i64;
                else if (meta.type.kind == Kind::UInt8) v.u8 = static_cast<std::uint8_t>(~v.u8);
                else if (meta.type.kind == Kind::UInt16) v.u16 = static_cast<std::uint16_t>(~v.u16);
                else if (meta.type.kind == Kind::UInt32) v.u32 = ~v.u32;
                else v.u64 = ~v.u64;
            } else if (e.text == "-") {
                if (meta.type.kind == Kind::Int8) v.i8 = run_checked_int([&] { return eval_i8('-', 0, v.i8, e.pos); });
                else if (meta.type.kind == Kind::Int16) v.i16 = run_checked_int([&] { return eval_i16('-', 0, v.i16, e.pos); });
                else if (meta.type.kind == Kind::Int32) v.integer = run_checked_int([&] { return eval_i32('-', 0, v.integer, e.pos); });
                else if (meta.type.kind == Kind::Int64) v.i64 = run_checked_int([&] { return eval_i64('-', 0, v.i64, e.pos); });
                else if (meta.type.kind == Kind::Float32) v.number32 = -v.number32;
                else v.number = -v.number;
            }
            return v;
        }
        case Expr::Kind::Binary:
            return eval_binary_sync(e, env, e.text, meta.type.kind);
        case Expr::Kind::Assign: {
            const Expr& target = e.args.front();
            if (target.kind == Expr::Kind::Unary && target.text == "*") {
                const Value ref_val = eval_sync(target.args.front(), env);
                Value next;
                if (e.text == "=") {
                    next = eval_sync(e.args[1], env);
                } else {
                    const Value lhs_val = read_through_ref(ref_val, info(target).type);
                    const Value rhs_val = eval_sync(e.args[1], env);
                    next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                               info(target).type.kind, lhs_val, rhs_val);
                }
                write_through_ref(ref_val, std::move(next));
                return Value{};
            }
            if (target.kind == Expr::Kind::Index) {
                const Expr* root_expr = nullptr;
                const auto steps = index_assign_steps(target, root_expr);
                if (root_expr->kind == Expr::Kind::Unary && root_expr->text == "*" &&
                    info(root_expr->args.front()).type.kind == Kind::Ref &&
                    !uses_borrowed_struct_interp(info(root_expr->args.front()).type)) {
                    Value* cell = resolve_place_cell_sync(target, env, true);
                    Value next;
                    if (e.text == "=") {
                        next = eval_sync(e.args[1], env);
                    } else {
                        const Value rhs_val = eval_sync(e.args[1], env);
                        next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                                   info(target).type.kind, *cell, rhs_val);
                    }
                    Value ref_wrap;
                    ref_wrap.ref_cell = cell;
                    write_through_ref(ref_wrap, std::move(next));
                    return Value{};
                }
                std::vector<Value> containers(steps.size());
                std::vector<std::int32_t> indices(steps.size(), 0);
                if (root_expr->kind == Expr::Kind::Unary && root_expr->text == "*") {
                    containers[0] = eval_sync(root_expr->args.front(), env);
                } else {
                    const Local* root_local = root_expr->kind == Expr::Kind::Name ? env.find(root_expr->text) : nullptr;
                    if (!root_local) fail(root_expr->pos, "E_RUNTIME", "no value for checked binding `" + root_expr->text + "`");
                    containers[0] = root_local->value;
                }
                for (std::size_t k = 0; k + 1 < steps.size(); ++k) {
                    const Expr& step = *steps[k];
                    if (step.kind == Expr::Kind::Field) {
                        containers[k + 1] = containers[k].object->slots.at(info(step).field_index);
                    } else {
                        indices[k] = eval_sync(step.args[1], env).integer;
                        containers[k + 1] = read_indexed_element(step, containers[k], indices[k]);
                    }
                }
                const std::size_t leaf = steps.size() - 1;
                indices[leaf] = eval_sync(target.args[1], env).integer;
                Value next;
                if (e.text == "=") {
                    next = eval_sync(e.args[1], env);
                } else {
                    const Value lhs_val = read_indexed_element(target, containers[leaf], indices[leaf]);
                    const Value rhs_val = eval_sync(e.args[1], env);
                    next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                               info(target).type.kind, lhs_val, rhs_val);
                }
                writeback_indexed_assign(env, *root_expr, steps, containers, indices, std::move(next));
                return Value{};
            }
            if (target.kind == Expr::Kind::Field) {
                const Value receiver = borrow_sync(target.args.front(), env);
                auto& parent = *receiver.object;
                const std::size_t field_idx = info(target).field_index;
                Value next;
                if (e.text == "=") {
                    next = eval_sync(e.args[1], env);
                } else {
                    const Value lhs_val = parent.slots.at(field_idx);
                    const Value rhs_val = eval_sync(e.args[1], env);
                    next = apply_binary_scalar(e.pos, std::string_view(e.text).substr(0, e.text.size() - 1),
                                               info(target).type.kind, lhs_val, rhs_val);
                }
                if (next.object) next.object->owner = parent.children;
                const Value old = std::exchange(parent.slots.at(field_idx), std::move(next));
                if (old.object) release(Owned{old.object, parent.children});
                return Value{};
            }
            Value next;
            if (e.text == "=") next = eval_sync(e.args[1], env);
            else next = eval_binary_sync(e, env, std::string_view(e.text).substr(0, e.text.size() - 1), info(target).type.kind);
            Local& local = *env.find(target.text);
            if (next.object && !info(target).type.is_borrowed_value()) {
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
                v.integer = run_checked_int([&] { return eval_i32_scale(v.integer, meta.i32_scale, e.pos); });
                return v;
            }
            if (meta.type.kind == Kind::Int64) {
                v.i64 = run_checked_int([&] { return eval_i64_scale(to_i64(v, source), meta.i64_scale, e.pos); });
                return v;
            }
            if (is_unsigned_integer(source)) {
                const auto value = unsigned_value(v, source);
                if (is_unsigned_integer(meta.type.kind)) return make_unsigned(value, meta.type.kind);
                if (meta.type.kind == Kind::Int16) v.i16 = static_cast<std::int16_t>(value);
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(value);
                if (meta.type.kind == Kind::Char) v.ch = static_cast<std::uint32_t>(value);
                if (meta.type.kind == Kind::Number) v.number = static_cast<double>(value);
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(value);
                return v;
            }
            if (source == Kind::Char) {
                if (meta.type.kind == Kind::UInt32) v.u32 = v.ch;
                if (meta.type.kind == Kind::UInt64 || meta.type.kind == Kind::USize) v.u64 = v.ch;
                return v;
            }
            if (source == Kind::Int8) {
                if (meta.type.kind == Kind::Int16) v.i16 = static_cast<std::int16_t>(v.i8);
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(v.i8);
                if (meta.type.kind == Kind::Number) v.number = static_cast<double>(v.i8);
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(v.i8);
                return v;
            }
            if (source == Kind::Int16) {
                if (meta.type.kind == Kind::Int32) v.integer = static_cast<std::int32_t>(v.i16);
                if (meta.type.kind == Kind::Number) v.number = static_cast<double>(v.i16);
                if (meta.type.kind == Kind::Float32) v.number32 = static_cast<float>(v.i16);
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
    static constexpr int sync_expression_limit = 128;
    int sync_eval_depth_ = 0;
    std::vector<Owned> owned_;   // 모든 활성 영역의 소유권 등록이며, 오래된 것부터 나열한다.
    std::vector<Owned> returns_; // 활성 호출마다: 반환 중인 소유 값이다.
    Value break_value_{};        // 가장 가까운 `loop`로 전파 중인 break 값이다.
    Owned break_owner_{};        // 그 값의 소유 부분이다. 빠져나가는 블록의 정리에서 제외된다.
    int unwinding_ = 0;         // 패닉이 되감기는 동안 0이 아니다.
    int cleanup_calls_ = 0;      // 현재 호출 스택에 있는 소멸자이다.
    std::unordered_map<const Function*, bool> sync_fn_cache_;
    std::vector<std::shared_ptr<coop::Channel>>* channels_ = nullptr;

public:
    void drain_channels(std::vector<std::shared_ptr<coop::Channel>>& channels) {
        for (auto& ch : channels) {
            while (!ch->buffer.empty()) {
                auto item = std::move(ch->buffer.front());
                ch->buffer.pop_front();
                if (item.boxed) {
                    auto val = std::static_pointer_cast<Value>(item.boxed);
                    if (val->object) release(Owned{val->object, val->object->owner});
                }
            }
        }
    }
};

} // namespace

namespace engine_detail {

struct ReplInterpreter::State {
    Interpreter interpreter;
    Interpreter::Env values;

    State(const detail::Analysis& analysis, std::istream& in, std::ostream& out,
          std::ostream& audit, coop::Scheduler& scheduler, bool mask_output)
        : interpreter(analysis, in, out, audit, scheduler, mask_output) {}
};

ReplInterpreter::ReplInterpreter(const detail::Analysis& analysis, std::istream& in, std::ostream& out,
                                 std::ostream& audit, coop::Scheduler& scheduler, bool mask_output)
    : state_(std::make_unique<State>(analysis, in, out, audit, scheduler, mask_output)) {}

ReplInterpreter::~ReplInterpreter() = default;

coop::Routine<int> ReplInterpreter::run_cell(const Statement& cell, std::string& result) {
    return state_->interpreter.run_cell(cell, state_->values, result);
}

void ReplInterpreter::abandon_after_panic() { state_->interpreter.abandon_after_panic(); }
void ReplInterpreter::clear_values() { state_->values.locals.clear(); }
bool ReplInterpreter::has_registrations() const { return state_->interpreter.has_registrations(); }
coop::Routine<int> ReplInterpreter::close_cell_scope() { return state_->interpreter.close_cell_scope(); }

} // namespace engine_detail

// 완전한 정적 검사를 스스로 수행하므로 호출자는 먼저 check()를 호출하면 안 된다.
// 잘못된 프로그램은 어떤 출력도 만들기 전에 거부된다.
namespace {

struct AstFreezeChecker {
    const detail::Analysis& analysis;
    bool repl_mode = false;
    std::unordered_set<const Function*> visited_fns{};
    std::unordered_set<const detail::StructInfo*> visited_structs{};
    std::deque<const Function*> pending_fns{};

    AstFreezeChecker(const detail::Analysis& a, bool repl) : analysis(a), repl_mode(repl) {}

    [[noreturn]] void reject(Position pos, std::string_view feature) const {
        if (repl_mode) {
            throw Diagnostic{
                pos, "E_AST",
                std::string("the frozen AST REPL does not support ") + std::string(feature) +
                    "; run with default `salus repl` (`--engine mir`), `salus run`, or `salus repl --engine native`"};
        }
        throw Diagnostic{
            pos, "E_AST",
            std::string("the frozen AST interpreter does not support ") + std::string(feature) +
                "; run with `--engine mir` (default `salus run`) or `salus build`"};
    }

    void enqueue_fn(const Function* fn) {
        if (fn && visited_fns.insert(fn).second) pending_fns.push_back(fn);
    }

    static bool is_legacy_ast_vec_scalar_or_nominal(const detail::Type& el) {
        const bool scalar = el.kind == detail::Kind::Number || el.kind == detail::Kind::Bool ||
                            engine_detail::widens_to_i64(el.kind) || el.kind == detail::Kind::UInt64 ||
                            el.kind == detail::Kind::USize || el.kind == detail::Kind::Char ||
                            el.kind == detail::Kind::Text;
        const bool nominal = el.kind == detail::Kind::Struct && el.structure &&
                             !el.structure->is_arc() && !el.structure->is_box() &&
                             !el.structure->is_sync() && !el.structure->is_vector() &&
                             !el.structure->is_tuple() && !detail::is_checked_result(el) &&
                             !detail::is_option(el);
        return scalar || nominal;
    }

    static bool is_legacy_ast_vec_element(const detail::Type& el) {
        return is_legacy_ast_vec_scalar_or_nominal(el) || el.kind == detail::Kind::PatientId ||
               (el.kind == detail::Kind::Phi && (!el.element || is_legacy_ast_vec_scalar_or_nominal(*el.element)));
    }

    static bool struct_reaches_target(const detail::Type& type, const detail::StructInfo* target,
                                      std::unordered_set<const detail::StructInfo*>& seen) {
        if (type.element && struct_reaches_target(*type.element, target, seen)) return true;
        if (type.kind != detail::Kind::Struct || !type.structure) return false;
        const detail::StructInfo* info = type.structure;
        if (info == target) return true;
        if (info->is_box() || !seen.insert(info).second) return false;
        for (const auto& field : info->fields) {
            if (struct_reaches_target(field, target, seen)) return true;
        }
        for (const auto& variant : info->variants) {
            for (const auto& field : variant.fields) {
                if (struct_reaches_target(field, target, seen)) return true;
            }
        }
        if (const auto* elem = info->vector_element()) {
            if (struct_reaches_target(*elem, target, seen)) return true;
        }
        if (const auto* payload = info->sync_payload()) {
            if (struct_reaches_target(*payload, target, seen)) return true;
        }
        if (const auto* aliased = info->aliased_type()) {
            if (struct_reaches_target(*aliased, target, seen)) return true;
        }
        return false;
    }

    static bool struct_is_recursive(const detail::StructInfo* root) {
        if (!root || root->is_box()) return false;
        std::unordered_set<const detail::StructInfo*> seen;
        for (const auto& field : root->fields) {
            if (struct_reaches_target(field, root, seen)) return true;
        }
        for (const auto& variant : root->variants) {
            for (const auto& field : variant.fields) {
                if (struct_reaches_target(field, root, seen)) return true;
            }
        }
        if (const auto* elem = root->vector_element()) {
            if (struct_reaches_target(*elem, root, seen)) return true;
        }
        return false;
    }

    std::optional<std::string_view> unsupported_type_feature(const detail::Type& type) {
        if (type.kind == detail::Kind::RawPtr) return "raw pointer types (`*const T` / `*mut T`)";
        if (type.kind == detail::Kind::Secret) return "pinned secrets (`Secret<T>`)";
        if (type.type_id.valid()) {
            if (const detail::TypeNode* node = analysis.types.get(type.type_id)) {
                if (node->ctor == detail::TypeCtor::RawPtr) return "raw pointer types (`*const T` / `*mut T`)";
                if (node->ctor == detail::TypeCtor::BuiltinWrapper) {
                    if (node->wrapper == detail::BuiltinWrapperKind::Box) return "heap indirection (`Box<T>`)";
                    if (node->wrapper == detail::BuiltinWrapperKind::Secret) return "pinned secrets (`Secret<T>`)";
                }
            }
        }
        if (type.element) {
            if (const auto feat = unsupported_type_feature(*type.element)) return feat;
        }
        if (type.fn_sig) {
            for (const auto& param : type.fn_sig->params) {
                if (const auto feat = unsupported_type_feature(param)) return feat;
            }
            if (const auto feat = unsupported_type_feature(type.fn_sig->result)) return feat;
        }
        if (type.closure) enqueue_fn(&type.closure->body);
        if (type.structure && visited_structs.insert(type.structure).second) {
            const detail::StructInfo& info = *type.structure;
            if (info.is_box()) return "heap indirection (`Box<T>`)";
            for (const auto& field : info.fields) {
                if (const auto feat = unsupported_type_feature(field)) return feat;
            }
            for (const auto& variant : info.variants) {
                for (const auto& field : variant.fields) {
                    if (const auto feat = unsupported_type_feature(field)) return feat;
                }
            }
            if (const auto* elem = info.vector_element()) {
                if (const auto feat = unsupported_type_feature(*elem)) return feat;
                if (!is_legacy_ast_vec_element(*elem)) return "nested `Vec<T>` compositions";
            }
            if (const auto* payload = info.sync_payload()) {
                if (const auto feat = unsupported_type_feature(*payload)) return feat;
            }
            if (const auto* aliased = info.aliased_type()) {
                if (const auto feat = unsupported_type_feature(*aliased)) return feat;
            }
            for (const auto& arg : info.all_type_arguments()) {
                if (const auto feat = unsupported_type_feature(arg)) return feat;
            }
            if (struct_is_recursive(&info)) return "recursive container types";
            if (const auto* future = info.owned_future()) enqueue_fn(&future->body);
            enqueue_fn(info.effective_destructor());
            for (const Function* dtor : info.destructors) enqueue_fn(dtor);
        }
        return std::nullopt;
    }

    void check_type(const detail::Type& type, Position pos) {
        if (const auto feat = unsupported_type_feature(type)) reject(pos, *feat);
    }

    void check_pattern(const Pattern& pat) {
        if (const auto it = analysis.patterns.find(&pat); it != analysis.patterns.end()) {
            for (const auto& binding : it->second.bindings) check_type(binding.type, pat.pos);
            if (it->second.variant) {
                for (const auto& field : it->second.variant->fields) check_type(field, pat.pos);
            }
            if (it->second.tuple) {
                for (const auto& field : it->second.tuple->fields) check_type(field, pat.pos);
            }
        }
        for (const auto& field : pat.fields) check_pattern(field.pattern);
    }

    void check_expr(const Expr& e) {
        if (e.kind == Expr::Kind::CodeLiteral && e.text == "include_data") {
            reject(e.pos, "manifest-pinned compile-time data macro (`include_data!`, `CL-40`)");
        }
        if (const auto it = analysis.exprs.find(&e); it != analysis.exprs.end()) {
            const detail::ExprInfo& info = it->second;
            if (info.builtin == detail::Builtin::BoxNew || info.method == detail::Method::BoxClone) {
                reject(e.pos, "heap indirection (`Box<T>`)");
            }
            if (info.builtin == detail::Builtin::PtrFromRef || info.builtin == detail::Builtin::PtrFromMut ||
                info.builtin == detail::Builtin::PtrNull || info.builtin == detail::Builtin::PtrNullMut ||
                info.method == detail::Method::PtrIsNull || info.method == detail::Method::PtrCast) {
                reject(e.pos, "raw pointer types (`*const T` / `*mut T`)");
            }
            if (info.builtin == detail::Builtin::SliceFromRawParts ||
                info.builtin == detail::Builtin::SliceFromRawPartsMut) {
                reject(e.pos, "raw pointer slice bridging (`slice::from_raw_parts`)");
            }
            if (info.builtin == detail::Builtin::SecretNew ||
                info.method == detail::Method::SecretCtEq ||
                info.method == detail::Method::SecretByteLen ||
                info.method == detail::Method::SecretIsEmpty ||
                info.method == detail::Method::SecretTryMlock) {
                reject(e.pos, "pinned secrets (`Secret<T>`)");
            }
            if (info.builtin == detail::Builtin::PatientIdNew ||
                info.builtin == detail::Builtin::PatientIdFromPhi ||
                info.method == detail::Method::PatientIdMatches ||
                info.method == detail::Method::PatientIdIsEmpty) {
                reject(e.pos, "normalized `PatientId` operations");
            }
            if (info.builtin == detail::Builtin::PhiAggregateCount ||
                info.builtin == detail::Builtin::PhiAggregateSumI32) {
                reject(e.pos, "cohort `Phi` aggregation (`CL-72`)");
            }
            if (info.method == detail::Method::CodeAsStr) {
                reject(e.pos, "terminology `Code::as_str()`");
            }
            if (info.method == detail::Method::CheckedDiv) {
                reject(e.pos, "numeric `.checked_div()` (`03 3.3`)");
            }
            if (info.temp_array_slice) {
                reject(e.pos, "temporary array-literal slice borrows (`&[...]`)");
            }
            if (info.method == detail::Method::Spawn && e.args.size() >= 2) {
                if (const auto cit = analysis.exprs.find(&e.args[1]);
                    cit != analysis.exprs.end() && cit->second.callee != nullptr) {
                    const auto& sig = analysis.signatures.at(cit->second.callee);
                    for (const auto& pt : sig.params) {
                        if (pt.is_borrowed_value() || pt.is_str_ref()) {
                            reject(e.pos, "scoped child-task outer shared borrows (`CL-15`)");
                        }
                    }
                }
            }
            check_type(info.type, e.pos);
            enqueue_fn(info.callee);
            enqueue_fn(info.secondary_callee);
            if (info.closure) enqueue_fn(&info.closure->body);
            for (const auto& [_, def_fn] : info.default_arguments) enqueue_fn(def_fn);
        }
        for (const Expr& arg : e.args) check_expr(arg);
        for (const MatchArm& arm : e.arms) {
            for (const Pattern& pat : arm.patterns) check_pattern(pat);
        }
        for (const Statement& st : e.body) check_stmt(st);
    }

    void check_stmt(const Statement& st) {
        if (const auto it = analysis.locals.find(&st); it != analysis.locals.end()) {
            check_type(it->second, st.pos);
        }
        for (const Pattern& pat : st.patterns) check_pattern(pat);
        for (const Expr& val : st.values) check_expr(val);
    }

    void check_function(const Function& fn) {
        if (!fn.fn_bound_args.empty()) {
            reject(fn.pos, "parameterized `Fn<...>` callback bounds");
        }
        if (const auto it = analysis.signatures.find(&fn); it != analysis.signatures.end()) {
            for (std::size_t i = 0; i < it->second.params.size(); ++i) {
                const Position ppos = (i < fn.params.size() && fn.params[i].pos.line > 0)
                    ? fn.params[i].pos : fn.pos;
                check_type(it->second.params[i], ppos);
            }
            const Position rpos = fn.result.pos.line > 0 ? fn.result.pos : fn.pos;
            check_type(it->second.result, rpos);
        }
        for (const Contract& contract : fn.contracts) check_expr(contract.predicate);
        for (const Statement& st : fn.body) check_stmt(st);
    }

    void drain() {
        while (!pending_fns.empty()) {
            const Function* fn = pending_fns.front();
            pending_fns.pop_front();
            check_function(*fn);
        }
    }
};

} // namespace

void detail::check_ast_program_supported(const Analysis& analysis) {
    if (!analysis.main) return;
    AstFreezeChecker checker{analysis, false};
    checker.enqueue_fn(analysis.main);
    checker.drain();
}

void detail::check_ast_repl_cell_supported(const Analysis& analysis, const Statement& cell) {
    AstFreezeChecker checker{analysis, true};
    checker.check_stmt(cell);
    checker.drain();
}

void execute(const Program& checked_program, std::ostream& out, std::ostream& audit,
             RunOptions options) {
    detail::execute_checked(detail::analyze(checked_program), out, audit, options);
}

EntryOutcome detail::execute_checked(const Analysis& analysis, std::ostream& out, std::ostream& audit,
                                     const RunOptions& options) {
    check_ast_program_supported(analysis);
    if (analysis.live_io && (options.tape || options.choices))
        fail(analysis.main->pos, "E_RUNTIME", "binary I/O is unavailable in recording, replay or schedule exploration");
    coop::Scheduler scheduler(options);
    std::vector<std::shared_ptr<coop::Channel>> channels;
    const Function& main = *analysis.main;
    auto& in = options.input ? *options.input : std::cin;
    const int result = scheduler.run(
        Interpreter::task(analysis, in, out, audit, scheduler, main, {}, main.pos, false, &channels), main.pos);
    Interpreter cleanup(analysis, in, out, audit, scheduler, false, &channels);
    cleanup.drain_channels(channels);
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
