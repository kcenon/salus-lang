// Salus MIR에서 LLVM 16 이상이 읽을 수 있는 텍스트 IR을 생성한다. 포인터는 불투명 포인터로 표현한다.
//
// 모든 MIR 슬롯은 진입 블록의 alloca가 되고, 점프 대상이거나 종결자 뒤에 오는
// 모든 MIR 명령어는 `pcN`이라는 이름의 기본 블록을 시작한다.
// 런타임 검사는 C ABI 런타임을 통해 보고하는 작은 실패 블록으로 분기한다.
// 명령 적중이나 실행 결과의 추적을 요청했을 때만
// 해당 관찰 함수를 선언하고 호출 코드를 생성한다.
//
// 복사 배열은 불투명한 참조 카운트 런타임 핸들(`ptr`)이다. 모든
// 복사 배열 프레임 슬롯은 카운트된 참조 하나(또는 null)를 소유한다. 생성자와
// 배열을 반환하는 호출은 소유한 참조를 대상에 넘겨주며,
// 슬롯이나 셀에서 읽은 값은 빌린 것이므로 저장하기 전에 retain한다.
// 복사 배열 슬롯이 있는 함수는 공유 `exit` 블록을 통해 반환하며, 이 블록은
// (retain된) 반환 값을 저장한 뒤 모든 프레임 참조를
// 해제한다.
//
// 구조체를 선언한 모듈에서는 구조체와 이를 원소로 포함하는 배열이 이동 전용 소유 객체다.
// 이 객체는 salus_owned_* ABI를 사용하며, salus_raise는 Salus 패닉을 C++ 예외로 전달한다.
// 자원을 보유한 함수에서 예외 가능성이 있는 호출은 `invoke`로 내린다.
// 각 호출의 예외 경로는 같은 정리 블록으로 이어진다.
// 여기서 살아 있는 소유자를 할당 역순으로 해제하며, 보호 중인 결과값은 마지막에 해제한다.
// 이어서 복사 가능한 배열을 해제한 뒤 예외 전파를 재개한다.
// 스칼라만 사용하는 모듈은 기존 salus_fail 경로를 사용한다.
//
// 협력 스케줄러(module.tasks)를 사용하는 모듈도 예외 기반 패닉 경로를
// 택한다. 채널과 태스크 스코프는 C ABI 런타임이 관리하는 세션 범위의
// 불투명 i32 핸들이다. 각 spawn 대상은 부모가 저장한 타입 있는 인수를 풀어
// 깊이 1에서 하향된 대상을 호출하는 콜백 `void (ptr box)` 하나를 받는다.
// 이어서 네이티브 진입점은 매개변수 없는 루트 썽크를 salus_tasks_main에
// 넘기며, salus_tasks_main은 스케줄, 태스크 적중 훅과 최종 결과 훅을
// 소유한다.
//
// 시간 제한 스코프, 가상 시계와 원자 셀(불투명 i32 핸들)은 일반 C ABI
// 호출이다. 공유 스케줄러가 이들의 적중을 기록하고 seq_cst 순서를
// 제공한다. 만료와 취소 폴링은 예외를 던지지 않으며, 설정되어 있으면 대상으로
// 분기하고 그렇지 않으면 새 블록에서 계속한다. CancelReturn은
// 프레임의 복사 배열을 해제하고 일반 반환 적중 없이 0 값을
// 반환한다.
//
// 공간 점은 insertvalue/extractvalue로 만들고 읽는 인라인 `[3 x double]`
// 값(24바이트, 정렬 8)이다. 아핀 변환은 상태 없는 i1 표지(항상 false)다.
// 거리는 C ABI salus_hypot3을 호출한다.
//
// Text, Phi, PatientId 값은 런타임 텍스트 헤더를 가리키는 `ptr` 핸들이다.
// 헤더 구조는 { i64 references, ptr bytes, i64 size }다.
// 문자열 리터럴의 상수 헤더는 공유 바이트 배열을 가리키며 references = 0으로 수명 제한이 없음을 표시한다.
// 검사를 마친 f-문자열(Op::Format)을 사용하는 모듈은 참조 횟수를 세는 동적 텍스트도 다룬다.
// 이 모듈에서는 패닉을 예외로 전달한다. 텍스트 프레임 슬롯의 수명 규칙은 복사 가능한 배열과 같다.
// 슬롯을 null로 초기화하고 빌린 값을 저장할 때 참조를 하나 얻는다.
// 함수 종료, 취소, 예외 처리 때 참조를 놓는다. 다른 모듈은 수명 제한이 없는 리터럴을 빌려 사용하므로
// 텍스트 참조 횟수를 조정할 필요가 없다.
// 포맷 결과는 salus_format_new와 salus_format_append로 만든다.
// 각 피연산자에 대해 검사한 슬롯 주소와 정적으로 결정한 표시 종류를 함께 전달한다.
// 조립 중인 텍스트를 프레임 슬롯에 두므로 예외가 발생해도 정리된다.
//
// 텍스트 내장 함수 io::read_line과 text::field도 소유된 동적 텍스트를
// 만들므로 Op::Format과 같은 계수 텍스트 규율을 활성화한다. 이들의
// 피연산자는 정확히 str 슬롯이며(보호 텍스트는 절대 허용하지 않는다), 왼쪽에서
// 오른쪽으로 로드되어 C ABI 호출 동안 빌려진다. read_line은
// 실패 시 null을 반환하고 호출 지점이 런타임 패닉을 일으킨다.

#include "mir.hpp"
#include "mir_verify.hpp"
#include "live_io.hpp"
#include "mir_llvm_support.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "schedule_path.hpp"
#include "replay_fingerprint.hpp"
#include "native_cell.hpp"
#include "units.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::mir {

namespace {

using namespace llvm_detail;

constexpr std::size_t kIndirectUnboxedThreshold = 64u;

struct UnboxedStructLayout {
    bool eligible = false;
    bool needs_drop = false;
    std::size_t live_flag_index = none;
    std::size_t size = 0;
    std::size_t align = 1;
    std::string llvm_type;
    std::vector<std::string> variant_types;
    bool is_enum = false;
    bool repr_c = false;
};

struct UnboxedArrayLayout {
    bool eligible = false;
    bool needs_drop = false;
    std::size_t size = 0;
    std::size_t align = 1;
    std::string llvm_type;
};

struct UnboxedInfo {
    std::vector<UnboxedStructLayout> structs;
    std::vector<UnboxedArrayLayout> arrays;
    std::vector<std::string> repr_c_structs;
    std::vector<std::string> repr_c_arrays;
    bool has_boxed_struct = false;
    bool has_unboxed_drop = false;

    bool is_unboxed_struct(Type t) const {
        return t.kind == Type::Struct && t.shape < structs.size() && structs[t.shape].eligible;
    }
    bool is_unboxed_array(Type t) const {
        return t.kind == Type::Array && t.shape < arrays.size() && arrays[t.shape].eligible;
    }
    bool is_unboxed(Type t) const {
        return is_unboxed_struct(t) || is_unboxed_array(t);
    }
    bool type_needs_drop(Type t) const {
        if (is_unboxed_struct(t)) return structs[t.shape].needs_drop;
        if (is_unboxed_array(t)) return arrays[t.shape].needs_drop;
        return false;
    }
    std::size_t size_of(Type t) const {
        if (is_unboxed_struct(t)) return structs[t.shape].size;
        if (is_unboxed_array(t)) return arrays[t.shape].size;
        return 0;
    }
    std::string val_type(Type t) const {
        if (is_unboxed_struct(t)) return structs[t.shape].llvm_type;
        if (is_unboxed_array(t)) return arrays[t.shape].llvm_type;
        return llvm_type(t);
    }
};

struct UnboxedDropUse {
    mutable std::set<std::size_t> drop_structs;
    mutable std::set<std::size_t> drop_arrays;
    mutable std::set<std::size_t> clear_structs;
    mutable std::set<std::size_t> clear_arrays;

    std::string record_drop(const UnboxedInfo& unboxed, Type t) const {
        if (unboxed.is_unboxed_struct(t)) {
            drop_structs.insert(t.shape);
            return "@salus.drop.s" + std::to_string(t.shape);
        }
        if (unboxed.is_unboxed_array(t)) {
            drop_arrays.insert(t.shape);
            return "@salus.drop.a" + std::to_string(t.shape);
        }
        invalid("expected unboxed drop target");
    }

    std::string record_clear(const UnboxedInfo& unboxed, Type t) const {
        if (unboxed.is_unboxed_struct(t)) {
            clear_structs.insert(t.shape);
            return "@salus.clear.s" + std::to_string(t.shape);
        }
        if (unboxed.is_unboxed_array(t)) {
            clear_arrays.insert(t.shape);
            return "@salus.clear.a" + std::to_string(t.shape);
        }
        invalid("expected unboxed clear target");
    }
};

struct Context {
    const Module& module;
    std::string_view source;
    bool hits;
    bool owning; // boxed struct, unboxed RAII drop, task runtime, live_io, or dynamic text requires unwind/drop runtime
    bool dynamic_text;
    ConstantPool& pool;
    RuntimeUse& runtime;
    const std::vector<bool>& ahead_kernels;
    const std::vector<bool>& suspendable;
    const UnboxedInfo& unboxed;
    const UnboxedDropUse& unboxed_uses;
    // LLVM 함수 속성은 선택적 personality 절보다 앞에 온다.
    std::string_view attributes;
    bool repl = false;
    bool skip_identity_finite_check = false;
    bool release = false;
    bool anti_attach = false;
    DwarfBuilder* dwarf = nullptr;
    bool c_abi_ext = true;

    // 실행 오류를 보고할 파일 경로다. 가져온 모듈의 위치는 그 모듈의 경로로 보고한다.
    std::string_view source_of(Position pos) const {
        const std::string_view raw =
            pos.file != 0 && pos.file < module.sources.size() ? std::string_view(module.sources[pos.file]) : source;
        if (!release) return raw;
        const std::size_t sep = raw.find_last_of("/\\");
        return sep == std::string_view::npos ? raw : raw.substr(sep + 1);
    }

    // 다중 파일 모듈은 태스크 런타임과 --trace-mir 적중에 경로 표의 파일 번호를 함께 넘긴다. 산술 패닉은
    // 파일 경로 문자열을 직접 넘긴다(source_of).
    bool located() const { return !module.sources.empty(); }

    // 경로 표의 파일 번호다. 표 밖의 번호는 생성되지 않지만 시작 소스로 본다.
    std::uint32_t file_of(Position pos) const { return pos.file < module.sources.size() ? pos.file : 0; }

    std::string task_entry(const char* callee) const {
        return located() ? std::string(callee) + "_at" : std::string(callee);
    }

    std::string task_position(Position pos) const {
        if (!located()) return position_args(pos);
        return "i32 " + std::to_string(file_of(pos)) + ", " + position_args(pos);
    }
};

// 사용자 소멸자는 이중 패닉 시 프로세스를 정지시킬 수 있다. 그 호출 체인 전체를
// 논리적 차례가 올 때까지 미룬다. drop이 없는 작업 커널과 그 보조 함수만 폴링이 필요하다.
std::vector<bool> ahead_kernels(const Module& module, std::vector<Index> job_targets) {
    const auto count = module.functions.size();
    std::vector<bool> eligible(count, false);
    if (job_targets.empty()) return eligible;
    std::vector<std::vector<Index>> callers(count);
    std::vector<bool> ordered(count, false);
    std::vector<Index> work;
    for (Index i = 0; i < count; ++i) {
        const auto& fn = module.functions[i];
        bool indirect = false;
        for (const auto& ins : fn.code) {
            if (ins.op == Op::Call) callers.at(ins.target).push_back(i);
            else if (ins.op == Op::CallIndirect) indirect = true;
        }
        if (indirect || std::any_of(fn.slots.begin(), fn.slots.end(), [&](Type type) { return module.owns(type); })) {
            ordered[i] = true;
            work.push_back(i);
        }
    }
    while (!work.empty()) {
        const auto id = work.back();
        work.pop_back();
        for (auto caller : callers[id]) {
            if (ordered[caller]) continue;
            ordered[caller] = true;
            work.push_back(caller);
        }
    }
    while (!job_targets.empty()) {
        const auto id = job_targets.back();
        job_targets.pop_back();
        if (ordered.at(id) || eligible[id]) continue;
        eligible[id] = true;
        for (const auto& ins : module.functions[id].code)
            if (ins.op == Op::Call) job_targets.push_back(ins.target);
    }
    return eligible;
}

bool is_coro_suspending_op(const Instruction& ins) {
    switch (ins.op) {
    case Op::Send:
    case Op::Receive:
    case Op::ScopeJoin:
    case Op::ScopeClose:
    case Op::Spawn:
    case Op::SpawnJob:
    case Op::NextJob:
    case Op::SleepUntil:
    case Op::AtomicLoad:
    case Op::AtomicStore:
    case Op::Supervise:
        return true;
    case Op::LiveIo:
        return live_io::is_async_socket_op(static_cast<live_io::Op>(ins.integer));
    default:
        return false;
    }
}

void analyze_coroutines(const Module& module, bool repl,
                        std::vector<bool>& suspendable,
                        std::vector<bool>& needs_sync) {
    const std::size_t count = module.functions.size();
    if (!module.tasks || repl) {
        suspendable.assign(count, false);
        needs_sync.assign(count, true);
        return;
    }
    std::vector<bool> is_destructor(count, false);
    for (Index i = 0; i < count; ++i) {
        if (module.functions[i].name.starts_with('~')) is_destructor[i] = true;
    }
    for (const auto& s : module.structures) {
        if (s.destructor != none && s.destructor < count) is_destructor[s.destructor] = true;
    }

    suspendable.assign(count, false);
    std::vector<std::vector<Index>> callers(count);
    std::vector<Index> work;
    auto mark_suspendable = [&](Index fn_idx) {
        if (fn_idx < count && !is_destructor[fn_idx] && !suspendable[fn_idx]) {
            suspendable[fn_idx] = true;
            work.push_back(fn_idx);
        }
    };
    if (module.entry < count) mark_suspendable(module.entry);
    for (Index i = 0; i < count; ++i) {
        const Function& fn = module.functions[i];
        if (fn.is_async) mark_suspendable(i);
        for (const Instruction& ins : fn.code) {
            if (ins.op == Op::Call && ins.target < count) {
                callers[ins.target].push_back(i);
            }
            if ((ins.op == Op::Spawn || ins.op == Op::SpawnJob || ins.op == Op::Supervise) && ins.target < count) {
                mark_suspendable(ins.target);
            }
            if (is_coro_suspending_op(ins)) {
                mark_suspendable(i);
            }
        }
    }
    while (!work.empty()) {
        const Index cur = work.back();
        work.pop_back();
        for (Index caller : callers[cur]) {
            mark_suspendable(caller);
        }
    }

    needs_sync.assign(count, false);
    std::vector<Index> sync_work;
    auto mark_sync = [&](Index fn_idx) {
        if (fn_idx < count && !needs_sync[fn_idx]) {
            needs_sync[fn_idx] = true;
            sync_work.push_back(fn_idx);
        }
    };
    for (Index i = 0; i < count; ++i) {
        if (is_destructor[i] || !suspendable[i]) mark_sync(i);
        for (const Instruction& ins : module.functions[i].code) {
            if (ins.op == Op::SpawnJob && ins.target < count) mark_sync(ins.target);
            if (ins.op == Op::Supervise && ins.secondary_target < count) mark_sync(ins.secondary_target);
            if (ins.op == Op::FnRef && ins.target < count) mark_sync(ins.target);
        }
    }
    while (!sync_work.empty()) {
        const Index cur = sync_work.back();
        sync_work.pop_back();
        for (const Instruction& ins : module.functions[cur].code) {
            if ((ins.op == Op::Call || ins.op == Op::FnRef) && ins.target < count) {
                mark_sync(ins.target);
            }
        }
    }
}

const ArrayShape& shape_of(const Module& module, Type type) {
    if (!is_array(type)) {
        invalid("expected an array type");
    }
    if (type.shape >= module.arrays.size()) {
        invalid("array shape index out of range");
    }
    const ArrayShape& shape = module.arrays[type.shape];
    if (shape.length < 0) {
        invalid("negative array length");
    }
    if (shape.element.kind == Type::Unit) {
        invalid("array of unit elements");
    }
    return shape;
}

const StructShape& structure_of(const Module& module, Type type) {
    if (type.kind != Type::Struct) {
        invalid("expected a struct type");
    }
    if (type.shape >= module.structures.size()) {
        invalid("struct shape index out of range");
    }
    return module.structures[type.shape];
}

std::size_t align_up(std::size_t offset, std::size_t alignment) {
    return (offset + alignment - 1) & ~(alignment - 1);
}

UnboxedInfo compute_unboxed_info(const Module& module, bool repl, bool dynamic_text, bool hits) {
    UnboxedInfo info;
    const std::size_t ns = module.structures.size();
    const std::size_t na = module.arrays.size();
    info.structs.resize(ns);
    info.arrays.resize(na);
    if (repl) {
        info.has_boxed_struct = !module.structures.empty();
        return info;
    }

    std::vector<bool> struct_ok(ns, true);
    std::vector<bool> array_ok(na, true);
    for (std::size_t s = 0; s < ns; ++s) {
        const auto& sh = module.structures[s];
        // Keep ~T() structs boxed when --trace-mir hits are requested so mir.drop.* hit hooks run.
        if (sh.opaque_resource || sh.vector_element || sh.is_arc || sh.is_box ||
            sh.sync_kind != StructShape::SyncKind::None || (hits && sh.destructor != none)) {
            struct_ok[s] = false;
        }
    }
    for (std::size_t a = 0; a < na; ++a) {
        if (module.arrays[a].length <= 0) {
            array_ok[a] = false;
        }
    }
    for (const auto& fn : module.functions) {
        for (const auto& ins : fn.code) {
            if (ins.op == Op::CellAddress && ins.target != none && !ins.args.empty()) {
                const Index s = ins.args.at(0);
                if (s < fn.slots.size() && fn.slots[s].kind == Type::Struct && fn.slots[s].shape < ns) {
                    struct_ok[fn.slots[s].shape] = false;
                }
            }
            if ((ins.op == Op::Spawn || ins.op == Op::SpawnJob || ins.op == Op::Supervise) &&
                ins.target < module.functions.size()) {
                const auto& callee = module.functions[ins.target];
                for (Index p = 0; p < callee.parameters && p < callee.slots.size(); ++p) {
                    if (is_array(callee.slots[p]) && callee.slots[p].shape < na) {
                        array_ok[callee.slots[p].shape] = false;
                    }
                }
            }
        }
    }

    // Reject any cyclic types across StructShape and ArrayShape via 3-color DFS.
    std::vector<int> struct_color(ns, 0);
    std::vector<int> array_color(na, 0);
    auto check_cycles = [&](auto& self, Type t) -> void {
        if (t.kind == Type::Struct && t.shape < ns) {
            const std::size_t s = t.shape;
            if (struct_color[s] == 2) return;
            if (struct_color[s] == 1) {
                struct_ok[s] = false;
                return;
            }
            struct_color[s] = 1;
            const auto& sh = module.structures[s];
            for (const Type f : sh.fields) self(self, f);
            for (const auto& v : sh.variants) {
                for (const Type f : v) self(self, f);
            }
            if (sh.vector_element) self(self, *sh.vector_element);
            struct_color[s] = 2;
        } else if (t.kind == Type::Array && t.shape < na) {
            const std::size_t a = t.shape;
            if (array_color[a] == 2) return;
            if (array_color[a] == 1) {
                array_ok[a] = false;
                return;
            }
            array_color[a] = 1;
            self(self, module.arrays[a].element);
            array_color[a] = 2;
        }
    };
    for (std::size_t s = 0; s < ns; ++s) check_cycles(check_cycles, Type{Type::Struct, s});
    for (std::size_t a = 0; a < na; ++a) check_cycles(check_cycles, Type{Type::Array, a});

    // Arrays inside #[repr(C)] structs allow a larger 4096-byte unboxed array cap.
    std::vector<bool> repr_c_array(na, false);
    auto mark_repr_c_arrays = [&](auto& self, Type t) -> void {
        if (t.kind == Type::Array && t.shape < na) {
            if (!repr_c_array[t.shape]) {
                repr_c_array[t.shape] = true;
                self(self, module.arrays[t.shape].element);
            }
        } else if (t.kind == Type::Struct && t.shape < ns && module.structures[t.shape].repr_c) {
            for (const Type f : module.structures[t.shape].fields) self(self, f);
        }
    };
    for (std::size_t s = 0; s < ns; ++s) {
        if (module.structures[s].repr_c) mark_repr_c_arrays(mark_repr_c_arrays, Type{Type::Struct, s});
    }
    std::vector<bool> raw_ptr_struct(ns, false);
    std::vector<bool> raw_ptr_array(na, false);
    auto mark_raw_ptr_types = [&](auto& self, Type t) -> void {
        if (t.kind == Type::Struct && t.shape < ns) {
            if (!raw_ptr_struct[t.shape]) {
                raw_ptr_struct[t.shape] = true;
                for (const Type f : module.structures[t.shape].fields) self(self, f);
            }
        } else if (t.kind == Type::Array && t.shape < na) {
            if (!raw_ptr_array[t.shape]) {
                raw_ptr_array[t.shape] = true;
                self(self, module.arrays[t.shape].element);
            }
        }
    };
    for (const auto& fn : module.functions) {
        bool uses_raw_ptr = false;
        for (const auto& ins : fn.code) {
            if (ins.op == Op::RawPtrFromRef) {
                uses_raw_ptr = true;
                if (!ins.args.empty() && ins.args[0] < fn.slots.size()) {
                    const Type s = fn.slots[ins.args[0]];
                    if (s.kind == Type::Ref && s.shape < module.refs.size())
                        mark_raw_ptr_types(mark_raw_ptr_types, module.refs[s.shape].element);
                    else mark_raw_ptr_types(mark_raw_ptr_types, s);
                }
            } else if (ins.op == Op::RawPtrRead) {
                uses_raw_ptr = true;
                if (ins.dst != none && ins.dst < fn.slots.size())
                    mark_raw_ptr_types(mark_raw_ptr_types, fn.slots[ins.dst]);
            } else if (ins.op == Op::RawPtrWrite) {
                uses_raw_ptr = true;
                if (ins.args.size() >= 2 && ins.args[1] < fn.slots.size())
                    mark_raw_ptr_types(mark_raw_ptr_types, fn.slots[ins.args[1]]);
            } else if (ins.op == Op::SliceFromRawParts) {
                uses_raw_ptr = true;
                if (ins.dst != none && ins.dst < fn.slots.size()) {
                    const Type s = fn.slots[ins.dst];
                    if (s.kind == Type::Slice && s.shape < module.slices.size())
                        mark_raw_ptr_types(mark_raw_ptr_types, module.slices[s.shape].element);
                }
            }
        }
        if (uses_raw_ptr) {
            for (const auto& ins : fn.code) {
                if ((ins.op == Op::RefIndex || ins.op == Op::MakeSlice) &&
                    !ins.args.empty() && ins.args[0] < fn.slots.size()) {
                    Type seq_t = fn.slots[ins.args[0]];
                    if (seq_t.kind == Type::Ref && seq_t.shape < module.refs.size())
                        seq_t = module.refs[seq_t.shape].element;
                    if (seq_t.kind == Type::Array) mark_raw_ptr_types(mark_raw_ptr_types, seq_t);
                }
            }
        }
    }

    auto leaf_layout = [&](Type t, bool bool_as_i8, std::size_t& sz, std::size_t& al, std::string& ty) -> bool {
        switch (t.kind) {
        case Type::I8: case Type::U8:
            sz = 1; al = 1; ty = "i8"; return true;
        case Type::Bool:
            sz = 1; al = 1; ty = bool_as_i8 ? "i8" : "i1"; return true;
        case Type::I16: case Type::U16:
            sz = 2; al = 2; ty = "i16"; return true;
        case Type::I32: case Type::U32: case Type::Char: case Type::Channel: case Type::TaskScope: case Type::Atomic:
            sz = 4; al = 4; ty = "i32"; return true;
        case Type::F32:
            sz = 4; al = 4; ty = "float"; return true;
        case Type::I64: case Type::U64: case Type::USize: case Type::CellRef: case Type::RawPtr:
        case Type::Ref: case Type::FnPtr:
            sz = 8; al = 8; ty = "i64";
            if (t.kind == Type::CellRef || t.kind == Type::RawPtr || t.kind == Type::Ref || t.kind == Type::FnPtr)
                ty = "ptr";
            return true;
        case Type::F64:
            sz = 8; al = 8; ty = "double"; return true;
        case Type::Text: case Type::Phi: case Type::PatientId:
            if (dynamic_text) return false;
            sz = 8; al = 8; ty = "ptr"; return true;
        case Type::PointLps: case Type::PointRas: case Type::PointSpace:
            sz = 24; al = 8; ty = std::string(kPointType); return true;
        case Type::AffineLpsRas: case Type::AffineRasLps:
            sz = 1; al = 1; ty = bool_as_i8 ? "i8" : "i1"; return true;
        case Type::Range:
            sz = 24; al = 8; ty = "[3 x i64]"; return true;
        case Type::Slice:
            sz = 16; al = 8; ty = "{ ptr, i32, i32 }"; return true;
        default:
            return false;
        }
    };

    bool changed = true;
    while (changed) {
        changed = false;
        // Recompute iteratively because struct and array eligibility depend on each other's layout and size.
        auto type_layout = [&](Type t, bool bool_as_i8, std::size_t& sz, std::size_t& al, std::string& ty) -> bool {
            if (t.kind == Type::Struct) {
                if (t.shape >= ns || !struct_ok[t.shape] || info.structs[t.shape].llvm_type.empty()) return false;
                sz = info.structs[t.shape].size;
                al = info.structs[t.shape].align;
                ty = info.structs[t.shape].llvm_type;
                return true;
            }
            if (t.kind == Type::Array) {
                if (t.shape >= na || !array_ok[t.shape] || info.arrays[t.shape].llvm_type.empty()) return false;
                sz = info.arrays[t.shape].size;
                al = info.arrays[t.shape].align;
                ty = info.arrays[t.shape].llvm_type;
                return true;
            }
            return leaf_layout(t, bool_as_i8, sz, al, ty);
        };

        auto leaf_needs_drop = [](Type) -> bool { return false; };
        auto elem_needs_drop = [&](Type t) -> bool {
            if (t.kind == Type::Struct) {
                return t.shape < ns && struct_ok[t.shape] && info.structs[t.shape].needs_drop;
            }
            if (t.kind == Type::Array) {
                return t.shape < na && array_ok[t.shape] && info.arrays[t.shape].needs_drop;
            }
            return leaf_needs_drop(t);
        };

        for (std::size_t s = 0; s < ns; ++s) {
            info.structs[s].llvm_type.clear();
            info.structs[s].needs_drop = false;
            info.structs[s].live_flag_index = none;
        }
        for (std::size_t a = 0; a < na; ++a) {
            info.arrays[a].llvm_type.clear();
            info.arrays[a].needs_drop = false;
        }

        // Several passes propagate bottom-up topological layout through nested unboxed types.
        for (std::size_t pass = 0; pass < ns + na + 1; ++pass) {
            bool progress = false;
            for (std::size_t s = 0; s < ns; ++s) {
                if (!struct_ok[s] || !info.structs[s].llvm_type.empty()) continue;
                const auto& sh = module.structures[s];
                UnboxedStructLayout layout;
                layout.repr_c = sh.repr_c;
                if (sh.variants.empty()) {
                    if (sh.fields.empty()) {
                        layout.size = 1;
                        layout.align = 1;
                        layout.llvm_type = "{ i8 }";
                        if (sh.destructor != none) {
                            layout.live_flag_index = 0;
                            layout.needs_drop = true;
                        }
                        layout.eligible = true;
                    } else {
                        std::size_t off = 0;
                        std::size_t max_a = 1;
                        std::string fields_str = "{ ";
                        bool ok = true;
                        bool waiting = false;
                        bool field_needs_drop = false;
                        for (std::size_t i = 0; i < sh.fields.size(); ++i) {
                            const Type ft = sh.fields[i];
                            if ((ft.kind == Type::Struct && ft.shape < ns && struct_ok[ft.shape] &&
                                 info.structs[ft.shape].llvm_type.empty()) ||
                                (ft.kind == Type::Array && ft.shape < na && array_ok[ft.shape] &&
                                 info.arrays[ft.shape].llvm_type.empty())) {
                                waiting = true;
                                break;
                            }
                            std::size_t fsz = 0, fal = 1;
                            std::string fty;
                            if (!type_layout(ft, sh.repr_c, fsz, fal, fty)) {
                                ok = false;
                                break;
                            }
                            if (elem_needs_drop(ft)) field_needs_drop = true;
                            off = align_up(off, fal);
                            off += fsz;
                            max_a = std::max(max_a, fal);
                            if (i > 0) fields_str += ", ";
                            fields_str += fty;
                        }
                        if (waiting) continue;
                        if (sh.destructor != none) {
                            layout.live_flag_index = sh.fields.size();
                            fields_str += ", i8";
                            off = align_up(off, 1) + 1;
                        }
                        fields_str += " }";
                        const std::size_t total_sz = align_up(off, max_a);
                        const std::size_t cap = (sh.repr_c || raw_ptr_struct[s]) ? 65536u : salus::kMaxUnboxedStackBytes;
                        if (!ok || total_sz > cap) {
                            struct_ok[s] = false;
                            changed = true;
                            continue;
                        }
                        layout.size = total_sz;
                        layout.align = max_a;
                        layout.llvm_type = std::move(fields_str);
                        layout.needs_drop = (sh.destructor != none) || field_needs_drop;
                        layout.eligible = true;
                    }
                } else {
                    layout.is_enum = true;
                    std::size_t max_vsz = 4;
                    std::size_t max_val = 4;
                    bool ok = true;
                    bool waiting = false;
                    bool variant_needs_drop = false;
                    for (const auto& vf : sh.variants) {
                        std::size_t off = 0;
                        std::size_t val = 1;
                        std::string vstr = "{ ";
                        for (std::size_t i = 0; i < vf.size(); ++i) {
                            const Type ft = vf[i];
                            if ((ft.kind == Type::Struct && ft.shape < ns && struct_ok[ft.shape] &&
                                 info.structs[ft.shape].llvm_type.empty()) ||
                                (ft.kind == Type::Array && ft.shape < na && array_ok[ft.shape] &&
                                 info.arrays[ft.shape].llvm_type.empty())) {
                                waiting = true;
                                break;
                            }
                            std::size_t fsz = 0, fal = 1;
                            std::string fty;
                            if (!type_layout(ft, false, fsz, fal, fty)) {
                                ok = false;
                                break;
                            }
                            if (elem_needs_drop(ft)) variant_needs_drop = true;
                            off = align_up(off, fal);
                            off += fsz;
                            val = std::max(val, fal);
                            if (i > 0) vstr += ", ";
                            vstr += fty;
                        }
                        if (waiting || !ok) break;
                        vstr += " }";
                        max_vsz = std::max(max_vsz, align_up(off, val));
                        max_val = std::max(max_val, val);
                        layout.variant_types.push_back(std::move(vstr));
                    }
                    if (waiting) continue;
                    const std::size_t total_sz = align_up(max_vsz, max_val);
                    if (!ok || total_sz > salus::kMaxUnboxedStackBytes) {
                        struct_ok[s] = false;
                        changed = true;
                        continue;
                    }
                    const std::size_t words = total_sz / max_val;
                    layout.size = total_sz;
                    layout.align = max_val;
                    layout.llvm_type = "[" + std::to_string(words) + " x " + (max_val >= 8 ? "i64]" : "i32]");
                    layout.needs_drop = variant_needs_drop;
                    layout.eligible = true;
                }
                info.structs[s] = std::move(layout);
                progress = true;
            }
            for (std::size_t a = 0; a < na; ++a) {
                if (!array_ok[a] || !info.arrays[a].llvm_type.empty()) continue;
                const auto& sh = module.arrays[a];
                if ((sh.element.kind == Type::Struct && sh.element.shape < ns && struct_ok[sh.element.shape] &&
                     info.structs[sh.element.shape].llvm_type.empty()) ||
                    (sh.element.kind == Type::Array && sh.element.shape < na && array_ok[sh.element.shape] &&
                     info.arrays[sh.element.shape].llvm_type.empty())) {
                    continue;
                }
                std::size_t esz = 0, eal = 1;
                std::string ety;
                if (!type_layout(sh.element, false, esz, eal, ety)) {
                    array_ok[a] = false;
                    changed = true;
                    continue;
                }
                const std::size_t stride = align_up(esz, eal);
                const std::size_t total_sz = stride * static_cast<std::size_t>(sh.length);
                const std::size_t cap = raw_ptr_array[a] ? 4096u : salus::kMaxUnboxedStackBytes;
                if (total_sz > cap) {
                    array_ok[a] = false;
                    changed = true;
                    continue;
                }
                info.arrays[a] = UnboxedArrayLayout{
                    true, elem_needs_drop(sh.element), total_sz, eal,
                    "[" + std::to_string(sh.length) + " x " + ety + "]"};
                progress = true;
            }
            if (!progress) break;
        }

        // Enforce 24-byte salus::native::Cell invariant and keep needs_drop members boxed when stored in boxed containers.
        if (info.repr_c_structs.empty()) {
            info.repr_c_structs.resize(ns);
            for (std::size_t s = 0; s < ns; ++s) {
                if (module.structures[s].repr_c && !info.structs[s].llvm_type.empty()) {
                    info.repr_c_structs[s] = info.structs[s].llvm_type;
                }
            }
        }
        if (info.repr_c_arrays.empty()) {
            info.repr_c_arrays.resize(na);
            for (std::size_t a = 0; a < na; ++a) {
                if (repr_c_array[a] && !info.arrays[a].llvm_type.empty()) {
                    info.repr_c_arrays[a] = info.arrays[a].llvm_type;
                }
            }
        }
        auto check_cell_limit = [&](Type member) {
            if (member.kind == Type::Struct && member.shape < ns && struct_ok[member.shape] &&
                (info.structs[member.shape].size > 24u || info.structs[member.shape].needs_drop)) {
                struct_ok[member.shape] = false;
                changed = true;
            } else if (member.kind == Type::Array && member.shape < na && array_ok[member.shape] &&
                       (info.arrays[member.shape].size > 24u || info.arrays[member.shape].needs_drop)) {
                array_ok[member.shape] = false;
                changed = true;
            }
        };
        for (std::size_t s = 0; s < ns; ++s) {
            if (struct_ok[s]) continue;
            const auto& sh = module.structures[s];
            for (const Type f : sh.fields) check_cell_limit(f);
            if (sh.vector_element) check_cell_limit(*sh.vector_element);
            if (sh.sync_payload) check_cell_limit(*sh.sync_payload);
            for (const auto& v : sh.variants) {
                for (const Type f : v) check_cell_limit(f);
            }
        }
        for (std::size_t a = 0; a < na; ++a) {
            if (!array_ok[a]) check_cell_limit(module.arrays[a].element);
        }
        for (const auto& fn : module.functions) {
            for (const auto& ins : fn.code) {
                if (ins.op == Op::Send && ins.args.size() >= 2 && ins.args[1] < fn.slots.size()) {
                    check_cell_limit(fn.slots[ins.args[1]]);
                } else if (ins.op == Op::Receive && ins.dst != none && ins.dst < fn.slots.size()) {
                    check_cell_limit(fn.slots[ins.dst]);
                } else if ((ins.op == Op::Spawn || ins.op == Op::SpawnJob || ins.op == Op::Supervise) &&
                           ins.target < module.functions.size()) {
                    const auto& callee = module.functions[ins.target];
                    for (Index p = 0; p < callee.parameters && p < callee.slots.size(); ++p) {
                        check_cell_limit(callee.slots[p]);
                    }
                } else if ((ins.op == Op::CellWrite || ins.op == Op::CellSwap) &&
                           ins.args.size() >= 2 && ins.args[1] < fn.slots.size()) {
                    check_cell_limit(fn.slots[ins.args[1]]);
                } else if (ins.op == Op::CellRead && ins.dst != none && ins.dst < fn.slots.size()) {
                    check_cell_limit(fn.slots[ins.dst]);
                }
            }
        }
    }

    for (std::size_t s = 0; s < ns; ++s) {
        if (!struct_ok[s]) {
            info.structs[s] = UnboxedStructLayout{};
            info.has_boxed_struct = true;
        } else if (info.structs[s].needs_drop) {
            info.has_unboxed_drop = true;
        }
    }
    for (std::size_t a = 0; a < na; ++a) {
        if (!array_ok[a]) info.arrays[a] = UnboxedArrayLayout{};
        else if (info.arrays[a].needs_drop) info.has_unboxed_drop = true;
    }
    return info;
}

constexpr int repl_owner_field = 6;

int repl_value_field(const Module& module, Type type) {
    if (module.owns(type)) return 5;
    if (is_text_like(type)) return 1;
    if (type == Type::F64) return 2;
    if (is_point(type)) return 3;
    if (is_array(type)) return 4;
    return 0;
}

bool repl_widen_bit(Type type) {
    return type == Type::Bool || is_affine(type);
}

std::string repl_value_type(Type type) {
    return repl_widen_bit(type) ? "i32" : llvm_type(type);
}

bool target_uses_c_abi_ext(std::string_view target_triple) {
    if (target_triple.empty()) {
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(__APPLE__)
        return false;
#else
        return true;
#endif
    }
    std::string lower;
    lower.reserve(target_triple.size());
    for (unsigned char c : target_triple) {
        lower.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
    }
    const bool aarch64 = lower.starts_with("aarch64") || lower.starts_with("arm64");
    if (aarch64 && lower.find("apple") == std::string::npos && lower.find("darwin") == std::string::npos) {
        return false;
    }
    return true;
}

std::string c_abi_ret_prefix(Type t, bool ext) {
    if (!ext) return "";
    if (t == Type::I8 || t == Type::I16) return "signext ";
    if (t == Type::U8 || t == Type::U16 || t == Type::Bool) return "zeroext ";
    return "";
}

std::string c_abi_param_suffix(Type t, bool ext) {
    if (!ext) return "";
    if (t == Type::I8 || t == Type::I16) return " signext";
    if (t == Type::U8 || t == Type::U16 || t == Type::Bool) return " zeroext";
    return "";
}

class FunctionEmitter {
public:
    FunctionEmitter(const Context& context, Index index, std::ostream& out, std::ostream* frame_types_out = nullptr)
        : ctx_(context), fn_(context.module.functions[index]), index_(index), out_(out),
          frame_types_out_(frame_types_out) {}

    void emit() {
        emit_impl(false);
    }

    void emit_coroutine() {
        emit_impl(true);
    }

    void emit_impl(bool as_coroutine) {
        next_temp_ = 0;
        next_label_ = 0;
        open_ = false;
        has_counted_slots_ = false;
        format_slot_ = false;
        exit_used_ = false;
        cleanup_ = false;
        lpad_used_ = false;
        coroutine_ = as_coroutine;
        has_child_calls_ = false;
        has_supervise_ = false;
        subprogram_id_ = 0;
        current_dbg_loc_ = 0;
        owner_slot_.assign(fn_.slots.size(), false);
        for (const Index owner : fn_.owners) {
            if (owner < owner_slot_.size()) owner_slot_[owner] = true;
        }
        place_ref_slot_.assign(fn_.slots.size(), false);
        for (const Index ref : fn_.place_refs) {
            if (ref < place_ref_slot_.size()) place_ref_slot_[ref] = true;
        }
        if (fn_.parameters > fn_.slots.size()) {
            invalid("function has more parameters than slots");
        }
        if (is_array(fn_.result)) {
            shape_of(ctx_.module, fn_.result);
        }
        if (fn_.result.kind == Type::Struct) {
            structure_of(ctx_.module, fn_.result);
        }
        bool has_boxed_owners = false;
        bool has_unboxed_drop_owners = false;
        for (const Index owner : fn_.owners) {
            if (owner < fn_.slots.size()) {
                if (!ctx_.unboxed.is_unboxed(fn_.slots[owner])) has_boxed_owners = true;
                else if (ctx_.unboxed.type_needs_drop(fn_.slots[owner])) has_unboxed_drop_owners = true;
            }
        }
        for (Type type : fn_.slots) {
            if (is_counted(type)) has_counted_slots_ = true;
        }
        suspend_id_.assign(fn_.code.size(), 0);
        ffi_marshals_.clear();
        secret_staging_allocas_.clear();
        unbox_old_allocas_.clear();
        unbox_discard_allocas_.clear();
        unbox_arg_allocas_.clear();
        Index next_suspend_id = 1;
        for (Index pc = 0; pc < fn_.code.size(); ++pc) {
            const Instruction& ins = fn_.code[pc];
            if (ins.op == Op::Format) format_slot_ = true;
            if (ins.op == Op::StoreField && ins.args.size() >= 1 && ins.args[0] < fn_.slots.size()) {
                const Type rec_ty = slot_type(ins.args[0]);
                if (ctx_.unboxed.is_unboxed_struct(rec_ty)) {
                    const Type ft = structure_of(ctx_.module, rec_ty).fields.at(ins.target);
                    if (ctx_.unboxed.type_needs_drop(ft)) unbox_old_allocas_.push_back({pc, ft});
                }
            } else if (ins.op == Op::ArraySet && ins.args.size() >= 1 && ins.args[0] < fn_.slots.size()) {
                const Type arr_ty = slot_type(ins.args[0]);
                if (ctx_.unboxed.is_unboxed_array(arr_ty)) {
                    const Type et = shape_of(ctx_.module, arr_ty).element;
                    if (ctx_.unboxed.type_needs_drop(et)) unbox_old_allocas_.push_back({pc, et});
                }
            } else if (ins.op == Op::SliceSet && ins.args.size() >= 1 && ins.args[0] < fn_.slots.size()) {
                const Type sl_ty = slot_type(ins.args[0]);
                if (sl_ty.kind == Type::Slice && sl_ty.shape < ctx_.module.slices.size()) {
                    const Type et = ctx_.module.slices[sl_ty.shape].element;
                    if (ctx_.unboxed.type_needs_drop(et)) unbox_old_allocas_.push_back({pc, et});
                }
            } else if (ins.op == Op::RefWrite && !ins.args.empty() && ins.args[0] < fn_.slots.size()) {
                const Type t = slot_type(ins.args[0]);
                Type elem = Type::Unit;
                if (t.kind == Type::Struct) elem = t;
                else if (t.kind == Type::Ref && t.shape < ctx_.module.refs.size()) elem = ctx_.module.refs[t.shape].element;
                if (elem.kind != Type::Unit && ctx_.unboxed.type_needs_drop(elem)) {
                    unbox_old_allocas_.push_back({pc, elem});
                }
            } else if (ins.op == Op::CallIndirect && !ins.args.empty() && ins.args[0] < fn_.slots.size()) {
                const Type fp_ty = slot_type(ins.args[0]);
                if (fp_ty.kind == Type::FnPtr && fp_ty.shape < ctx_.module.fn_ptrs.size()) {
                    const FnPtrShape& shape = ctx_.module.fn_ptrs[fp_ty.shape];
                    if (ins.dst == none && shape.result != Type::Unit && !shape.result_borrowed &&
                        ctx_.unboxed.is_unboxed(shape.result) &&
                        (ctx_.unboxed.type_needs_drop(shape.result) || is_unboxed_indirect(shape.result))) {
                        unbox_discard_allocas_.push_back({pc, shape.result});
                    }
                    for (std::size_t k = 0; k < shape.params.size() && 1 + k < ins.args.size(); ++k) {
                        const Type pt = shape.params[k];
                        const bool borrowed = k < shape.param_borrowed.size() && shape.param_borrowed[k];
                        if (!borrowed && ctx_.unboxed.is_unboxed(pt) && is_unboxed_indirect(pt) &&
                            ctx_.unboxed.type_needs_drop(pt)) {
                            unbox_arg_allocas_.push_back({pc, k, pt});
                        }
                    }
                }
            } else if (ins.op == Op::Call && ins.target < ctx_.module.functions.size()) {
                const bool repl_dispatch = ctx_.repl && !ins.local_closure_call;
                if (!repl_dispatch) {
                    const Function& callee = ctx_.module.functions[ins.target];
                    if (ins.dst == none && callee.result != Type::Unit && !callee.result_borrowed &&
                        ctx_.unboxed.is_unboxed(callee.result) &&
                        (ctx_.unboxed.type_needs_drop(callee.result) || is_unboxed_indirect_ret(callee))) {
                        unbox_discard_allocas_.push_back({pc, callee.result});
                    }
                    for (std::size_t k = 0; k < ins.args.size() && k < callee.slots.size(); ++k) {
                        if (is_unboxed_indirect_param(callee, k) && has_owner_param(callee, k) &&
                            ctx_.unboxed.type_needs_drop(callee.slots[k])) {
                            unbox_arg_allocas_.push_back({pc, k, callee.slots[k]});
                        }
                    }
                }
            }
            if (ins.op == Op::ExternCall && !ctx_.repl && ins.target < ctx_.module.externs.size()) {
                has_extern_call_ = true;
            }
            if (ins.op == Op::ExternCall && ins.target < ctx_.module.externs.size()) {
                const auto& ext = ctx_.module.externs[ins.target];
                for (std::size_t i = 0; i < ext.params.size(); ++i) {
                    const Type pt = ext.params[i];
                    const bool borrowed = i < ext.param_borrowed.size() && ext.param_borrowed[i];
                    if (borrowed && !ctx_.unboxed.is_unboxed(pt) && pt.kind == Type::Struct &&
                        pt.shape < ctx_.unboxed.repr_c_structs.size() &&
                        !ctx_.unboxed.repr_c_structs[pt.shape].empty()) {
                        ffi_marshals_.push_back({pc, i, ctx_.unboxed.repr_c_structs[pt.shape]});
                    }
                }
            }
            if (ins.op == Op::SecretNew && !ins.args.empty() && ins.args[0] < fn_.slots.size()) {
                const Type st = slot_type(ins.args[0]);
                if (st != Type::Text && st.kind != Type::Struct) {
                    if (st.kind == Type::Array) {
                        if (ctx_.unboxed.is_unboxed_array(st)) {
                            secret_staging_allocas_.push_back({pc, ctx_.unboxed.val_type(st)});
                        }
                    } else {
                        secret_staging_allocas_.push_back({pc, llvm_type(st)});
                    }
                }
            }
            if (ins.op == Op::MutexLock || ins.op == Op::MutexTryLock || ins.op == Op::MutexIntoInner ||
                ins.op == Op::RwLockRead || ins.op == Op::RwLockTryRead ||
                ins.op == Op::RwLockWrite || ins.op == Op::RwLockTryWrite ||
                ins.op == Op::RwLockIntoInner || ins.op == Op::GuardSet) {
                has_sync_ops_ = true;
            }
            if (coroutine_) {
                const bool is_coro_call = ins.op == Op::Call && !ctx_.repl &&
                    ins.target < ctx_.suspendable.size() && ctx_.suspendable[ins.target];
                if (is_coro_call) has_child_calls_ = true;
                if (ins.op == Op::Supervise) has_supervise_ = true;
                if (is_coro_call || is_coro_suspending_op(ins)) {
                    suspend_id_[pc] = next_suspend_id++;
                }
            }
        }
        if (format_slot_) has_counted_slots_ = true;
        cleanup_ = ctx_.owning && (has_counted_slots_ || has_boxed_owners || has_unboxed_drop_owners ||
                                   (coroutine_ && (has_child_calls_ || has_supervise_)));
        if (cleanup_) {
            ctx_.runtime.personality = true;
        }

        if (coroutine_) {
            emit_coro_frame_and_ctor();
        } else {
            emit_sync_prologue();
        }

        find_leaders();
        for (Index pc = 0; pc < fn_.code.size(); ++pc) {
            if (leader_[pc] || !open_) {
                if (open_) {
                    line("br label %" + pc_label(pc));
                }
                out_ << pc_label(pc) << ":\n";
                open_ = true;
            }
            if (ctx_.dwarf && fn_.code[pc].pos.line > 0) {
                current_dbg_loc_ = ctx_.dwarf->location(
                    subprogram_id_, ctx_.source_of(fn_.code[pc].pos), fn_.code[pc].pos.line, fn_.code[pc].pos.column);
            }
            if (!coroutine_ && job_poll_[pc]) {
                ctx_.runtime.job_poll = true;
                throwing_call("void", "@salus_job_poll", "");
            }
            current_pc_ = pc;
            instruction(fn_.code[pc]);
            current_dbg_loc_ = 0;
        }
        if (open_) {
            line("unreachable");
        }
        if (exit_used_) {
            emit_exit();
        }
        if (lpad_used_) {
            emit_landing_pad();
        }
        out_ << "}\n\n";
    }

    void forbid_class_c_alloc(Position pos, std::string_view what) const {
        if (!fn_.class_c_no_alloc) return;
        const Position where = pos.line > 0 ? pos : fn_.pos;
        throw Diagnostic{
            where, "E_PROFILE",
            "implicit dynamic allocation (" + std::string(what) +
                ") is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
    }

    void emit_sync_prologue() {
        if (ctx_.dwarf) {
            subprogram_id_ = ctx_.dwarf->subprogram(
                fn_.name, function_symbol(index_).substr(1), ctx_.source_of(fn_.pos), fn_.pos.line);
        }
        out_ << "define internal " << ret_llvm_type(fn_) << ' ' << function_symbol(index_)
             << "(i32 %depth";
        if (exports_repl_bindings()) out_ << ", ptr %bindings_out";
        if (is_unboxed_indirect_ret(fn_)) out_ << ", ptr %sret";
        for (Index p = 0; p < fn_.parameters; ++p) {
            if (fn_.slots[p] == Type::Unit) {
                invalid("unit parameter");
            }
            out_ << ", " << param_llvm_type(fn_, p) << " %p" << p;
        }
        out_ << ')' << ctx_.attributes;
        if (fn_.class_c_no_alloc && !ctx_.repl) {
            out_ << " #0";
        }
        if (cleanup_) {
            out_ << " personality ptr " << kPersonality;
        }
        if (ctx_.dwarf) {
            out_ << " !dbg !" << subprogram_id_;
        }
        out_ << " {\nentry:\n";
        for (Index s = 0; s < fn_.slots.size(); ++s) {
            if (fn_.slots[s] != Type::Unit) {
                line(slot_name(s) + " = alloca " + slot_llvm_type(s));
            }
        }
        if (ctx_.repl) {
            // 활성 함수마다 인자 버퍼 하나를 둔다. 반복문 안의 호출도 이를 재사용한다.
            std::size_t arity = 0;
            for (const auto& ins : fn_.code)
                if (ins.op == Op::Call) arity = std::max(arity, ins.args.size());
            if (arity != 0) line("%repl.args = alloca %salus.repl.value, i64 " + std::to_string(arity));
            if (std::ranges::any_of(fn_.code, [](const auto& ins) { return ins.op == Op::Call; }))
                line("%repl.result = alloca %salus.repl.value");
        }
        if (format_slot_) {
            line(std::string(kFormatSlot) + " = alloca ptr");
        }
        if (has_counted_slots_ && fn_.result != Type::Unit && !is_unboxed_indirect_ret(fn_)) {
            line("%retval = alloca " + ret_llvm_type(fn_));
        }
        if (has_sync_ops_) {
            line("%sync.guard = alloca ptr, align 8");
            line("%sync.cell = alloca [3 x i64], align 8");
        }
        if (has_extern_call_) {
            line("%ffi.fenv = alloca [128 x i8], align 16");
        }
        for (const auto& m : ffi_marshals_) {
            line("%ffi.tmp." + std::to_string(m.pc) + "." + std::to_string(m.param) + " = alloca " + m.llvm_type);
        }
        for (const auto& s : secret_staging_allocas_) {
            line("%secret.tmp." + std::to_string(s.pc) + " = alloca " + s.llvm_type);
        }
        emit_unbox_temp_allocas();
        for (Index s = fn_.parameters; s < fn_.slots.size(); ++s) {
            if (is_counted(fn_.slots[s]) || (owns_type(fn_.slots[s]) && !ctx_.unboxed.is_unboxed(fn_.slots[s])) ||
                is_unboxed_borrowed_slot(s)) {
                line("store ptr null, ptr " + slot_name(s));
            } else if (owner_slot_[s] && ctx_.unboxed.type_needs_drop(fn_.slots[s])) {
                emit_clear_unboxed_at(slot_name(s), fn_.slots[s]);
            }
        }
        if (format_slot_) {
            line("store ptr null, ptr " + std::string(kFormatSlot));
        }
        for (Index p = 0; p < fn_.parameters; ++p) {
            const std::string param = "%p" + std::to_string(p);
            if (is_counted(fn_.slots[p])) {
                retain(param, fn_.slots[p]); // 인수는 빌린 상태로 도착한다.
            }
            if (is_unboxed_indirect_param(fn_, p)) {
                emit_unboxed_copy(slot_name(p), param, fn_.slots[p]);
            } else {
                line("store " + slot_llvm_type(p) + ' ' + param + ", ptr " + slot_name(p));
            }
        }
        open_ = true;
        for (const auto& r : fn_.param_ranges) {
            ctx_.runtime.assume = true;
            const std::string ty = "i" + std::to_string(r.bits);
            const std::string p = "%p" + std::to_string(r.param);
            const auto fmt_bound = [&](std::int64_t val) {
                return r.is_signed ? std::to_string(val) : std::to_string(static_cast<std::uint64_t>(val));
            };
            const std::string ge = temp();
            const std::string le = temp();
            const std::string ok = temp();
            line(ge + " = icmp " + std::string(r.is_signed ? "sge " : "uge ") + ty + ' ' + p + ", " + fmt_bound(r.lo));
            line(le + " = icmp " + std::string(r.is_signed ? (r.inclusive ? "sle " : "slt ")
                                                           : (r.inclusive ? "ule " : "ult ")) +
                 ty + ' ' + p + ", " + fmt_bound(r.hi));
            line(ok + " = and i1 " + ge + ", " + le);
            line("call void @llvm.assume(i1 " + ok + ")");
        }
    }

    void emit_coro_frame_and_ctor() {
        ctx_.runtime.coro_core = true;
        slot_field_.assign(fn_.slots.size(), none);
        const std::string fty = coro_frame_type(index_);
        const std::string res_ty = coro_result_storage_type(fn_);
        std::ostream& types_out = frame_types_out_ ? *frame_types_out_ : out_;
        types_out << fty << " = type { i32, i32, ptr, ptr, ptr, " << res_ty;
        Index field_idx = 6;
        for (Index s = 0; s < fn_.slots.size(); ++s) {
            if (fn_.slots[s] == Type::Unit) continue;
            slot_field_[s] = field_idx++;
            types_out << ", " << slot_llvm_type(s);
        }
        types_out << " }\n";
        if (!frame_types_out_) out_ << '\n';

        out_ << "define internal ptr " << coro_new_symbol(index_) << "(i32 %depth";
        for (Index p = 0; p < fn_.parameters; ++p) {
            if (fn_.slots[p] == Type::Unit) invalid("unit parameter");
            out_ << ", " << param_llvm_type(fn_, p) << " %p" << p;
        }
        out_ << ')' << ctx_.attributes << " {\nentry:\n";
        forbid_class_c_alloc(fn_.pos, "coroutine frame");
        out_ << "  %sz.ptr = getelementptr " << fty << ", ptr null, i32 1\n"
             << "  %sz = ptrtoint ptr %sz.ptr to i64\n"
             << "  %frame = call ptr @salus_coro_alloc(i64 %sz)\n"
             << "  %dp = getelementptr inbounds " << fty << ", ptr %frame, i32 0, i32 1\n"
             << "  store i32 %depth, ptr %dp\n";
        for (Index p = 0; p < fn_.parameters; ++p) {
            const std::string param = "%p" + std::to_string(p);
            if (is_counted(fn_.slots[p])) {
                if (is_counted_text(fn_.slots[p])) {
                    ctx_.runtime.text_retain = true;
                    out_ << "  call void @salus_text_retain(ptr " << param << ")\n";
                } else {
                    ctx_.runtime.array_retain = true;
                    out_ << "  call void @salus_array_retain(ptr " << param << ")\n";
                }
            }
            out_ << "  %pp" << p << " = getelementptr inbounds " << fty << ", ptr %frame, i32 0, i32 "
                 << slot_field_[p] << '\n';
            if (is_unboxed_indirect_param(fn_, p)) {
                ctx_.runtime.memmove = true;
                out_ << "  call void @llvm.memmove.p0.p0.i64(ptr %pp" << p << ", ptr " << param << ", i64 "
                     << ctx_.unboxed.size_of(fn_.slots[p]) << ", i1 false)\n";
            } else {
                out_ << "  store " << slot_llvm_type(p) << ' ' << param << ", ptr %pp" << p << '\n';
            }
        }
        for (Index s = fn_.parameters; s < fn_.slots.size(); ++s) {
            if (owner_slot_[s] && ctx_.unboxed.type_needs_drop(fn_.slots[s])) {
                const std::string clear_sym = ctx_.unboxed_uses.record_clear(ctx_.unboxed, fn_.slots[s]);
                out_ << "  %init" << s << " = getelementptr inbounds " << fty << ", ptr %frame, i32 0, i32 "
                     << slot_field_[s] << '\n'
                     << "  call void " << clear_sym << "(ptr %init" << s << ")\n";
            }
        }
        out_ << "  ret ptr %frame\n}\n\n";

        if (ctx_.dwarf) {
            subprogram_id_ = ctx_.dwarf->subprogram(
                fn_.name, coro_poll_symbol(index_).substr(1), ctx_.source_of(fn_.pos), fn_.pos.line);
        }
        out_ << "define internal i32 " << coro_poll_symbol(index_) << "(ptr %frame, ptr %cx)" << ctx_.attributes;
        if (cleanup_) {
            out_ << " personality ptr " << kPersonality;
        }
        if (ctx_.dwarf) {
            out_ << " !dbg !" << subprogram_id_;
        }
        out_ << " {\nentry:\n";
        line("%state_ptr = getelementptr inbounds " + fty + ", ptr %frame, i32 0, i32 0");
        line("%depth_ptr = getelementptr inbounds " + fty + ", ptr %frame, i32 0, i32 1");
        line("%depth = load i32, ptr %depth_ptr");
        line("%child_ptr = getelementptr inbounds " + fty + ", ptr %frame, i32 0, i32 2");
        line("%child_free_ptr = getelementptr inbounds " + fty + ", ptr %frame, i32 0, i32 3");
        line(std::string(kFormatSlot) + " = getelementptr inbounds " + fty + ", ptr %frame, i32 0, i32 4");
        line("%retval = getelementptr inbounds " + fty + ", ptr %frame, i32 0, i32 5");
        if (has_supervise_) {
            line("%sup_out = alloca i32");
        }
        if (has_sync_ops_) {
            line("%sync.guard = alloca ptr, align 8");
            line("%sync.cell = alloca [3 x i64], align 8");
        }
        if (has_extern_call_) {
            line("%ffi.fenv = alloca [128 x i8], align 16");
        }
        for (const auto& m : ffi_marshals_) {
            line("%ffi.tmp." + std::to_string(m.pc) + "." + std::to_string(m.param) + " = alloca " + m.llvm_type);
        }
        for (const auto& s : secret_staging_allocas_) {
            line("%secret.tmp." + std::to_string(s.pc) + " = alloca " + s.llvm_type);
        }
        emit_unbox_temp_allocas();
        for (Index s = 0; s < fn_.slots.size(); ++s) {
            if (fn_.slots[s] == Type::Unit) continue;
            line(slot_name(s) + " = getelementptr inbounds " + fty + ", ptr %frame, i32 0, i32 " +
                 std::to_string(slot_field_[s]));
        }
        line("%state = load i32, ptr %state_ptr");
        std::string sw = "switch i32 %state, label %coro.bad [ i32 0, label %pc0";
        for (Index pc = 0; pc < fn_.code.size(); ++pc) {
            if (suspend_id_[pc] != 0) {
                sw += " i32 " + std::to_string(suspend_id_[pc]) + ", label %resume." + std::to_string(suspend_id_[pc]);
            }
        }
        sw += " ]";
        line(sw);
        start_block("coro.bad");
        line("unreachable");
        open_ = false;
    }

private:
    const Context& ctx_;
    const Function& fn_;
    Index index_;
    std::ostream& out_;
    std::ostream* frame_types_out_ = nullptr;
    unsigned next_temp_ = 0;
    unsigned next_label_ = 0;
    bool open_ = false;
    bool has_counted_slots_ = false; // 계수되는 모든 프레임 참조(복사 배열, 동적 텍스트, 빌더)다.
    bool format_slot_ = false;     // %fmt는 생성 중인 포맷 빌더를 보관한다.
    bool exit_used_ = false;
    bool cleanup_ = false;   // 예외를 던지는 호출은 %lpad로 되감기는 invoke다.
    bool lpad_used_ = false;
    bool coroutine_ = false;
    bool has_child_calls_ = false;
    bool has_supervise_ = false;
    bool has_sync_ops_ = false;
    bool has_extern_call_ = false;
    Index current_pc_ = 0;
    struct FfiMarshalAlloca {
        Index pc = 0;
        std::size_t param = 0;
        std::string llvm_type;
    };
    struct UnboxOldAlloca {
        Index pc = 0;
        Type type{};
    };
    struct UnboxArgAlloca {
        Index pc = 0;
        std::size_t param = 0;
        Type type{};
    };
    struct SecretStagingAlloca {
        Index pc = 0;
        std::string llvm_type;
    };
    std::vector<FfiMarshalAlloca> ffi_marshals_;
    std::vector<SecretStagingAlloca> secret_staging_allocas_;
    std::vector<UnboxOldAlloca> unbox_old_allocas_;
    std::vector<UnboxOldAlloca> unbox_discard_allocas_;
    std::vector<UnboxArgAlloca> unbox_arg_allocas_;
    std::vector<Index> suspend_id_;
    std::vector<Index> slot_field_;
    std::vector<bool> owner_slot_;
    std::vector<bool> place_ref_slot_;
    std::vector<bool> leader_;
    std::vector<bool> job_poll_;
    std::uint32_t subprogram_id_ = 0;
    std::uint32_t current_dbg_loc_ = 0;

    void line(std::string_view text) {
        out_ << "  " << text;
        if (current_dbg_loc_ != 0) out_ << ", !dbg !" << current_dbg_loc_;
        out_ << '\n';
    }

    salus::native::OwnedChild child_kind_of(Type type) const {
        using salus::native::OwnedChild;
        if (owns_type(type) && !ctx_.unboxed.is_unboxed(type)) return OwnedChild::Owned;
        if (is_boxed_copy_array(type)) return OwnedChild::SharedArray;
        if (is_counted_text(type)) return OwnedChild::SharedText;
        return OwnedChild::Scalar;
    }

    static bool is_arc_type(const Module& module, Type type) {
        return type.kind == Type::Struct && type.shape < module.structures.size() &&
               module.structures[type.shape].is_arc;
    }

    std::string temp() { return "%t" + std::to_string(next_temp_++); }

    std::string fresh_label() { return "b" + std::to_string(next_label_++); }

    void start_block(std::string_view label) {
        out_ << label << ":\n";
        open_ = true;
    }

    bool owns_type(Type type) const { return ctx_.module.owns(type); }

    bool is_copy_array(Type type) const { return is_array(type) && !owns_type(type); }

    bool is_boxed_copy_array(Type type) const { return is_copy_array(type) && !ctx_.unboxed.is_unboxed(type); }

    // 동적 텍스트는 Op::Format, Op::ReadLine 또는 Op::TextField를 사용하는 모듈에만 존재한다.
    bool is_counted_text(Type type) const { return ctx_.dynamic_text && is_text_like(type); }

    // 계수되는 런타임 참조 하나(또는 null)를 담는 프레임 값이다.
    bool is_counted(Type type) const { return is_boxed_copy_array(type) || is_counted_text(type); }

    bool is_unboxed_borrowed_slot(Index s) const {
        return s < fn_.slots.size() && ctx_.unboxed.is_unboxed(fn_.slots[s]) &&
               ((owns_type(fn_.slots[s]) && !owner_slot_[s]) || place_ref_slot_[s]);
    }

    std::string val_llvm_type(Type t) const { return ctx_.unboxed.val_type(t); }

    std::string slot_llvm_type(Index s) const {
        if (is_unboxed_borrowed_slot(s)) return "ptr";
        return val_llvm_type(fn_.slots[s]);
    }

    static bool has_owner_param(const Function& fn, Index p) {
        return std::find(fn.owners.begin(), fn.owners.end(), p) != fn.owners.end();
    }

    bool is_unboxed_param_borrowed(const Function& fn, Index p) const {
        return p < fn.slots.size() && owns_type(fn.slots[p]) && ctx_.unboxed.is_unboxed(fn.slots[p]) && !has_owner_param(fn, p);
    }

    bool is_unboxed_indirect(Type t) const {
        return ctx_.unboxed.is_unboxed(t) && ctx_.unboxed.size_of(t) > kIndirectUnboxedThreshold;
    }

    bool is_unboxed_indirect_param(const Function& fn, Index p) const {
        return p < fn.slots.size() && !is_unboxed_param_borrowed(fn, p) && is_unboxed_indirect(fn.slots[p]);
    }

    bool is_unboxed_indirect_ret(const Function& fn) const {
        return fn.result != Type::Unit && !fn.result_borrowed && is_unboxed_indirect(fn.result);
    }

    std::string param_llvm_type(const Function& fn, Index p) const {
        if (is_unboxed_param_borrowed(fn, p) || is_unboxed_indirect_param(fn, p)) return "ptr";
        return val_llvm_type(fn.slots[p]);
    }

    std::string ret_llvm_type(const Function& fn) const {
        if (is_unboxed_indirect_ret(fn)) return "void";
        if (fn.result != Type::Unit && owns_type(fn.result) && ctx_.unboxed.is_unboxed(fn.result) && fn.result_borrowed)
            return "ptr";
        return val_llvm_type(fn.result);
    }

    std::string coro_result_storage_type(const Function& fn) const {
        if (fn.result == Type::Unit) return "i8";
        if (owns_type(fn.result) && ctx_.unboxed.is_unboxed(fn.result) && fn.result_borrowed)
            return "ptr";
        return val_llvm_type(fn.result);
    }

    void emit_unbox_temp_allocas() {
        for (const auto& a : unbox_old_allocas_) {
            line("%unbox.old." + std::to_string(a.pc) + " = alloca " + val_llvm_type(a.type));
        }
        for (const auto& a : unbox_discard_allocas_) {
            line("%unbox.discard." + std::to_string(a.pc) + " = alloca " + val_llvm_type(a.type));
        }
        for (const auto& a : unbox_arg_allocas_) {
            line("%unbox.arg." + std::to_string(a.pc) + "." + std::to_string(a.param) + " = alloca " +
                 val_llvm_type(a.type));
        }
    }

    void emit_unboxed_copy(std::string_view dst_ptr, std::string_view src_ptr, Type t) {
        if (ctx_.unboxed.size_of(t) > kIndirectUnboxedThreshold) {
            ctx_.runtime.memmove = true;
            line("call void @llvm.memmove.p0.p0.i64(ptr " + std::string(dst_ptr) + ", ptr " +
                 std::string(src_ptr) + ", i64 " + std::to_string(ctx_.unboxed.size_of(t)) + ", i1 false)");
            return;
        }
        const std::string val = temp();
        const std::string ty = val_llvm_type(t);
        line(val + " = load " + ty + ", ptr " + std::string(src_ptr));
        line("store " + ty + ' ' + val + ", ptr " + std::string(dst_ptr));
    }

    void emit_clear_unboxed_at(std::string_view ptr_val, Type t) {
        if (!ctx_.unboxed.type_needs_drop(t)) return;
        const std::string sym = ctx_.unboxed_uses.record_clear(ctx_.unboxed, t);
        line("call void " + sym + "(ptr " + std::string(ptr_val) + ")");
    }

    void emit_drop_unboxed_at(std::string_view ptr_val, Type t, bool in_lpad) {
        if (!ctx_.unboxed.type_needs_drop(t)) return;
        const std::string sym = ctx_.unboxed_uses.record_drop(ctx_.unboxed, t);
        const std::string args = "ptr " + std::string(ptr_val) + ", i32 %depth";
        if (in_lpad) line("call void " + sym + "(" + args + ")");
        else throwing_call("void", sym, args);
    }

    std::string unboxed_ptr(Index s) {
        if (is_unboxed_borrowed_slot(s)) {
            const std::string p = temp();
            line(p + " = load ptr, ptr " + slot_name(s));
            return p;
        }
        return slot_name(s);
    }

    std::string load_unboxed_val(Index s) {
        const Type t = slot_type(s);
        const std::string p = unboxed_ptr(s);
        const std::string val = temp();
        line(val + " = load " + val_llvm_type(t) + ", ptr " + p);
        return val;
    }

    std::string load_value(Index s) {
        if (ctx_.unboxed.is_unboxed(slot_type(s))) return load_unboxed_val(s);
        return load(s);
    }

    void store_borrowed_ptr(Index dst, std::string_view ptr_val) {
        if (!is_unboxed_borrowed_slot(dst)) invalid("expected borrowed unboxed destination slot");
        line("store ptr " + std::string(ptr_val) + ", ptr " + slot_name(dst));
    }

    void store_unboxed_owned(Index dst, Type type, std::string_view val) {
        if (dst == none) return;
        if (slot_type(dst) != type) invalid("unboxed store type mismatch");
        if (is_unboxed_borrowed_slot(dst)) invalid("cannot store value directly into borrowed slot");
        line("store " + val_llvm_type(type) + ' ' + std::string(val) + ", ptr " + slot_name(dst));
    }

    void find_leaders() {
        leader_.assign(fn_.code.size(), false);
        job_poll_.assign(fn_.code.size(), false);
        if (!leader_.empty()) {
            leader_[0] = true;
        }
        const auto mark = [this](Index target, Index pc) {
            if (target >= fn_.code.size()) {
                invalid("control-flow target out of range");
            }
            leader_[target] = true;
            if (target <= pc && ctx_.ahead_kernels[index_]) job_poll_[target] = true;
        };
        for (Index pc = 0; pc < fn_.code.size(); ++pc) {
            const auto& ins = fn_.code[pc];
            // 재귀 계산은 역방향 점프 하나 없이도 스코프보다 오래 지속될 수 있다.
            if ((ins.op == Op::Call || ins.op == Op::CallIndirect) && ctx_.ahead_kernels[index_]) job_poll_[0] = true;
            if (ins.op == Op::Branch) {
                mark(ins.target, pc);
                mark(ins.otherwise, pc);
            } else if (ins.op == Op::Jump || ins.op == Op::JumpExpired || ins.op == Op::JumpCancelled) {
                mark(ins.target, pc); // 조건 점프는 새 블록으로 이어진다.
            }
        }
    }

    bool types_match(Type a, Type b) const {
        if (a == b) return true;
        if (a.kind == Type::Slice && b.kind == Type::Slice &&
            a.shape < ctx_.module.slices.size() && b.shape < ctx_.module.slices.size()) {
            const SliceShape& sa = ctx_.module.slices[a.shape];
            const SliceShape& sb = ctx_.module.slices[b.shape];
            return sa.element == sb.element && sa.element_unit == sb.element_unit &&
                   sa.element_protected == sb.element_protected;
        }
        if (a.kind == Type::Ref && b.kind == Type::Ref &&
            a.shape < ctx_.module.refs.size() && b.shape < ctx_.module.refs.size()) {
            return ctx_.module.refs[a.shape].element == ctx_.module.refs[b.shape].element;
        }
        return false;
    }

    Type slot_type(Index slot) const {
        if (slot >= fn_.slots.size()) {
            invalid("slot index out of range");
        }
        return fn_.slots[slot];
    }

    Index arg(const Instruction& ins, std::size_t k) const {
        if (k >= ins.args.size()) {
            invalid("missing instruction operand");
        }
        const Index slot = ins.args[k];
        if (slot == none || slot_type(slot) == Type::Unit) {
            invalid("operand has no value slot");
        }
        return slot;
    }

    std::string load(Index slot) {
        const std::string value = temp();
        out_ << "  " << value << " = load " << llvm_type(slot_type(slot)) << ", ptr %s" << slot;
        if (current_dbg_loc_ != 0) out_ << ", !dbg !" << current_dbg_loc_;
        out_ << '\n';
        return value;
    }

    void store(Index dst, Type type, std::string_view value) {
        if (dst == none) {
            return;
        }
        if (!types_match(slot_type(dst), type)) {
            invalid("destination slot type mismatch");
        }
        out_ << "  store " << llvm_type(type) << ' ' << value << ", ptr %s" << dst;
        if (current_dbg_loc_ != 0) out_ << ", !dbg !" << current_dbg_loc_;
        out_ << '\n';
    }

    void clear(Index slot) {
        line("store ptr null, ptr " + slot_name(slot));
    }

    void retain(const std::string& handle, Type type) {
        if (is_counted_text(type)) {
            ctx_.runtime.text_retain = true;
            line("call void @salus_text_retain(ptr " + handle + ")");
            return;
        }
        if (!is_boxed_copy_array(type)) invalid("retain of an uncounted value");
        ctx_.runtime.array_retain = true;
        line("call void @salus_array_retain(ptr " + handle + ")");
    }

    void release(const std::string& handle, Type type) {
        if (is_counted_text(type)) {
            ctx_.runtime.text_release = true;
            line("call void @salus_text_release(ptr " + handle + ")");
            return;
        }
        if (!is_boxed_copy_array(type)) invalid("release of an uncounted value");
        ctx_.runtime.array_release = true;
        line("call void @salus_array_release(ptr " + handle + ")");
    }

    // Salus 패닉을 일으킬 수 있는 호출을 생성한다. 자원을 가진 함수에서는
    // 프레임 정리 패드로 되감기는 invoke가 되고, 생성은 새 정상 반환
    // 블록에서 계속된다. 결과 값 이름을 반환한다
    // (void이면 빈 값).
    std::string throwing_call(const std::string& result_type, std::string_view callee,
                              const std::string& arguments) {
        std::string result;
        std::string prefix;
        if (result_type != "void") {
            result = temp();
            prefix = result + " = ";
        }
        const std::string target = result_type + ' ' + std::string(callee) + '(' + arguments + ')';
        if (!cleanup_) {
            line(prefix + "call " + target);
            return result;
        }
        lpad_used_ = true;
        const std::string next = fresh_label();
        line(prefix + "invoke " + target + " to label %" + next + " unwind label %lpad");
        start_block(next);
        return result;
    }

    // 정상 경로에서 소유된 객체를 파괴한다(null이면 아무 일도 하지 않는다).
    void drop_owned(const std::string& handle) {
        ctx_.runtime.owned_drop = true;
        const auto args = "ptr " + handle + ", i32 %depth";
        if (ctx_.repl) throwing_call("void", "@salus_repl_owned_drop", args + ", i32 0");
        else throwing_call("void", "@salus_owned_drop", args);
    }

    // 임의 타입의 값을 저장한다. 복사 배열 값은 슬롯의
    // 계수 참조를 대체한다. 빌린 값은 먼저 retain하고, 소유된 값은
    // 이전하며, 이전 참조는 그 뒤에 release한다.
    void assign(Index dst, Type type, const std::string& value, bool owned) {
        if (!is_counted(type)) {
            store(dst, type, value);
            return;
        }
        if (dst == none) {
            if (owned) {
                release(value, type);
            }
            return;
        }
        if (!types_match(slot_type(dst), type)) {
            invalid("destination slot type mismatch");
        }
        if (!owned) {
            retain(value, type);
        }
        const std::string old = temp();
        line(old + " = load ptr, ptr " + slot_name(dst));
        line("store ptr " + value + ", ptr " + slot_name(dst));
        release(old, type);
    }

    // 새로 만든 소유 객체를 목적지에 두거나, 결과가 버려지면
    // drop한다.
    void place_owned(Index dst, Type type, const std::string& handle) {
        if (dst == none) {
            drop_owned(handle);
            return;
        }
        store(dst, type, handle);
    }

    std::pair<std::string, std::string> text_parts(const std::string& text) {
        const std::string data_field = temp();
        const std::string data = temp();
        const std::string size_field = temp();
        const std::string size = temp();
        const std::string header(kTextHeader);
        line(data_field + " = getelementptr inbounds " + header + ", ptr " + text + ", i32 0, i32 1");
        line(data + " = load ptr, ptr " + data_field);
        line(size_field + " = getelementptr inbounds " + header + ", ptr " + text + ", i32 0, i32 2");
        line(size + " = load i64, ptr " + size_field);
        return {data, size};
    }

    void hit(std::string_view point, Position pos) {
        if (!ctx_.hits) {
            return;
        }
        if (ctx_.located()) {
            // 경로 상수와 파일 번호를 함께 넘긴다. 형식은 MIR VM과 같은 trace_hit.hpp의 JSON 줄이다.
            const std::uint32_t file = ctx_.file_of(pos);
            ctx_.runtime.hit_at = true;
            line("call void @salus_hit_at(ptr " + ctx_.pool.c_string(point) + ", ptr " +
                 ctx_.pool.c_string(ctx_.source_of({pos.line, pos.column, file})) + ", i32 " + std::to_string(file) +
                 ", " + position_args(pos) + ")");
            return;
        }
        ctx_.runtime.hit = true;
        line("call void @salus_hit(ptr " + ctx_.pool.c_string(point) + ", " + position_args(pos) + ")");
    }

    void fail_ptr(Position pos, const std::string& text) {
        const std::string source = ctx_.pool.c_string(ctx_.source_of(pos));
        const std::string arguments = "ptr " + source + ", " + position_args(pos) + ", ptr " + text;
        if (ctx_.owning && !ctx_.repl) {
            ctx_.runtime.raise = true;
            throwing_call("void", "@salus_raise", arguments);
        } else {
            ctx_.runtime.fail = true;
            if (ctx_.repl) throwing_call("void", "@salus_fail", arguments);
            else line("call void @salus_fail(" + arguments + ")");
        }
        line("unreachable");
        open_ = false;
    }

    void fail(Position pos, std::string_view message) {
        fail_ptr(pos, ctx_.pool.c_string(message));
    }

    // `ok`가 성립하면 새 블록에서 계속하고, 그렇지 않으면 보고 후 종료한다.
    void check(const std::string& ok, Position pos, std::string_view panic, std::string_view message) {
        const std::string pass = fresh_label();
        const std::string reject = fresh_label();
        line("br i1 " + ok + ", label %" + pass + ", label %" + reject);
        start_block(reject);
        if (!panic.empty()) {
            hit(panic, pos);
        }
        fail(pos, message);
        start_block(pass);
    }

    std::string finite_f64(const std::string& value) {
        ctx_.runtime.fabs = true;
        const std::string magnitude = temp();
        const std::string finite = temp();
        line(magnitude + " = call double @llvm.fabs.f64(double " + value + ")");
        line(finite + " = fcmp olt double " + magnitude + ", " +
             double_bits(std::numeric_limits<double>::infinity()));
        return finite;
    }

    // `value`가 유한한 f64가 아니면 실패한다.
    void require_finite(const std::string& value, Position pos, std::string_view message) {
        check(finite_f64(value), pos, "", message);
    }

    void require_finite32(const std::string& value, Position pos, std::string_view message) {
        const std::string bits = temp();
        const std::string exponent = temp();
        const std::string finite = temp();
        line(bits + " = bitcast float " + value + " to i32");
        line(exponent + " = and i32 " + bits + ", 2139095040"); // IEEE binary32 exponent bits
        line(finite + " = icmp ne i32 " + exponent + ", 2139095040");
        check(finite, pos, "", message);
    }

    std::string extend_unsigned(Index src, Type target) {
        const Type source = slot_type(src);
        const bool unsigned_like = is_unsigned_integer(source) || source == Type::Char;
        const bool widens =
            (source == Type::U8 &&
             (target == Type::U16 || target == Type::U32 || target == Type::U64 || target == Type::USize ||
              target == Type::I16 || target == Type::I32 || target == Type::I64 || target == Type::Char)) ||
            (source == Type::U16 &&
             (target == Type::U32 || target == Type::U64 || target == Type::USize ||
              target == Type::I32 || target == Type::I64)) ||
            (source == Type::U32 &&
             (target == Type::U64 || target == Type::USize || target == Type::I64)) ||
            (source == Type::USize && target == Type::U64) ||
            (source == Type::Char &&
             (target == Type::U32 || target == Type::U64 || target == Type::USize));
        if (!unsigned_like || source == Type::U64 || !widens)
            invalid("expected lossless unsigned integer widening");
        const std::string value = load(src);
        const std::string src_ll = llvm_type(source);
        const std::string dst_ll = llvm_type(target);
        if (src_ll == dst_ll) return value;
        const std::string result = temp();
        line(result + " = zext " + src_ll + ' ' + value + " to " + dst_ll);
        return result;
    }

    void instruction(const Instruction& ins) {
        switch (ins.op) {
        case Op::Integer:
            if (slot_type(ins.dst) == Type::RawPtr) {
                store(ins.dst, Type::RawPtr,
                      ins.integer == 0 ? std::string("null")
                                       : ("inttoptr (i64 " + std::to_string(ins.integer) + " to ptr)"));
            } else {
                store(ins.dst, slot_type(ins.dst), std::to_string(ins.integer));
            }
            return;
        case Op::Float:
            if (slot_type(ins.dst) == Type::F32) {
                if (!std::isfinite(ins.number32))
                    fail(ins.pos, "numeric overflow: the numeric literal is not a finite f32");
                else
                    store(ins.dst, Type::F32, float32_bits(ins.number32));
                return;
            }
            if (!std::isfinite(ins.number)) {
                fail(ins.pos, "numeric overflow: the numeric literal is not a finite f64");
                return;
            }
            store(ins.dst, Type::F64, double_bits(ins.number));
            return;
        case Op::ExplicitNonfinite:
            if (slot_type(ins.dst) == Type::F32) store(ins.dst, Type::F32, float32_bits(ins.number32));
            else store(ins.dst, Type::F64, double_bits(ins.number));
            return;
        case Op::FloatMin:
        case Op::FloatMax:
            float_bound(ins);
            return;
        case Op::FloatIsNan: {
            const auto value = load(arg(ins, 0));
            const auto result = temp();
            line(result + " = fcmp uno double " + value + ", " + value);
            store(ins.dst, Type::Bool, result);
            return;
        }
        case Op::FloatIsFinite:
            store(ins.dst, Type::Bool, finite_f64(load(arg(ins, 0))));
            return;
        case Op::Boolean:
            store(ins.dst, Type::Bool, ins.integer != 0 ? "true" : "false");
            return;
        case Op::String:
            if (ctx_.repl) {
                // 결과가 공유 라이브러리의 리터럴보다 오래 살 수 있으므로 호스트가 소유하는 값으로 복사한다.
                const auto value = throwing_call("ptr", "@salus_repl_text_literal",
                    "ptr " + ctx_.pool.bytes(ins.text) + ", i64 " + std::to_string(ins.text.size()));
                assign(ins.dst, Type::Text, value, true);
            } else {
                // 불멸 리터럴 헤더이므로 소유권 이전은 아무 일도 하지 않는다.
                assign(ins.dst, Type::Text, ctx_.pool.text(ins.text), true);
            }
            return;
        case Op::Format:
            format(ins);
            return;
        case Op::LiveIo:
            live_call(ins);
            return;
        case Op::ReadLine:
            text_call(ins, "@salus_read_line", ctx_.runtime.read_line, Type::Text, {});
            return;
        case Op::TextField:
            text_call(ins, "@salus_text_field", ctx_.runtime.text_field, Type::Text, {Type::Text, Type::Text, Type::I32});
            return;
        case Op::TextFieldCount:
            text_call(ins, "@salus_text_field_count", ctx_.runtime.text_field_count, Type::I32, {Type::Text, Type::Text});
            return;
        case Op::TextByteLen:
            text_call(ins, "@salus_text_byte_len", ctx_.runtime.text_byte_len, Type::I32, {Type::Text});
            return;
        case Op::TextContainsOnly:
            text_call(ins, "@salus_text_contains_only", ctx_.runtime.text_contains_only, Type::Bool, {Type::Text, Type::Text});
            return;
        case Op::TextTrim:
            text_call(ins, "@salus_text_trim", ctx_.runtime.text_trim, Type::Text, {Type::Text});
            return;
        case Op::TextContains:
            text_call(ins, "@salus_text_contains", ctx_.runtime.text_contains, Type::Bool, {Type::Text, Type::Text});
            return;
        case Op::TextStartsWith:
            text_call(ins, "@salus_text_starts_with", ctx_.runtime.text_starts_with, Type::Bool, {Type::Text, Type::Text});
            return;
        case Op::TextEndsWith:
            text_call(ins, "@salus_text_ends_with", ctx_.runtime.text_ends_with, Type::Bool, {Type::Text, Type::Text});
            return;
        case Op::TextReplace:
            text_call(ins, "@salus_text_replace", ctx_.runtime.text_replace, Type::Text, {Type::Text, Type::Text, Type::Text});
            return;
        case Op::TextByteAt:
            text_call(ins, "@salus_text_byte_at", ctx_.runtime.text_byte_at, Type::I32, {Type::Text, Type::I32});
            return;
        case Op::TextSlice:
            text_call(ins, "@salus_text_slice", ctx_.runtime.text_slice, Type::Text, {Type::Text, Type::I32, Type::I32});
            return;
        case Op::TextIndexOf:
            text_call(ins, "@salus_text_index_of", ctx_.runtime.text_index_of, Type::I32, {Type::Text, Type::Text});
            return;
        case Op::CodeValid: {
            ctx_.runtime.text_valid_code = true;
            const Index text_slot = arg(ins, 0);
            if (slot_type(text_slot) != Type::Text) invalid("code valid operand type mismatch");
            const std::string raw = temp();
            line(raw + " = call i32 @salus_text_valid_code(ptr " + load(text_slot) + ", i32 " +
                 std::to_string(ins.integer) + ")");
            const std::string flag = temp();
            line(flag + " = icmp ne i32 " + raw + ", 0");
            store(ins.dst, Type::Bool, flag);
            return;
        }
        case Op::IntUnitConvertOk:
        case Op::IntUnitConvertValue: {
            const bool value_op = ins.op == Op::IntUnitConvertValue;
            if (ins.args.size() != 1 && ins.args.size() != 2)
                invalid("invalid integer unit conversion operands");
            const Index src = arg(ins, 0);
            const Type src_type = slot_type(src);
            if (src_type != Type::I32 && src_type != Type::I64)
                invalid("invalid integer unit conversion source type");
            if (value_op ? (slot_type(ins.dst) != src_type) : (slot_type(ins.dst) != Type::Bool))
                invalid("invalid integer unit conversion destination type");
            const bool round = ins.args.size() == 2;
            if (round && slot_type(arg(ins, 1)) != Type::I32)
                invalid("invalid rounding mode type");
            const bool is_i64 = src_type == Type::I64;
            if (is_i64) (round ? ctx_.runtime.i64_round_convert : ctx_.runtime.i64_checked_convert) = true;
            else (round ? ctx_.runtime.i32_round_convert : ctx_.runtime.i32_checked_convert) = true;
            const std::string callee = is_i64
                ? (round ? "@salus_i64_round_convert" : "@salus_i64_checked_convert")
                : (round ? "@salus_i32_round_convert" : "@salus_i32_checked_convert");
            const std::string val_ty = is_i64 ? "i64" : "i32";
            std::string call_args = val_ty + " " + load(src) +
                ", i64 " + std::to_string(static_cast<std::int64_t>(ins.unit_ratio_num)) +
                ", i64 " + std::to_string(static_cast<std::int64_t>(ins.unit_ratio_den)) +
                ", i32 " + std::to_string(static_cast<std::int32_t>(ins.integer));
            if (round) call_args += ", i32 " + load(arg(ins, 1));
            call_args += ", ptr " + (value_op ? slot_name(ins.dst) : std::string("null"));
            const std::string raw = temp();
            line(raw + " = call i32 " + callee + "(" + call_args + ")");
            if (!value_op) {
                const std::string flag = temp();
                line(flag + " = icmp ne i32 " + raw + ", 0");
                store(ins.dst, Type::Bool, flag);
            }
            return;
        }
        case Op::TextParseIntOk: {
            ctx_.runtime.text_parse_int_ok = true;
            const Index text_slot = arg(ins, 0);
            if (slot_type(text_slot) != Type::Text) invalid("text parse operand type mismatch");
            const std::string raw = temp();
            line(raw + " = call i32 @salus_text_parse_int_ok(ptr " + load(text_slot) + ", i32 " +
                 std::to_string(ins.integer) + ")");
            const std::string flag = temp();
            line(flag + " = icmp ne i32 " + raw + ", 0");
            store(ins.dst, Type::Bool, flag);
            return;
        }
        case Op::TextParseIntValue: {
            ctx_.runtime.text_parse_int_value = true;
            const Index text_slot = arg(ins, 0);
            if (slot_type(text_slot) != Type::Text) invalid("text parse operand type mismatch");
            const std::string raw = temp();
            line(raw + " = call i64 @salus_text_parse_int_value(ptr " + load(text_slot) + ", i32 " +
                 std::to_string(ins.integer) + ")");
            const Type target = slot_type(ins.dst);
            if (target == Type::I64) {
                store(ins.dst, target, raw);
            } else if (target == Type::F32) {
                const std::string bits = temp();
                line(bits + " = trunc i64 " + raw + " to i32");
                const std::string fp = temp();
                line(fp + " = bitcast i32 " + bits + " to float");
                store(ins.dst, target, fp);
            } else {
                const std::string narrowed = temp();
                line(narrowed + " = trunc i64 " + raw + " to " + llvm_type(target));
                store(ins.dst, target, narrowed);
            }
            return;
        }
        case Op::Copy:
        case Op::Bind:
            copy(ins);
            return;
        case Op::Unary:
            unary(ins);
            return;
        case Op::Binary:
            binary(ins);
            return;
        case Op::ToFloat: {
            const Index src = arg(ins, 0);
            const Type source = slot_type(src);
            const Type target = slot_type(ins.dst);
            if (target == Type::F32) {
                if (source != Type::I8 && source != Type::I16 && source != Type::U8 && source != Type::U16)
                    invalid("ToFloat to f32 requires i8, i16, u8 or u16");
            } else if (target != Type::F64 ||
                       ((!is_signed_integer(source) || source == Type::I64) &&
                        (!is_unsigned_integer(source) || source == Type::U64 || source == Type::USize) &&
                        source != Type::F32)) {
                invalid("ToFloat requires an integer or f32 operand");
            }
            const std::string value = load(src);
            const std::string result = temp();
            const std::string opcode = source == Type::F32 ? "fpext"
                                     : is_signed_integer(source) ? "sitofp" : "uitofp";
            line(result + " = " + opcode + " " +
                 llvm_type(source) + ' ' + value + " to " + llvm_type(target));
            store(ins.dst, target, result);
            return;
        }
        case Op::WidenSigned: {
            const Index src = arg(ins, 0);
            const Type source = slot_type(src);
            const Type target = slot_type(ins.dst);
            const bool valid =
                (source == Type::I8 && (target == Type::I16 || target == Type::I32 || target == Type::I64)) ||
                (source == Type::I16 && (target == Type::I32 || target == Type::I64)) ||
                (source == Type::I32 && target == Type::I64);
            if (!valid)
                invalid("expected lossless signed integer widening");
            const std::string value = load(src);
            const std::string result = temp();
            line(result + " = sext " + llvm_type(source) + ' ' + value + " to " + llvm_type(target));
            store(ins.dst, target, result);
            return;
        }
        case Op::WidenUnsigned: {
            const Type target = slot_type(ins.dst);
            store(ins.dst, target, extend_unsigned(arg(ins, 0), target));
            return;
        }
        case Op::NarrowI32U8: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::I32 || slot_type(ins.dst) != Type::U8)
                invalid("expected i32-to-byte narrowing");
            const std::string value = load(src);
            const std::string result = temp();
            line(result + " = trunc i32 " + value + " to i8");
            store(ins.dst, Type::U8, result);
            return;
        }
        case Op::Scale:
            scale(ins);
            return;
        case Op::ScaleI32: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::I32 || slot_type(ins.dst) != Type::I32 ||
                ins.integer <= 0 || ins.integer > i32_unit_scale_limit) invalid("invalid i32 unit scale");
            const std::string value = load(src);
            const std::string wide = temp();
            const std::string product = temp();
            line(wide + " = sext i32 " + value + " to i64");
            line(product + " = mul nsw i64 " + wide + ", " + std::to_string(ins.integer));
            store(ins.dst, Type::I32, checked_i32(product, ins.pos, "i32 unit conversion overflow"));
            return;
        }
        case Op::ScaleI64: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::I64 || slot_type(ins.dst) != Type::I64 ||
                ins.i64_scale == 0 || ins.i64_scale > i64_unit_scale_limit) invalid("invalid i64 unit scale");
            const std::string value = load(src);
            const std::string wide = temp();
            const std::string product = temp();
            const std::string result = temp();
            const std::string back = temp();
            const std::string ok = temp();
            line(wide + " = sext i64 " + value + " to i128");
            line(product + " = mul nsw i128 " + wide + ", " + std::to_string(ins.i64_scale));
            line(result + " = trunc i128 " + product + " to i64");
            line(back + " = sext i64 " + result + " to i128");
            line(ok + " = icmp eq i128 " + back + ", " + product);
            check(ok, ins.pos, "panic.integer-overflow", "i64 unit conversion overflow");
            store(ins.dst, Type::I64, result);
            return;
        }
        case Op::DurationFromSeconds: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::F64 || slot_type(ins.dst) != Type::I64)
                invalid("invalid Duration conversion types");
            ctx_.runtime.duration_from_seconds = true;
            const std::string seconds = load(src);
            const std::string status = temp();
            const std::string finite = temp();
            const std::string in_range = temp();
            line(status + " = call i32 @salus_duration_from_secs(double " + seconds + ", ptr " + slot_name(ins.dst) + ")");
            line(finite + " = icmp ne i32 " + status + ", " + std::to_string(static_cast<int>(DurationError::NonFinite)));
            check(finite, ins.pos, "panic.float-overflow", duration_error(DurationError::NonFinite));
            line(in_range + " = icmp eq i32 " + status + ", 0");
            check(in_range, ins.pos, "panic.integer-overflow", duration_error(DurationError::Overflow));
            return;
        }
        case Op::Protect: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::Text) {
                invalid("Protect operand must be text");
            }
            assign(ins.dst, Type::Phi, load(src), false); // 빌린 텍스트를 공유한다.
            return;
        }
        case Op::Reveal: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::Phi) {
                invalid("Reveal operand must be Phi");
            }
            assign(ins.dst, Type::Text, load(src), false);
            return;
        }
        case Op::MakeRange: case Op::RangeHasNext: case Op::RangeTake:
            range(ins);
            return;
        case Op::MakeArray:
        case Op::RepeatArray:
            make_array(ins);
            return;
        case Op::IndexArray: case Op::TakeElement:
            index_array(ins);
            return;
        case Op::ArraySet:
            array_set(ins);
            return;
        case Op::ArrayDetach:
            array_detach(ins);
            return;
        case Op::MakeSlice:
            make_slice(ins);
            return;
        case Op::SliceLen:
            slice_len(ins);
            return;
        case Op::SliceIndex:
            slice_index(ins);
            return;
        case Op::SliceSet:
            slice_set(ins);
            return;
        case Op::MakeStruct:
            make_struct(ins);
            return;
        case Op::ArcWrap: case Op::ArcClone: case Op::ArcBorrow: {
            const Index src = arg(ins, 0);
            const Type type = slot_type(ins.dst);
            ctx_.runtime.arc = true;
            if (ins.op == Op::ArcBorrow) {
                const std::string box = temp();
                line(box + " = call ptr @salus_arc_borrow(ptr " + load(src) + ")");
                store(ins.dst, type, box);
            } else {
                forbid_class_c_alloc(ins.pos, ins.op == Op::ArcWrap ? "Arc::new" : "Arc::clone");
                const auto operation = ins.op == Op::ArcWrap ? "@salus_arc_wrap" : "@salus_arc_clone";
                const std::string handle = throwing_call("ptr", operation, "ptr " + load(src));
                if (ins.op == Op::ArcWrap) clear(src);
                place_owned(ins.dst, type, handle);
            }
            return;
        }
        case Op::VecLen:
        case Op::VecPush:
        case Op::VecSet:
        case Op::VecElement:
        case Op::VecIndex:
        case Op::VecRemove:
        case Op::VecSwapRemove:
        case Op::VecRetainKeep:
        case Op::VecRetainReject:
        case Op::VecRetainFinish:
            vector_operation(ins);
            return;
        case Op::Field:
        case Op::TakeField:
            field(ins);
            return;
        case Op::StoreField:
            store_field(ins);
            return;
        case Op::Drop:
            drop(ins);
            return;
        case Op::ChannelNew:
            ctx_.runtime.channel_new = true;
            task_call(ins, "@salus_channel_new", Type::Channel, {Type::I32});
            return;
        case Op::Send:
            emit_channel_send(ins);
            return;
        case Op::Receive:
            emit_channel_recv(ins);
            return;
        case Op::ScopeOpen:
            ctx_.runtime.scope_open = true;
            task_call(ins, "@salus_scope_open", Type::TaskScope, {});
            return;
        case Op::ScopeJoin:
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_join", ctx_.runtime.coro_req_join, Type::Unit,
                              {Type::TaskScope});
            } else {
                ctx_.runtime.scope_join = true;
                task_call(ins, "@salus_scope_join", Type::Unit, {Type::TaskScope});
            }
            return;
        case Op::NextJob:
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_next_job", ctx_.runtime.coro_req_next_job, Type::I32,
                              {Type::TaskScope});
            } else {
                ctx_.runtime.job_next = true;
                task_call(ins, "@salus_job_next", Type::I32, {Type::TaskScope});
            }
            return;
        case Op::TimedOpen:
            ctx_.runtime.timed_open = true;
            task_call(ins, "@salus_timed_open", Type::TaskScope, {Type::I32});
            return;
        case Op::ScopeClose:
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_close", ctx_.runtime.coro_req_close, Type::Bool,
                              {Type::TaskScope});
            } else {
                ctx_.runtime.scope_close = true;
                task_call(ins, "@salus_scope_close", Type::Bool, {Type::TaskScope});
            }
            return;
        case Op::ClockNow:
            ctx_.runtime.clock_now = true;
            task_call(ins, "@salus_clock_now", Type::I32, {});
            return;
        case Op::SleepUntil:
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_sleep", ctx_.runtime.coro_req_sleep, Type::Unit,
                              {Type::I32});
            } else {
                ctx_.runtime.sleep_until = true;
                task_call(ins, "@salus_sleep_until", Type::Unit, {Type::I32});
            }
            return;
        case Op::CellAddress:
            store(ins.dst, Type::CellRef, ins.target == none ? slot_name(ins.args.at(0)) :
                owned_cell(load(ins.args.at(0)), std::to_string(ins.target)));
            return;
        case Op::CellRead: {
            const Type elem = slot_type(ins.dst);
            const std::string addr = load(ins.args.at(0));
            const std::string value = temp();
            line(value + " = load " + val_llvm_type(elem) + ", ptr " + addr);
            if (ctx_.unboxed.is_unboxed(elem)) store_unboxed_owned(ins.dst, elem, value);
            else assign(ins.dst, elem, value, false);
            return;
        }
        case Op::CellWrite: {
            const Type elem = slot_type(ins.args.at(1));
            const bool boxed_owned = owns_type(elem) && !ctx_.unboxed.is_unboxed(elem);
            const std::string addr = load(ins.args.at(0));
            std::string old;
            if (boxed_owned || is_counted(elem)) {
                old = temp();
                line(old + " = load ptr, ptr " + addr);
            }
            const std::string next = load_value(ins.args.at(1));
            if (is_counted(elem)) retain(next, elem);
            line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + addr);
            if (boxed_owned) {
                clear(ins.args.at(1));
                drop_owned(old);
            } else if (is_counted(elem)) {
                release(old, elem);
            }
            return;
        }
        case Op::CellSwap: {
            const Type elem = slot_type(ins.dst);
            const bool boxed_owned = owns_type(elem) && !ctx_.unboxed.is_unboxed(elem);
            const std::string addr = load(arg(ins, 0));
            const std::string old = temp();
            line(old + " = load " + val_llvm_type(elem) + ", ptr " + addr);
            const std::string next = load_value(ins.args.at(1));
            if (is_counted(elem)) retain(next, elem);
            line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + addr);
            if (boxed_owned) clear(ins.args.at(1));
            if (ctx_.unboxed.is_unboxed(elem)) store_unboxed_owned(ins.dst, elem, old);
            else if (boxed_owned) place_owned(ins.dst, elem, old);
            else assign(ins.dst, elem, old, true);
            return;
        }
        case Op::RefAddress:
            ref_address(ins);
            return;
        case Op::RefField:
            ref_field(ins);
            return;
        case Op::RefIndex:
            ref_index(ins);
            return;
        case Op::RefRead:
            ref_read(ins);
            return;
        case Op::RefWrite:
            ref_write(ins);
            return;
        case Op::RawPtrFromRef:
            raw_ptr_from_ref(ins);
            return;
        case Op::RawPtrNull:
            if (ins.dst != none) store(ins.dst, Type::RawPtr, "null");
            return;
        case Op::RawPtrIsNull: {
            const std::string p = load(arg(ins, 0));
            const std::string res = temp();
            line(res + " = icmp eq ptr " + p + ", null");
            store(ins.dst, Type::Bool, res);
            return;
        }
        case Op::RawPtrRead:
            raw_ptr_read(ins);
            return;
        case Op::RawPtrWrite:
            raw_ptr_write(ins);
            return;
        case Op::SliceFromRawParts:
            slice_from_raw_parts(ins);
            return;
        case Op::FnRef:
            fn_ref(ins);
            return;
        case Op::CallIndirect:
            call_indirect(ins);
            return;
        case Op::MutexNew:
        case Op::RwLockNew:
            emit_sync_new(ins);
            return;
        case Op::MutexIsPoisoned:
        case Op::RwLockIsPoisoned: {
            const bool is_mtx = ins.op == Op::MutexIsPoisoned;
            if (is_mtx) ctx_.runtime.sync_mutex = true;
            else ctx_.runtime.sync_rwlock = true;
            const std::string raw = temp();
            line(raw + " = call i32 " + std::string(is_mtx ? "@salus_mutex_is_poisoned" : "@salus_rwlock_is_poisoned") +
                 "(ptr " + load(arg(ins, 0)) + ")");
            const std::string b = temp();
            line(b + " = icmp ne i32 " + raw + ", 0");
            store(ins.dst, Type::Bool, b);
            return;
        }
        case Op::MutexClearPoison:
        case Op::RwLockClearPoison: {
            const bool is_mtx = ins.op == Op::MutexClearPoison;
            if (is_mtx) ctx_.runtime.sync_mutex = true;
            else ctx_.runtime.sync_rwlock = true;
            line("call void " + std::string(is_mtx ? "@salus_mutex_clear_poison" : "@salus_rwlock_clear_poison") +
                 "(ptr " + load(arg(ins, 0)) + ")");
            return;
        }
        case Op::MutexLock:
        case Op::MutexTryLock:
        case Op::MutexIntoInner:
        case Op::RwLockRead:
        case Op::RwLockTryRead:
        case Op::RwLockWrite:
        case Op::RwLockTryWrite:
        case Op::RwLockIntoInner:
            emit_sync_acquire(ins);
            return;
        case Op::GuardGet:
        case Op::GuardSet:
        case Op::GuardReplace:
            emit_guard_op(ins);
            return;
        case Op::SecretNew: {
            forbid_class_c_alloc(ins.pos, "Secret::new");
            ctx_.runtime.secret_ops = true;
            const Index src = arg(ins, 0);
            const Type src_t = slot_type(src);
            std::string obj;
            if (src_t == Type::Text) {
                obj = temp();
                line(obj + " = call ptr @salus_secret_from_text(ptr " + load(src) + ", i32 " +
                     std::to_string(ins.integer != 0 ? 1 : 0) + ")");
            } else if (src_t.kind == Type::Struct) {
                const std::string moved = load(src);
                clear(src);
                obj = temp();
                line(obj + " = call ptr @salus_secret_from_bytes(ptr " + moved + ")");
            } else if (src_t.kind == Type::Array) {
                const std::int32_t arr_len = shape_of(ctx_.module, src_t).length;
                if (ctx_.unboxed.is_unboxed_array(src_t)) {
                    const std::string tmp_ptr = "%secret.tmp." + std::to_string(current_pc_);
                    const std::string arr_ty = ctx_.unboxed.val_type(src_t);
                    const std::string loaded = temp();
                    line(loaded + " = load " + arr_ty + ", ptr " + unboxed_ptr(src));
                    line("store " + arr_ty + ' ' + loaded + ", ptr " + tmp_ptr);
                    obj = temp();
                    line(obj + " = call ptr @salus_secret_from_raw(ptr " + tmp_ptr + ", i64 " +
                         std::to_string(arr_len) + ")");
                } else {
                    obj = temp();
                    line(obj + " = call ptr @salus_secret_from_u8_array(ptr " + load(src) + ", i32 " +
                         std::to_string(arr_len) + ")");
                }
            } else {
                const std::string tmp_ptr = "%secret.tmp." + std::to_string(current_pc_);
                const std::string val = load(src);
                line("store " + llvm_type(src_t) + ' ' + val + ", ptr " + tmp_ptr);
                const std::int64_t byte_size =
                    (src_t == Type::I8 || src_t == Type::U8) ? 1 :
                    (src_t == Type::I16 || src_t == Type::U16) ? 2 :
                    (src_t == Type::I32 || src_t == Type::U32) ? 4 : 8;
                obj = temp();
                line(obj + " = call ptr @salus_secret_from_raw(ptr " + tmp_ptr + ", i64 " +
                     std::to_string(byte_size) + ")");
            }
            place_owned(ins.dst, slot_type(ins.dst), obj);
            return;
        }
        case Op::SecretCtEq: {
            ctx_.runtime.secret_ops = true;
            const std::string r = temp();
            line(r + " = call i32 @salus_secret_ct_eq(ptr " + load(arg(ins, 0)) + ", ptr " + load(arg(ins, 1)) + ")");
            const std::string b = temp();
            line(b + " = icmp ne i32 " + r + ", 0");
            store(ins.dst, Type::Bool, b);
            return;
        }
        case Op::SecretByteLen: {
            ctx_.runtime.secret_ops = true;
            const std::string r = temp();
            line(r + " = call i32 @salus_secret_byte_len(ptr " + load(arg(ins, 0)) + ")");
            store(ins.dst, Type::I32, r);
            return;
        }
        case Op::SecretTryMlock: {
            ctx_.runtime.secret_ops = true;
            const std::string r = temp();
            line(r + " = call i32 @salus_secret_try_mlock(ptr " + load(arg(ins, 0)) + ")");
            const std::string b = temp();
            line(b + " = icmp ne i32 " + r + ", 0");
            store(ins.dst, Type::Bool, b);
            return;
        }
        case Op::PatientIdNew: {
            ctx_.runtime.patient_id_ops = true;
            const std::string res = temp();
            line(res + " = call ptr @salus_patient_id_normalize(ptr " + load(arg(ins, 0)) + ")");
            assign(ins.dst, Type::PatientId, res, true);
            return;
        }
        case Op::PatientIdEq: {
            ctx_.runtime.patient_id_ops = true;
            const std::string r = temp();
            line(r + " = call i32 @salus_patient_id_ct_eq(ptr " + load(arg(ins, 0)) + ", ptr " + load(arg(ins, 1)) + ")");
            const std::string b = temp();
            line(b + " = icmp ne i32 " + r + ", 0");
            store(ins.dst, Type::Bool, b);
            return;
        }
        case Op::PatientIdIsEmpty: {
            ctx_.runtime.patient_id_ops = true;
            const std::string r = temp();
            line(r + " = call i32 @salus_patient_id_is_empty(ptr " + load(arg(ins, 0)) + ")");
            const std::string b = temp();
            line(b + " = icmp ne i32 " + r + ", 0");
            store(ins.dst, Type::Bool, b);
            return;
        }
        case Op::AtomicNew:
            ctx_.runtime.atomic_new = true;
            task_call(ins, "@salus_atomic_new", Type::Atomic, {Type::I32});
            return;
        case Op::AtomicLoad:
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_load", ctx_.runtime.coro_req_load, Type::I32, {Type::Atomic});
            } else {
                ctx_.runtime.atomic_load = true;
                task_call(ins, "@salus_atomic_load", Type::I32, {Type::Atomic});
            }
            return;
        case Op::AtomicStore:
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_store", ctx_.runtime.coro_req_store, Type::Unit,
                              {Type::Atomic, Type::I32});
            } else {
                ctx_.runtime.atomic_store = true;
                task_call(ins, "@salus_atomic_store", Type::Unit, {Type::Atomic, Type::I32});
            }
            return;
        case Op::JumpExpired:
        case Op::JumpCancelled:
            poll_jump(ins);
            return;
        case Op::CancelReturn:
            cancel_return(ins);
            return;
        case Op::Spawn: case Op::SpawnJob:
            spawn(ins);
            return;
        case Op::Supervise:
            supervise(ins);
            return;
        case Op::MakePoint:
            make_point(ins);
            return;
        case Op::AffineFlip:
            affine_flip(ins);
            return;
        case Op::ApplyAffine:
            apply_affine(ins);
            return;
        case Op::Distance:
            distance(ins);
            return;
        case Op::ExternCall: {
            const auto& ext = ctx_.module.externs.at(ins.target);
            if (ins.args.size() != ext.params.size()) invalid("extern call arity mismatch");
            bool any_borrowed = false;
            for (const bool b : ext.param_borrowed) {
                if (b) {
                    any_borrowed = true;
                    break;
                }
            }
            const bool is_aead_n =
                !any_borrowed &&
                (ext.name == "salus_rt_crypto_aead_seal_hex_n" ||
                 ext.name == "salus_rt_crypto_aead_open_str_n" ||
                 ext.name == "salus_rt_crypto_aead_seal_bytes_hex_n" ||
                 ext.name == "salus_rt_crypto_aead_open_bytes_hex_n") &&
                ext.params.size() == 8 &&
                ext.params[0] == Type::Text && ext.params[1] == Type::I64 &&
                ext.params[2] == Type::Text && ext.params[3] == Type::I64 &&
                ext.params[4] == Type::Text && ext.params[5] == Type::I64 &&
                ext.params[6] == Type::Text && ext.params[7] == Type::I64;
            std::string aead_text_len[4];
            struct BorrowedMarshal {
                Index slot = none;
                Type type{};
                std::string tmp_ptr;
                bool exclusive = false;
            };
            std::string args;
            std::vector<std::string> allocated_cstrs;
            std::vector<std::string> allocated_secret_cstrs;
            std::vector<BorrowedMarshal> marshals;
            const bool is_audit_cp_secret =
                ext.name == "salus_rt_audit_write_checkpoint_secret" ||
                ext.name == "salus_rt_audit_verify_with_checkpoint_secret";
            const auto is_secret_key_text_arg = [&](Index param_idx) {
                if (param_idx == 0 &&
                    (ext.name == "salus_rt_crypto_hmac_blake2b_hex_n" ||
                     ext.name == "salus_rt_crypto_hmac_sha256_hex_n" ||
                     ext.name == "salus_rt_crypto_aead_seal_hex_n" ||
                     ext.name == "salus_rt_crypto_aead_open_str_n" ||
                     ext.name == "salus_rt_crypto_aead_seal_bytes_hex_n" ||
                     ext.name == "salus_rt_crypto_aead_open_bytes_hex_n")) {
                    return true;
                }
                if (param_idx == 2 &&
                    (ext.name == "salus_rt_audit_write_checkpoint" ||
                     ext.name == "salus_rt_audit_verify_with_checkpoint")) {
                    return true;
                }
                return false;
            };
            std::string audit_secret_key_cstr;
            for (Index i = 0; i < ext.params.size(); ++i) {
                if (i > 0) args += ", ";
                const Type pt = ext.params[i];
                const bool borrowed = i < ext.param_borrowed.size() && ext.param_borrowed[i];
                if (borrowed) {
                    const Index src = arg(ins, i);
                    if (pt.kind == Type::Struct && pt.shape < ctx_.module.structures.size() &&
                        ctx_.module.structures[pt.shape].is_secret) {
                        forbid_class_c_alloc(ins.pos, "FFI wiped secret conversion");
                        ctx_.runtime.secret_cstr = true;
                        const std::string cptr = temp();
                        line(cptr + " = call ptr @salus_secret_cstr_alloc(ptr " + load(src) + ")");
                        allocated_secret_cstrs.push_back(cptr);
                        if (is_audit_cp_secret && i == 2) audit_secret_key_cstr = cptr;
                        args += "ptr " + cptr;
                    } else if (pt == Type::PatientId) {
                        forbid_class_c_alloc(ins.pos, "FFI wiped PatientId conversion");
                        ctx_.runtime.secret_cstr = true;
                        const std::string cptr = temp();
                        line(cptr + " = call ptr @salus_text_secret_cstr_alloc(ptr " + load(src) + ")");
                        allocated_secret_cstrs.push_back(cptr);
                        args += "ptr " + cptr;
                    } else if (ctx_.unboxed.is_unboxed(pt)) {
                        args += "ptr " + unboxed_ptr(src);
                    } else if (pt.kind == Type::Struct && pt.shape < ctx_.unboxed.repr_c_structs.size() &&
                               !ctx_.unboxed.repr_c_structs[pt.shape].empty()) {
                        const std::string tmp_ptr =
                            "%ffi.tmp." + std::to_string(current_pc_) + "." + std::to_string(i);
                        marshal_boxed_struct_to_c(load(src), pt, tmp_ptr);
                        args += "ptr " + tmp_ptr;
                        const bool exclusive = i < ext.param_exclusive.size() && ext.param_exclusive[i];
                        if (exclusive) marshals.push_back({src, pt, tmp_ptr, true});
                    } else {
                        invalid("extern \"C\" struct reference must be unboxed or repr(C)");
                    }
                } else {
                    std::string val = load(arg(ins, i));
                    if (pt == Type::Text) {
                        forbid_class_c_alloc(ins.pos, "FFI C string conversion");
                        if (is_aead_n && (i % 2 == 0)) {
                            aead_text_len[i / 2] = text_parts(val).second;
                        }
                        const std::string cptr = temp();
                        if (is_secret_key_text_arg(i)) {
                            ctx_.runtime.secret_cstr = true;
                            line(cptr + " = call ptr @salus_text_secret_cstr_alloc(ptr " + val + ")");
                            allocated_secret_cstrs.push_back(cptr);
                        } else {
                            ctx_.runtime.text_cstr = true;
                            line(cptr + " = call ptr @salus_text_cstr_alloc(ptr " + val + ")");
                            allocated_cstrs.push_back(cptr);
                        }
                        args += "ptr " + cptr;
                    } else if (is_aead_n && (i % 2 == 1)) {
                        const std::string oob = temp();
                        const std::string safe_len = temp();
                        line(oob + " = icmp sgt i64 " + val + ", " + aead_text_len[i / 2]);
                        line(safe_len + " = select i1 " + oob + ", i64 -1, i64 " + val);
                        args += "i64 " + safe_len;
                    } else {
                        args += llvm_type(pt) + c_abi_param_suffix(pt, ctx_.c_abi_ext) + ' ' + val;
                    }
                }
            }
            const auto free_cstrs = [&] {
                for (const std::string& cptr : allocated_secret_cstrs) {
                    line("call void @salus_secret_cstr_free(ptr " + cptr + ")");
                }
                for (const std::string& cptr : allocated_cstrs) {
                    line("call void @salus_text_cstr_free(ptr " + cptr + ")");
                }
            };
            const auto write_back_marshals = [&] {
                for (const auto& m : marshals) {
                    if (m.exclusive) marshal_c_to_boxed_struct(m.tmp_ptr, m.type, load(m.slot));
                }
            };
            const auto save_fenv = [&] {
                if (ctx_.repl) return;
                ctx_.runtime.ffi_fenv = true;
                line("call void @salus_ffi_fenv_save(ptr %ffi.fenv)");
            };
            const auto restore_fenv = [&] {
                if (ctx_.repl) return;
                line("call void @salus_ffi_fenv_restore(ptr %ffi.fenv, ptr " + ctx_.pool.c_string(ext.name) + ")");
            };
            if (is_audit_cp_secret) {
                ctx_.runtime.audit_checkpoint_c = true;
                const std::string c_target =
                    ext.name == "salus_rt_audit_write_checkpoint_secret"
                        ? "@salus_rt_audit_write_checkpoint"
                        : "@salus_rt_audit_verify_with_checkpoint";
                const std::string has_nul = temp();
                const std::string bad_nul = temp();
                const std::string bad_lbl = fresh_label();
                const std::string ok_lbl = fresh_label();
                const std::string done_lbl = fresh_label();
                line(has_nul + " = call i32 @salus_secret_cstr_has_nul(ptr " + audit_secret_key_cstr + ")");
                line(bad_nul + " = icmp ne i32 " + has_nul + ", 0");
                line("br i1 " + bad_nul + ", label %" + bad_lbl + ", label %" + ok_lbl);
                start_block(bad_lbl);
                line("br label %" + done_lbl);
                start_block(ok_lbl);
                const std::string call_res = temp();
                save_fenv();
                line(call_res + " = call i32 " + c_target + "(" + args + ")");
                restore_fenv();
                line("br label %" + done_lbl);
                start_block(done_lbl);
                const std::string res = temp();
                line(res + " = phi i32 [ -7, %" + bad_lbl + " ], [ " + call_res + ", %" + ok_lbl + " ]");
                free_cstrs();
                write_back_marshals();
                store(ins.dst, Type::I32, res);
                return;
            }
            if (ext.result == Type::Unit) {
                save_fenv();
                line("call void @" + ext.name + "(" + args + ")");
                restore_fenv();
                free_cstrs();
                write_back_marshals();
            } else if (ext.result == Type::Text) {
                forbid_class_c_alloc(ins.pos, "FFI C string return");
                ctx_.runtime.text_from_cstr = true;
                const std::string raw = temp();
                save_fenv();
                line(raw + " = call ptr @" + ext.name + "(" + args + ")");
                restore_fenv();
                const std::string wrapped = throwing_call("ptr", "@salus_text_from_cstr", "ptr " + raw);
                free_cstrs();
                write_back_marshals();
                const std::string ok = temp();
                line(ok + " = icmp ne ptr " + wrapped + ", null");
                check(ok, ins.pos, "", "extern \"C\" call returned invalid UTF-8");
                assign(ins.dst, Type::Text, wrapped, true);
            } else {
                const std::string res = temp();
                save_fenv();
                line(res + " = call " + c_abi_ret_prefix(ext.result, ctx_.c_abi_ext) + llvm_type(ext.result) + " @" +
                     ext.name + "(" + args + ")");
                restore_fenv();
                free_cstrs();
                write_back_marshals();
                if (ext.result == Type::F64) {
                    require_finite(res, ins.pos, "numeric overflow: extern \"C\" call returned non-finite f64");
                } else if (ext.result == Type::F32) {
                    require_finite32(res, ins.pos, "numeric overflow: extern \"C\" call returned non-finite f32");
                }
                store(ins.dst, ext.result, res);
            }
            return;
        }
        case Op::Call:
            call(ins);
            return;
        case Op::Print:
            print(ins);
            return;
        case Op::Audit: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::Text) {
                invalid("Audit operand must be text");
            }
            const bool validate_reason = ins.text == "phi_reveal";
            const auto parts = text_parts(load(src));
            const std::string& data = parts.first;
            const std::string& size = parts.second;
            if (validate_reason) {
                ctx_.runtime.audit_validate = true;
                const std::string err = temp();
                const std::string ok = temp();
                const std::string pass = fresh_label();
                const std::string reject = fresh_label();
                line(err + " = call ptr @salus_audit_validate_phi_reason(ptr " + data + ", i64 " + size + ")");
                line(ok + " = icmp eq ptr " + err + ", null");
                line("br i1 " + ok + ", label %" + pass + ", label %" + reject);
                start_block(reject);
                fail_ptr(ins.pos, err);
                start_block(pass);
            }
            if (ctx_.repl) {
                // 라벨 식은 이미 실행됐다. 네이티브 프롬프트의 감사 출력은 마스킹한다.
                ctx_.runtime.audit = true;
                throwing_call("void", "@salus_write_audit", "");
            } else {
                ctx_.runtime.audit_event = true;
                const std::string kind = ctx_.pool.c_string(validate_reason ? "phi_reveal" : "trace_audit");
                const std::string err = temp();
                const std::string ok = temp();
                const std::string pass = fresh_label();
                const std::string reject = fresh_label();
                line(err + " = call ptr @salus_audit_event(ptr " + kind + ", ptr " + data + ", i64 " + size + ")");
                line(ok + " = icmp eq ptr " + err + ", null");
                line("br i1 " + ok + ", label %" + pass + ", label %" + reject);
                start_block(reject);
                fail_ptr(ins.pos, err);
                start_block(pass);
            }
            return;
        }
        case Op::DevBreakpointIf:
        case Op::DevTrace:
            // 인자 식은 이미 평가되어 부작용과 평가 순서가 AST/MIR와 일치한다.
            // 네이티브 실행에서는 디버거 훅을 방출하지 않는다(docs/02-syntax.md §2.14).
            return;
        case Op::Guard:
            guard(ins);
            return;
        case Op::Branch:
            branch(ins);
            return;
        case Op::Jump:
            line("br label %" + pc_label(ins.target));
            open_ = false;
            return;
        case Op::Return:
            ret(ins);
            return;
        case Op::Unreachable:
            line("unreachable");
            open_ = false;
            return;
        case Op::Site: // 일반 하향은 디버그 지점을 절대 생성하지 않는다.
            invalid("debug-lowered MIR cannot be compiled");
        }
        invalid("unknown instruction");
    }

    // Copy와 Bind: 복사 가능한 값은 복사하고, 이동 전용 값은
    // 이동한다(원본을 비운다).
    void copy(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type type = slot_type(src);
        if (ins.op == Op::Bind) {
            hit("mir.bind", ins.pos);
        }
        if (ctx_.unboxed.is_unboxed(type)) {
            if (ins.dst == none) {
                if (ctx_.unboxed.type_needs_drop(type) && !is_unboxed_borrowed_slot(src)) {
                    emit_drop_unboxed_at(unboxed_ptr(src), type, false);
                }
                return;
            }
            if (ins.dst == src) return;
            if (is_unboxed_borrowed_slot(ins.dst)) {
                store_borrowed_ptr(ins.dst, unboxed_ptr(src));
            } else {
                const std::string sp = unboxed_ptr(src);
                emit_unboxed_copy(slot_name(ins.dst), sp, type);
                if (ctx_.unboxed.type_needs_drop(type)) emit_clear_unboxed_at(sp, type);
            }
            return;
        }
        const std::string value = load(src);
        if (!owns_type(type)) {
            assign(ins.dst, type, value, false);
            return;
        }
        if (ins.dst != none && !owner_slot_[ins.dst]) {
            store(ins.dst, type, value);
            return;
        }
        if (ins.dst == none && !owner_slot_[src]) {
            return;
        }
        if (ins.dst == src) {
            return;
        }
        clear(src);
        place_owned(ins.dst, type, value);
    }

    void unary(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type type = slot_type(src);
        const std::string value = load(src);
        if (ins.text == "+" && (is_signed_integer(type) || type == Type::F64 || type == Type::F32)) {
            store(ins.dst, type, value);
        } else if (ins.text == "-" && type == Type::I8) {
            const std::string ok = temp();
            line(ok + " = icmp ne i8 " + value + ", -128");
            check(ok, ins.pos, "panic.integer-overflow", "i8 overflow in `-`");
            const std::string result = temp();
            line(result + " = sub i8 0, " + value);
            store(ins.dst, type, result);
        } else if (ins.text == "-" && type == Type::I16) {
            const std::string ok = temp();
            line(ok + " = icmp ne i16 " + value + ", -32768");
            check(ok, ins.pos, "panic.integer-overflow", "i16 overflow in `-`");
            const std::string result = temp();
            line(result + " = sub i16 0, " + value);
            store(ins.dst, type, result);
        } else if (ins.text == "-" && type == Type::I32) {
            const std::string ok = temp();
            line(ok + " = icmp ne i32 " + value + ", -2147483648");
            check(ok, ins.pos, "panic.integer-overflow", "i32 overflow in `-`");
            const std::string result = temp();
            line(result + " = sub i32 0, " + value);
            store(ins.dst, type, result);
        } else if (ins.text == "-" && type == Type::I64) {
            const std::string ok = temp();
            line(ok + " = icmp ne i64 " + value + ", -9223372036854775808");
            check(ok, ins.pos, "panic.integer-overflow", "i64 overflow in `-`");
            const std::string result = temp();
            line(result + " = sub i64 0, " + value);
            store(ins.dst, type, result);
        } else if (ins.text == "-" && (type == Type::F64 || type == Type::F32)) {
            const std::string result = temp();
            line(result + " = fneg " + llvm_type(type) + " " + value);
            store(ins.dst, type, result);
        } else if (ins.text == "!" && type == Type::Bool) {
            const std::string result = temp();
            line(result + " = xor i1 " + value + ", true");
            store(ins.dst, type, result);
        } else if (ins.text == "~" && (is_signed_integer(type) || is_unsigned_integer(type))) {
            const std::string result = temp();
            line(result + " = xor " + llvm_type(type) + " " + value + ", -1");
            store(ins.dst, type, result);
        } else {
            invalid("unsupported unary operator `" + ins.text + "`");
        }
    }

    void binary(const Instruction& ins) {
        const Index left = arg(ins, 0);
        const Index right = arg(ins, 1);
        const Type type = slot_type(left);
        if (slot_type(right) != type) {
            invalid("binary operand types differ");
        }
        const std::string a = load(left);
        const std::string b = load(right);
        if (is_arithmetic(ins.text)) {
            hit("mir.arithmetic", ins.pos);
            if (type == Type::I8) {
                i8_arithmetic(ins, a, b);
            } else if (type == Type::I16) {
                i16_arithmetic(ins, a, b);
            } else if (type == Type::I32) {
                i32_arithmetic(ins, a, b);
            } else if (type == Type::I64) {
                i64_arithmetic(ins, a, b);
            } else if (type == Type::U32) {
                u32_arithmetic(ins, a, b);
            } else if (type == Type::U64) {
                u64_arithmetic(ins, a, b);
            } else if (type == Type::USize) {
                usize_arithmetic(ins, a, b);
            } else if (type == Type::F64 || type == Type::F32) {
                float_arithmetic(ins, type, a, b);
            } else {
                invalid("arithmetic on non-numeric operands");
            }
        } else if (is_bitwise_op(ins.text)) {
            bitwise_op(ins, type, a, b);
        } else if (is_comparison(ins.text)) {
            compare(ins, type, a, b);
        } else {
            invalid("unsupported binary operator `" + ins.text + "`");
        }
    }

    std::string checked_i32(const std::string& wide, Position pos, std::string_view overflow) {
        const std::string result = temp();
        const std::string back = temp();
        const std::string ok = temp();
        line(result + " = trunc i64 " + wide + " to i32");
        line(back + " = sext i32 " + result + " to i64");
        line(ok + " = icmp eq i64 " + back + ", " + wide);
        check(ok, pos, "panic.integer-overflow", overflow);
        return result;
    }

    void i8_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "i8 overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/" || ins.text == "%") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i8 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "i8 division by zero");
            const std::string is_min = temp();
            const std::string is_neg_one = temp();
            const std::string both = temp();
            const std::string ok = temp();
            line(is_min + " = icmp eq i8 " + a + ", -128");
            line(is_neg_one + " = icmp eq i8 " + b + ", -1");
            line(both + " = and i1 " + is_min + ", " + is_neg_one);
            line(ok + " = xor i1 " + both + ", true");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + (ins.text == "/" ? " = sdiv i8 " : " = srem i8 ") + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            const std::string narrow = temp();
            const std::string back = temp();
            const std::string ok = temp();
            line(wide_a + " = sext i8 " + a + " to i32");
            line(wide_b + " = sext i8 " + b + " to i32");
            line(wide + " = " + opcode + " nsw i32 " + wide_a + ", " + wide_b);
            line(narrow + " = trunc i32 " + wide + " to i8");
            line(back + " = sext i8 " + narrow + " to i32");
            line(ok + " = icmp eq i32 " + back + ", " + wide);
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = narrow;
        }
        store(ins.dst, Type::I8, result);
    }

    void i16_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "i16 overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/" || ins.text == "%") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i16 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "i16 division by zero");
            const std::string is_min = temp();
            const std::string is_neg_one = temp();
            const std::string both = temp();
            const std::string ok = temp();
            line(is_min + " = icmp eq i16 " + a + ", -32768");
            line(is_neg_one + " = icmp eq i16 " + b + ", -1");
            line(both + " = and i1 " + is_min + ", " + is_neg_one);
            line(ok + " = xor i1 " + both + ", true");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + (ins.text == "/" ? " = sdiv i16 " : " = srem i16 ") + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            const std::string narrow = temp();
            const std::string back = temp();
            const std::string ok = temp();
            line(wide_a + " = sext i16 " + a + " to i32");
            line(wide_b + " = sext i16 " + b + " to i32");
            line(wide + " = " + opcode + " nsw i32 " + wide_a + ", " + wide_b);
            line(narrow + " = trunc i32 " + wide + " to i16");
            line(back + " = sext i16 " + narrow + " to i32");
            line(ok + " = icmp eq i32 " + back + ", " + wide);
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = narrow;
        }
        store(ins.dst, Type::I16, result);
    }

    // LLVM의 부호 있는 나눗셈과 나머지를 내보내기 전에 0인 분모와 최솟값 ÷ −1을 검사한다. 각각 Salus의 다른 패닉으로 보고할 수 있다.
    // LLVM에서 이 두 경우의 sdiv·srem은 정의되지 않은 동작이므로 검사가 명령보다 앞서야 한다.
    void i32_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "i32 overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/" || ins.text == "%") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i32 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "i32 division by zero");
            const std::string is_min = temp();
            const std::string is_neg_one = temp();
            const std::string both = temp();
            const std::string ok = temp();
            line(is_min + " = icmp eq i32 " + a + ", -2147483648");
            line(is_neg_one + " = icmp eq i32 " + b + ", -1");
            line(both + " = and i1 " + is_min + ", " + is_neg_one);
            line(ok + " = xor i1 " + both + ", true");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + (ins.text == "/" ? " = sdiv i32 " : " = srem i32 ") + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            line(wide_a + " = sext i32 " + a + " to i64");
            line(wide_b + " = sext i32 " + b + " to i64");
            line(wide + " = " + opcode + " nsw i64 " + wide_a + ", " + wide_b);
            result = checked_i32(wide, ins.pos, overflow);
        }
        store(ins.dst, Type::I32, result);
    }

    void i64_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "i64 overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/" || ins.text == "%") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i64 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "i64 division by zero");
            const std::string is_min = temp();
            const std::string is_neg_one = temp();
            const std::string both = temp();
            const std::string ok = temp();
            line(is_min + " = icmp eq i64 " + a + ", -9223372036854775808");
            line(is_neg_one + " = icmp eq i64 " + b + ", -1");
            line(both + " = and i1 " + is_min + ", " + is_neg_one);
            line(ok + " = xor i1 " + both + ", true");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + (ins.text == "/" ? " = sdiv i64 " : " = srem i64 ") + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            const std::string narrow = temp();
            const std::string back = temp();
            const std::string ok = temp();
            line(wide_a + " = sext i64 " + a + " to i128");
            line(wide_b + " = sext i64 " + b + " to i128");
            line(wide + " = " + opcode + " nsw i128 " + wide_a + ", " + wide_b);
            line(narrow + " = trunc i128 " + wide + " to i64");
            line(back + " = sext i64 " + narrow + " to i128");
            line(ok + " = icmp eq i128 " + back + ", " + wide);
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = narrow;
        }
        store(ins.dst, Type::I64, result);
    }

    void u32_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "u32 overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/" || ins.text == "%") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i32 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "u32 division by zero");
            result = temp();
            line(result + (ins.text == "/" ? " = udiv i32 " : " = urem i32 ") + a + ", " + b);
        } else if (ins.text == "-") {
            const std::string ok = temp();
            line(ok + " = icmp uge i32 " + a + ", " + b);
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + " = sub i32 " + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            const std::string ok = temp();
            line(wide_a + " = zext i32 " + a + " to i64");
            line(wide_b + " = zext i32 " + b + " to i64");
            line(wide + " = " + opcode + " nuw i64 " + wide_a + ", " + wide_b);
            line(ok + " = icmp ule i64 " + wide + ", 4294967295");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + " = trunc i64 " + wide + " to i32");
        }
        store(ins.dst, Type::U32, result);
    }

    void u64_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "u64 overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/" || ins.text == "%") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i64 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "u64 division by zero");
            result = temp();
            line(result + (ins.text == "/" ? " = udiv i64 " : " = urem i64 ") + a + ", " + b);
        } else if (ins.text == "-") {
            const std::string ok = temp();
            line(ok + " = icmp uge i64 " + a + ", " + b);
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + " = sub i64 " + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            const std::string ok = temp();
            line(wide_a + " = zext i64 " + a + " to i128");
            line(wide_b + " = zext i64 " + b + " to i128");
            line(wide + " = " + opcode + " nuw i128 " + wide_a + ", " + wide_b);
            line(ok + " = icmp ule i128 " + wide + ", 18446744073709551615");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + " = trunc i128 " + wide + " to i64");
        }
        store(ins.dst, Type::U64, result);
    }

    void usize_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "usize overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/" || ins.text == "%") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i64 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "usize division by zero");
            result = temp();
            line(result + (ins.text == "/" ? " = udiv i64 " : " = urem i64 ") + a + ", " + b);
        } else if (ins.text == "-") {
            const std::string ok = temp();
            line(ok + " = icmp uge i64 " + a + ", " + b);
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + " = sub i64 " + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            const std::string ok = temp();
            line(wide_a + " = zext i64 " + a + " to i128");
            line(wide_b + " = zext i64 " + b + " to i128");
            line(wide + " = " + opcode + " nuw i128 " + wide_a + ", " + wide_b);
            line(ok + " = icmp ule i128 " + wide + ", 18446744073709551615");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + " = trunc i128 " + wide + " to i64");
        }
        store(ins.dst, Type::USize, result);
    }

    void bitwise_op(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
        if (!is_signed_integer(type) && !is_unsigned_integer(type)) {
            invalid("bitwise operator on unsupported operand type");
        }
        const std::string ty = llvm_type(type);
        std::string result;
        if (ins.text == "&" || ins.text == "|" || ins.text == "^") {
            const std::string opcode = ins.text == "&" ? "and" : ins.text == "|" ? "or" : "xor";
            result = temp();
            line(result + " = " + opcode + " " + ty + " " + a + ", " + b);
        } else {
            const std::string limit = (type == Type::I64 || type == Type::U64 || type == Type::USize) ? "64"
                                    : (type == Type::I8 || type == Type::U8) ? "8"
                                    : (type == Type::I16 || type == Type::U16) ? "16" : "32";
            const std::string msg = type == Type::I8  ? "i8 shift count out of range [0, 7]"
                                  : type == Type::I16 ? "i16 shift count out of range [0, 15]"
                                  : type == Type::I32 ? "i32 shift count out of range [0, 31]"
                                  : type == Type::I64 ? "i64 shift count out of range [0, 63]"
                                  : type == Type::U8  ? "u8 shift count out of range [0, 7]"
                                  : type == Type::U16 ? "u16 shift count out of range [0, 15]"
                                  : type == Type::U32 ? "u32 shift count out of range [0, 31]"
                                  : type == Type::USize ? "usize shift count out of range [0, 63]"
                                                        : "u64 shift count out of range [0, 63]";
            const std::string ok = temp();
            line(ok + " = icmp ult " + ty + " " + b + ", " + limit);
            check(ok, ins.pos, "panic.integer-overflow", msg);
            const std::string opcode = ins.text == "<<" ? "shl" : (is_unsigned_integer(type) ? "lshr" : "ashr");
            result = temp();
            line(result + " = " + opcode + " " + ty + " " + a + ", " + b);
        }
        store(ins.dst, type, result);
    }

    void float_bound(const Instruction& ins) {
        const bool minimum = ins.op == Op::FloatMin;
        if (minimum) ctx_.runtime.minimum = true;
        else ctx_.runtime.maximum = true;
        const auto a = load(arg(ins, 0));
        const auto b = load(arg(ins, 1));
        const auto selected = temp();
        const auto unordered = temp();
        const auto result = temp();
        // minimum/maximum은 부호 있는 0을 구분한다. NaN의 출력 표현은 세 실행기에서 통일한다.
        line(selected + " = call double @llvm." + (minimum ? "minimum" : "maximum") +
             ".f64(double " + a + ", double " + b + ")");
        line(unordered + " = fcmp uno double " + a + ", " + b);
        line(result + " = select i1 " + unordered + ", double " + double_bits(quiet_nan) + ", double " + selected);
        store(ins.dst, Type::F64, result);
    }

    void float_arithmetic(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
        const auto floating = llvm_type(type);
        std::string opcode;
        if (ins.text == "%") invalid("`%` requires i32 operands"); // 검사기가 실수 나머지를 거부한다.
        if (ins.text == "/") {
            const std::string nonzero = temp();
            line(nonzero + " = fcmp une " + floating + " " + b + ", " +
                 (type == Type::F32 ? float32_bits(0.0f) : double_bits(0.0)));
            check(nonzero, ins.pos, "", "division by zero");
            opcode = "fdiv";
        } else {
            opcode = ins.text == "+" ? "fadd" : ins.text == "-" ? "fsub" : "fmul";
        }
        const std::string result = temp();
        line(result + " = " + opcode + " " + floating + " " + a + ", " + b);
        const auto message = "numeric overflow: the result of `" + ins.text + "` is not a finite ";
        if (type == Type::F32) require_finite32(result, ins.pos, message + "f32");
        else require_finite(result, ins.pos, message + "f64");
        store(ins.dst, type, result);
    }

    // 단위 변환: 상수 계수를 곱한 뒤 아핀 오프셋을 더하며, 산술 적중은
    // 없다. 계수가 정확히 1이거나 오프셋이 정확히 0이면 해당 연산을
    // 생략하므로 배율만 있는 변환은 fmul 하나만 유지하고 부호 있는 0도
    // 보존된다. fmul과 fadd에는 fast-math 플래그가 없으며(특히
    // `contract`가 없다), 둘 다 있으면 반올림된 곱은 fadd 전에 목적지 슬롯(진입 블록 alloca)을
    // 거쳐 volatile 왕복을 한다. 따라서 -ffp-contract=fast를 강제하는
    // 드라이버도 이들을 FMA로 융합할 수 없으며,
    // AST 인터프리터 및 VM과 일치한다.
    void scale(const Instruction& ins) {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::F64) {
            invalid("Scale operand must be f64");
        }
        if (ins.dst == none || slot_type(ins.dst) != Type::F64) {
            invalid("Scale destination must be f64");
        }
        if (!std::isfinite(ins.number) || !std::isfinite(ins.offset)) {
            invalid("Scale conversion constants must be finite");
        }
        std::string result = load(src);
        if (ins.number != 1.0) {
            const std::string product = temp();
            line(product + " = fmul double " + result + ", " + double_bits(ins.number));
            result = product;
        }
        if (ins.offset != 0.0) {
            if (ins.number != 1.0) {
                const std::string rounded = temp();
                line("store volatile double " + result + ", ptr " + slot_name(ins.dst));
                line(rounded + " = load volatile double, ptr " + slot_name(ins.dst));
                result = rounded;
            }
            const std::string sum = temp();
            line(sum + " = fadd double " + result + ", " + double_bits(ins.offset));
            result = sum;
        }
        if (!ctx_.skip_identity_finite_check || ins.number != 1.0 || ins.offset != 0.0)
            require_finite(result, ins.pos, "numeric overflow: the unit conversion result is not a finite f64");
        store(ins.dst, Type::F64, result);
    }

    void compare(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
        const std::string_view op = ins.text;
        const bool equality = op == "==" || op == "!=";
        const std::string result = temp();
        switch (type.kind) {
        case Type::I8: case Type::I16: case Type::I32: case Type::I64:
        case Type::U8: case Type::U16: case Type::U32: case Type::U64:
        case Type::USize: case Type::Char: {
            std::string pred = op == "==" ? "eq" : op == "!=" ? "ne" : op == "<" ? "slt"
                             : op == "<=" ? "sle" : op == ">" ? "sgt" : "sge";
            if ((is_unsigned_integer(type) || type == Type::Char) && !equality) pred.front() = 'u';
            line(result + " = icmp " + pred + ' ' + llvm_type(type) + ' ' + a + ", " + b);
            break;
        }
        case Type::RawPtr: {
            const std::string pred = op == "==" ? "eq" : op == "!=" ? "ne" : op == "<" ? "ult"
                                   : op == "<=" ? "ule" : op == ">" ? "ugt" : "uge";
            line(result + " = icmp " + pred + " ptr " + a + ", " + b);
            break;
        }
        case Type::FnPtr: {
            if (!equality) {
                invalid("ordered comparison of function pointers");
            }
            line(result + " = icmp " + (op == "==" ? "eq" : "ne") + " ptr " + a + ", " + b);
            break;
        }
        case Type::F64: case Type::F32: {
            const std::string pred = op == "==" ? "oeq" : op == "!=" ? "une" : op == "<" ? "olt"
                                   : op == "<=" ? "ole" : op == ">" ? "ogt" : "oge";
            line(result + " = fcmp " + pred + " " + llvm_type(type) + " " + a + ", " + b);
            break;
        }
        case Type::Bool:
            if (!equality) {
                invalid("ordered comparison of booleans");
            }
            line(result + " = icmp " + (op == "==" ? "eq" : "ne") + " i1 " + a + ", " + b);
            break;
        case Type::Text: {
            if (!equality) {
                invalid("ordered comparison of text");
            }
            const auto [a_data, a_size] = text_parts(a);
            const auto [b_data, b_size] = text_parts(b);
            ctx_.runtime.text_equal = true;
            const std::string equal = temp();
            line(equal + " = call i32 @salus_text_equal(ptr " + a_data + ", i64 " + a_size + ", ptr " + b_data +
                 ", i64 " + b_size + ")");
            line(result + " = icmp " + (op == "==" ? "ne" : "eq") + " i32 " + equal + ", 0");
            break;
        }
        case Type::Phi:
        case Type::PatientId:
        case Type::Array:
        case Type::Slice:
        case Type::Struct:
        case Type::Range:
        case Type::CellRef:
        case Type::Ref:
            invalid("comparison of protected or aggregate values");
        case Type::Channel:
        case Type::TaskScope:
        case Type::Atomic:
            invalid("comparison of task handles");
        case Type::PointLps:
        case Type::PointRas:
        case Type::PointSpace:
        case Type::AffineLpsRas:
        case Type::AffineRasLps:
            invalid("comparison of spatial values");
        case Type::Unit:
            invalid("comparison of unit values");
        }
        store(ins.dst, Type::Bool, result);
    }

    std::string array_at(const std::string& handle, const std::string& index) {
        ctx_.runtime.array_at = true;
        const std::string cell = temp();
        line(cell + " = call ptr @salus_array_at(ptr " + handle + ", i32 " + index + ")");
        return cell;
    }

    void marshal_boxed_struct_to_c(const std::string& obj_ptr, Type struct_ty, const std::string& c_ptr) {
        const auto& sh = structure_of(ctx_.module, struct_ty);
        const std::string& c_struct_ty = ctx_.unboxed.repr_c_structs.at(struct_ty.shape);
        line("store " + c_struct_ty + " zeroinitializer, ptr " + c_ptr);
        for (std::size_t k = 0; k < sh.fields.size(); ++k) {
            const Type ft = sh.fields[k];
            const std::string src_cell = owned_cell(obj_ptr, std::to_string(k));
            const std::string dst_c = temp();
            line(dst_c + " = getelementptr inbounds " + c_struct_ty + ", ptr " + c_ptr + ", i32 0, i32 " +
                 std::to_string(k));
            if (ctx_.unboxed.is_unboxed(ft)) {
                const std::string v = temp();
                line(v + " = load " + val_llvm_type(ft) + ", ptr " + src_cell);
                line("store " + val_llvm_type(ft) + ' ' + v + ", ptr " + dst_c);
            } else if (ft.kind == Type::Struct) {
                const std::string inner_obj = temp();
                line(inner_obj + " = load ptr, ptr " + src_cell);
                marshal_boxed_struct_to_c(inner_obj, ft, dst_c);
            } else if (ft.kind == Type::Array) {
                const std::string arr_handle = temp();
                line(arr_handle + " = load ptr, ptr " + src_cell);
                marshal_boxed_array_to_c(arr_handle, ft, dst_c);
            } else if (ft == Type::Bool) {
                const std::string b = temp();
                const std::string w = temp();
                line(b + " = load i1, ptr " + src_cell);
                line(w + " = zext i1 " + b + " to i8");
                line("store i8 " + w + ", ptr " + dst_c);
            } else {
                const std::string v = temp();
                line(v + " = load " + llvm_type(ft) + ", ptr " + src_cell);
                line("store " + llvm_type(ft) + ' ' + v + ", ptr " + dst_c);
            }
        }
    }

    void marshal_boxed_array_to_c(const std::string& arr_handle, Type arr_ty, const std::string& c_ptr) {
        const auto& ash = shape_of(ctx_.module, arr_ty);
        const std::string& c_arr_ty = ctx_.unboxed.repr_c_arrays.at(arr_ty.shape);
        const std::string pre = fresh_label();
        const std::string loop = fresh_label();
        const std::string body = fresh_label();
        const std::string latch = fresh_label();
        const std::string done = fresh_label();
        const std::string idx = temp();
        const std::string next_idx = temp();
        const std::string cond = temp();
        line("br label %" + pre);
        start_block(pre);
        line("br label %" + loop);
        start_block(loop);
        line(idx + " = phi i32 [ 0, %" + pre + " ], [ " + next_idx + ", %" + latch + " ]");
        line(cond + " = icmp slt i32 " + idx + ", " + std::to_string(ash.length));
        line("br i1 " + cond + ", label %" + body + ", label %" + done);
        start_block(body);
        const std::string dst_elem = temp();
        line(dst_elem + " = getelementptr inbounds " + c_arr_ty + ", ptr " + c_ptr + ", i32 0, i32 " + idx);
        const std::string src_cell = owns_type(arr_ty) ? owned_cell(arr_handle, idx) : array_at(arr_handle, idx);
        if (ctx_.unboxed.is_unboxed(ash.element)) {
            const std::string v = temp();
            line(v + " = load " + val_llvm_type(ash.element) + ", ptr " + src_cell);
            line("store " + val_llvm_type(ash.element) + ' ' + v + ", ptr " + dst_elem);
        } else if (ash.element.kind == Type::Struct) {
            const std::string inner_obj = temp();
            line(inner_obj + " = load ptr, ptr " + src_cell);
            marshal_boxed_struct_to_c(inner_obj, ash.element, dst_elem);
        } else if (ash.element.kind == Type::Array) {
            const std::string inner_arr = temp();
            line(inner_arr + " = load ptr, ptr " + src_cell);
            marshal_boxed_array_to_c(inner_arr, ash.element, dst_elem);
        } else {
            const std::string v = temp();
            line(v + " = load " + llvm_type(ash.element) + ", ptr " + src_cell);
            line("store " + llvm_type(ash.element) + ' ' + v + ", ptr " + dst_elem);
        }
        line("br label %" + latch);
        start_block(latch);
        line(next_idx + " = add nuw nsw i32 " + idx + ", 1");
        line("br label %" + loop);
        start_block(done);
    }

    void marshal_c_to_boxed_struct(const std::string& c_ptr, Type struct_ty, const std::string& obj_ptr) {
        const auto& sh = structure_of(ctx_.module, struct_ty);
        const std::string& c_struct_ty = ctx_.unboxed.repr_c_structs.at(struct_ty.shape);
        for (std::size_t k = 0; k < sh.fields.size(); ++k) {
            const Type ft = sh.fields[k];
            const std::string dst_cell = owned_cell(obj_ptr, std::to_string(k));
            const std::string src_c = temp();
            line(src_c + " = getelementptr inbounds " + c_struct_ty + ", ptr " + c_ptr + ", i32 0, i32 " +
                 std::to_string(k));
            if (ctx_.unboxed.is_unboxed(ft)) {
                const std::string v = temp();
                line(v + " = load " + val_llvm_type(ft) + ", ptr " + src_c);
                line("store " + val_llvm_type(ft) + ' ' + v + ", ptr " + dst_cell);
            } else if (ft.kind == Type::Struct) {
                const std::string inner_obj = temp();
                line(inner_obj + " = load ptr, ptr " + dst_cell);
                marshal_c_to_boxed_struct(src_c, ft, inner_obj);
            } else if (ft.kind == Type::Array) {
                marshal_c_to_boxed_array(src_c, ft, dst_cell);
            } else if (ft == Type::Bool) {
                const std::string raw = temp();
                const std::string b = temp();
                line(raw + " = load i8, ptr " + src_c);
                line(b + " = icmp ne i8 " + raw + ", 0");
                line("store i1 " + b + ", ptr " + dst_cell);
            } else {
                const std::string v = temp();
                line(v + " = load " + llvm_type(ft) + ", ptr " + src_c);
                line("store " + llvm_type(ft) + ' ' + v + ", ptr " + dst_cell);
            }
        }
    }

    void marshal_c_to_boxed_array(const std::string& c_ptr, Type arr_ty, const std::string& slot_cell) {
        const auto& ash = shape_of(ctx_.module, arr_ty);
        const std::string& c_arr_ty = ctx_.unboxed.repr_c_arrays.at(arr_ty.shape);
        std::string arr_handle;
        if (owns_type(arr_ty)) {
            arr_handle = temp();
            line(arr_handle + " = load ptr, ptr " + slot_cell);
        } else {
            forbid_class_c_alloc(fn_.pos, "array copy-on-write allocation");
            ctx_.runtime.array_for_write = true;
            const std::string old_arr = temp();
            line(old_arr + " = load ptr, ptr " + slot_cell);
            arr_handle = temp();
            line(arr_handle + " = call ptr @salus_array_for_write(ptr " + old_arr + ", i32 " +
                 std::to_string(ash.length) + ", i32 0)");
            line("store ptr " + arr_handle + ", ptr " + slot_cell);
            release(old_arr, arr_ty);
        }
        const std::string pre = fresh_label();
        const std::string loop = fresh_label();
        const std::string body = fresh_label();
        const std::string latch = fresh_label();
        const std::string done = fresh_label();
        const std::string idx = temp();
        const std::string next_idx = temp();
        const std::string cond = temp();
        line("br label %" + pre);
        start_block(pre);
        line("br label %" + loop);
        start_block(loop);
        line(idx + " = phi i32 [ 0, %" + pre + " ], [ " + next_idx + ", %" + latch + " ]");
        line(cond + " = icmp slt i32 " + idx + ", " + std::to_string(ash.length));
        line("br i1 " + cond + ", label %" + body + ", label %" + done);
        start_block(body);
        const std::string src_elem = temp();
        line(src_elem + " = getelementptr inbounds " + c_arr_ty + ", ptr " + c_ptr + ", i32 0, i32 " + idx);
        const std::string dst_cell = owns_type(arr_ty) ? owned_cell(arr_handle, idx) : array_at(arr_handle, idx);
        if (ctx_.unboxed.is_unboxed(ash.element)) {
            const std::string v = temp();
            line(v + " = load " + val_llvm_type(ash.element) + ", ptr " + src_elem);
            line("store " + val_llvm_type(ash.element) + ' ' + v + ", ptr " + dst_cell);
        } else if (ash.element.kind == Type::Struct) {
            const std::string inner_obj = temp();
            line(inner_obj + " = load ptr, ptr " + dst_cell);
            marshal_c_to_boxed_struct(src_elem, ash.element, inner_obj);
        } else if (ash.element.kind == Type::Array) {
            marshal_c_to_boxed_array(src_elem, ash.element, dst_cell);
        } else {
            const std::string v = temp();
            line(v + " = load " + llvm_type(ash.element) + ", ptr " + src_elem);
            line("store " + llvm_type(ash.element) + ' ' + v + ", ptr " + dst_cell);
        }
        line("br label %" + latch);
        start_block(latch);
        line(next_idx + " = add nuw nsw i32 " + idx + ", 1");
        line("br label %" + loop);
        start_block(done);
    }

    // 인라인 {first, exclusive stop, inclusive spelling}이다. 비공개
    // 반복자 복사본만 전진한다. 모든 i32 끝점과 그 후속 값은 i64에 들어맞는다.
    // 포함 구간도 넓은 정수의 배타적 종료 경계로 표현한다. 끝값이 i32 최댓값이어도 마지막 원소 다음을 나타낼 수 있다.
    void range(const Instruction& ins) {
        const auto cursor = arg(ins, 0);
        if (ins.op == Op::MakeRange) {
            const auto first = temp(), end = temp(), past = temp();
            line(first + " = sext i32 " + load(cursor) + " to i64");
            line(end + " = sext i32 " + load(arg(ins, 1)) + " to i64");
            line(past + " = add i64 " + end + ", " + std::to_string(ins.integer));
            const auto a = temp(), b = temp(), value = temp();
            line(a + " = insertvalue [3 x i64] poison, i64 " + first + ", 0");
            line(b + " = insertvalue [3 x i64] " + a + ", i64 " + past + ", 1");
            line(value + " = insertvalue [3 x i64] " + b + ", i64 " + std::to_string(ins.integer) + ", 2");
            store(ins.dst, Type::Range, value);
            return;
        }
        const auto value = load(cursor), first = temp();
        line(first + " = extractvalue [3 x i64] " + value + ", 0");
        if (ins.op == Op::RangeHasNext) {
            const auto past = temp(), more = temp();
            line(past + " = extractvalue [3 x i64] " + value + ", 1");
            line(more + " = icmp slt i64 " + first + ", " + past);
            store(ins.dst, Type::Bool, more);
        } else {
            const auto item = temp(), next = temp(), updated = temp();
            line(item + " = trunc i64 " + first + " to i32");
            line(next + " = add i64 " + first + ", 1");
            line(updated + " = insertvalue [3 x i64] " + value + ", i64 " + next + ", 0");
            store(cursor, Type::Range, updated);
            store(ins.dst, Type::I32, item);
        }
    }

    std::string owned_cell(const std::string& object, const std::string& index) {
        ctx_.runtime.owned_cell = true;
        const std::string cell = temp();
        line(cell + " = call ptr @salus_owned_cell(ptr " + object + ", i32 " + index + ")");
        return cell;
    }

    std::string owned_new(std::int32_t count, const std::string& destructor, const std::string& drop_hit,
                          Position pos, Index destructor_index = none) {
        forbid_class_c_alloc(pos, "boxed object");
        ctx_.runtime.owned_new = true;
        if (ctx_.repl) {
            const auto* fn = destructor_index == none ? nullptr : &ctx_.module.functions.at(destructor_index);
            const auto name = fn ? ctx_.pool.c_string(fn->name) : "null";
            return throwing_call("ptr", "@salus_repl_owned_new", "i32 " + std::to_string(count) +
                ", i32 " + std::to_string(fn ? fn->pos.file : 0) + ", ptr " + name + ", " + position_args(pos));
        }
        const std::string args = "i32 " + std::to_string(count) + ", ptr " + destructor +
            ", ptr " + drop_hit + ", " + position_args(pos);
        const std::string object = temp();
        line(object + " = call ptr @salus_owned_new(" + args + ")");
        return object;
    }

    // 새로 할당한 집합체의 자식 하나를 저장한다. 이동 전용 자식은
    // 원본 슬롯에서 이전되고, 복사 배열은 retain된다.
    void store_child(const std::string& object, std::int32_t index, Type type, Index src) {
        if (slot_type(src) != type) invalid("aggregate member type mismatch");
        const std::string value = load_value(src);
        const std::string cell = owned_cell(object, std::to_string(index));
        if (is_counted(type)) {
            retain(value, type); // 셀은 자신의 참조를 소유한다.
        }
        line("store " + val_llvm_type(type) + ' ' + value + ", ptr " + cell);
        using salus::native::OwnedChild;
        const auto tag = [&](OwnedChild kind) {
            ctx_.runtime.owned_tag = true;
            line("call void @salus_owned_tag(ptr " + object + ", i32 " + std::to_string(index) + ", i32 " +
                 std::to_string(static_cast<std::int32_t>(kind)) + ")");
        };
        if (owns_type(type) && !ctx_.unboxed.is_unboxed(type)) {
            tag(OwnedChild::Owned);
            clear(src);
        } else if (is_boxed_copy_array(type)) {
            tag(OwnedChild::SharedArray);
        } else if (is_counted_text(type)) {
            tag(OwnedChild::SharedText);
        }
    }

    void make_array(const Instruction& ins) {
        if (ins.dst == none) {
            invalid("array constructor without destination slot");
        }
        const Type type = slot_type(ins.dst);
        const ArrayShape& shape = shape_of(ctx_.module, type);
        const std::int32_t operands = ins.op == Op::RepeatArray ? 1 : shape.length;
        if (ins.args.size() != static_cast<std::size_t>(operands)) {
            invalid("array initializer count does not match its shape");
        }
        if (owns_type(type) && ins.op == Op::RepeatArray && shape.length > 1) {
            invalid("repeat of a move-only value");
        }
        const std::int32_t count = shape.length == 0 ? 0 : operands;
        if (ctx_.unboxed.is_unboxed_array(type)) {
            const std::string dst_ptr = slot_name(ins.dst);
            const std::string& arr_ty = ctx_.unboxed.arrays[type.shape].llvm_type;
            const bool elem_unboxed = ctx_.unboxed.is_unboxed(shape.element);
            const bool elem_drop = ctx_.unboxed.type_needs_drop(shape.element);
            if (elem_unboxed) {
                if (ins.op == Op::RepeatArray) {
                    if (count > 0) {
                        const Index src = arg(ins, 0);
                        if (slot_type(src) != shape.element) invalid("array element type mismatch");
                        const std::string sp = unboxed_ptr(src);
                        if (shape.length > 16) {
                            const std::string init_lbl = fresh_label();
                            const std::string head_lbl = fresh_label();
                            const std::string body_lbl = fresh_label();
                            const std::string done_lbl = fresh_label();
                            const std::string idx = temp(), cond = temp(), ep = temp(), next = temp();
                            line("br label %" + init_lbl);
                            start_block(init_lbl);
                            line("br label %" + head_lbl);
                            start_block(head_lbl);
                            line(idx + " = phi i32 [ 0, %" + init_lbl + " ], [ " + next + ", %" + body_lbl + " ]");
                            line(cond + " = icmp slt i32 " + idx + ", " + std::to_string(shape.length));
                            line("br i1 " + cond + ", label %" + body_lbl + ", label %" + done_lbl);
                            start_block(body_lbl);
                            line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " + idx);
                            emit_unboxed_copy(ep, sp, shape.element);
                            line(next + " = add nuw nsw i32 " + idx + ", 1");
                            line("br label %" + head_lbl);
                            start_block(done_lbl);
                        } else {
                            for (std::int32_t i = 0; i < shape.length; ++i) {
                                const std::string ep = temp();
                                line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                                     std::to_string(i));
                                emit_unboxed_copy(ep, sp, shape.element);
                            }
                        }
                        if (elem_drop) emit_clear_unboxed_at(sp, shape.element);
                    }
                } else {
                    for (std::int32_t i = 0; i < count; ++i) {
                        const Index src = arg(ins, i);
                        if (slot_type(src) != shape.element) invalid("array element type mismatch");
                        const std::string sp = unboxed_ptr(src);
                        const std::string ep = temp();
                        line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                             std::to_string(i));
                        emit_unboxed_copy(ep, sp, shape.element);
                        if (elem_drop) emit_clear_unboxed_at(sp, shape.element);
                    }
                }
                return;
            }
            std::vector<std::string> vals;
            vals.reserve(static_cast<std::size_t>(count));
            for (std::int32_t i = 0; i < count; ++i) {
                const Index src = arg(ins, i);
                if (slot_type(src) != shape.element) invalid("array element type mismatch");
                vals.push_back(load_value(src));
            }
            const std::string elem_ty = val_llvm_type(shape.element);
            if (ins.op == Op::RepeatArray) {
                if (shape.length > 16) {
                    const std::string init_lbl = fresh_label();
                    const std::string head_lbl = fresh_label();
                    const std::string body_lbl = fresh_label();
                    const std::string done_lbl = fresh_label();
                    const std::string idx = temp(), cond = temp(), ep = temp(), next = temp();
                    line("br label %" + init_lbl);
                    start_block(init_lbl);
                    line("br label %" + head_lbl);
                    start_block(head_lbl);
                    line(idx + " = phi i32 [ 0, %" + init_lbl + " ], [ " + next + ", %" + body_lbl + " ]");
                    line(cond + " = icmp slt i32 " + idx + ", " + std::to_string(shape.length));
                    line("br i1 " + cond + ", label %" + body_lbl + ", label %" + done_lbl);
                    start_block(body_lbl);
                    line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " + idx);
                    line("store " + elem_ty + ' ' + vals[0] + ", ptr " + ep);
                    line(next + " = add nuw nsw i32 " + idx + ", 1");
                    line("br label %" + head_lbl);
                    start_block(done_lbl);
                } else {
                    for (std::int32_t i = 0; i < shape.length; ++i) {
                        const std::string ep = temp();
                        line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                             std::to_string(i));
                        line("store " + elem_ty + ' ' + vals[0] + ", ptr " + ep);
                    }
                }
            } else {
                for (std::int32_t i = 0; i < shape.length; ++i) {
                    const std::string ep = temp();
                    line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                         std::to_string(i));
                    line("store " + elem_ty + ' ' + vals[static_cast<std::size_t>(i)] + ", ptr " + ep);
                }
            }
            return;
        }
        if (owns_type(type)) {
            const std::string object = owned_new(count, "null", "null", ins.pos);
            for (std::int32_t i = 0; i < count; ++i) {
                store_child(object, i, shape.element, ins.args[i]);
            }
            place_owned(ins.dst, type, object);
            return;
        }
        forbid_class_c_alloc(ins.pos, "boxed array");
        ctx_.runtime.array_new = true;
        using salus::native::ArrayElement;
        const auto element = is_boxed_copy_array(shape.element) ? ArrayElement::NestedArray :
                             is_counted_text(shape.element) ? ArrayElement::SharedText : ArrayElement::Scalar;
        const std::string args = "i32 " + std::to_string(count) + ", i32 " +
            std::to_string(static_cast<std::int32_t>(element));
        std::string handle;
        if (ctx_.repl) {
            handle = throwing_call("ptr", "@salus_array_new", args);
        } else {
            handle = temp();
            line(handle + " = call ptr @salus_array_new(" + args + ")");
        }
        for (std::int32_t i = 0; i < count; ++i) {
            const Index src = arg(ins, i);
            if (slot_type(src) != shape.element) {
                invalid("array element type mismatch");
            }
            const std::string value = load_value(src);
            if (is_counted(shape.element)) retain(value, shape.element); // 물리 셀마다 소유 참조 하나를 둔다.
            const std::string cell = array_at(handle, std::to_string(i));
            line("store " + val_llvm_type(shape.element) + ' ' + value + ", ptr " + cell);
        }
        assign(ins.dst, type, handle, true);
    }

    // 부호 없는 비교를 사용하면 음수 첨자도 큰 값으로 판정된다. 한 번의 범위 검사로 음수와 배열 길이 이상을 모두 거른다.
    void index_array(const Instruction& ins) {
        if (ins.args.size() != 2) {
            invalid("array index takes exactly two operands");
        }
        const Index array = arg(ins, 0);
        const Index index = arg(ins, 1);
        const Type raw_array_type = slot_type(array);
        const bool from_ref = raw_array_type.kind == Type::Ref;
        const Type array_type = from_ref ? ctx_.module.refs.at(raw_array_type.shape).element : raw_array_type;
        const ArrayShape& shape = shape_of(ctx_.module, array_type);
        if (slot_type(index) != Type::I32) {
            invalid("array index must be i32");
        }
        if (ins.dst != none && slot_type(ins.dst) != shape.element) {
            invalid("array index result type mismatch");
        }
        const std::string position = load(index);
        if (ctx_.unboxed.is_unboxed_array(array_type)) {
            const std::string in_bounds = temp();
            line(in_bounds + " = icmp ult i32 " + position + ", " + std::to_string(shape.length));
            check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
            if (ins.dst == none) return;
            if (ins.op == Op::TakeElement && (!owns_type(array_type) || from_ref)) {
                invalid("taking an element requires a move-only array");
            }
            const std::string cell = temp();
            line(cell + " = getelementptr inbounds " + ctx_.unboxed.arrays[array_type.shape].llvm_type + ", ptr " +
                 (from_ref ? load(array) : unboxed_ptr(array)) + ", i32 0, i32 " + position);
            if (is_unboxed_borrowed_slot(ins.dst)) {
                if (ins.op == Op::TakeElement) invalid("cannot take an element into a borrowed slot");
                store_borrowed_ptr(ins.dst, cell);
                return;
            }
            if (ctx_.unboxed.is_unboxed(shape.element)) {
                if (ins.op != Op::TakeElement && ctx_.unboxed.type_needs_drop(shape.element)) {
                    invalid("cannot copy a needs_drop array element into an owned slot");
                }
                emit_unboxed_copy(slot_name(ins.dst), cell, shape.element);
                if (ins.op == Op::TakeElement && ctx_.unboxed.type_needs_drop(shape.element)) {
                    emit_clear_unboxed_at(cell, shape.element);
                }
                return;
            }
            const std::string value = temp();
            line(value + " = load " + val_llvm_type(shape.element) + ", ptr " + cell);
            assign(ins.dst, shape.element, value, false);
            return;
        }
        std::string handle;
        if (from_ref) {
            const std::string ref_ptr = load(array);
            handle = temp();
            line(handle + " = load ptr, ptr " + ref_ptr);
        } else {
            handle = load(array);
        }
        const std::string in_bounds = temp();
        line(in_bounds + " = icmp ult i32 " + position + ", " + std::to_string(shape.length));
        check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
        if (ins.dst == none) {
            return;
        }
        if (owns_type(array_type)) {
            if (from_ref && ins.op == Op::TakeElement) invalid("cannot take an element through a reference");
            const std::string cell = owned_cell(handle, position);
            if (is_unboxed_borrowed_slot(ins.dst)) {
                if (ins.op == Op::TakeElement) invalid("cannot take an element into a borrowed slot");
                store_borrowed_ptr(ins.dst, cell);
                return;
            }
            const std::string value = temp();
            line(value + " = load " + val_llvm_type(shape.element) + ", ptr " + cell);
            if (ins.op == Op::TakeElement) {
                if (ctx_.unboxed.is_unboxed(shape.element)) {
                    store_unboxed_owned(ins.dst, shape.element, value);
                } else {
                    line("store ptr null, ptr " + cell);
                    place_owned(ins.dst, shape.element, value);
                }
            } else {
                if (ctx_.unboxed.is_unboxed(shape.element)) store_unboxed_owned(ins.dst, shape.element, value);
                else store(ins.dst, shape.element, value); // 수신자가 해제될 때까지 빌린 상태다.
            }
            return;
        }
        if (ins.op == Op::TakeElement) invalid("taking an element requires a move-only array");
        const std::string cell = array_at(handle, position);
        if (is_unboxed_borrowed_slot(ins.dst)) {
            store_borrowed_ptr(ins.dst, cell);
            return;
        }
        const std::string value = temp();
        line(value + " = load " + val_llvm_type(shape.element) + ", ptr " + cell);
        if (ctx_.unboxed.is_unboxed(shape.element)) {
            store_unboxed_owned(ins.dst, shape.element, value);
        } else {
            assign(ins.dst, shape.element, value, false);
        }
    }

    void array_set(const Instruction& ins) {
        if (ins.args.size() != 3) {
            invalid("array set takes exactly three operands");
        }
        const Index array = arg(ins, 0);
        const Index index = arg(ins, 1);
        const Index val_slot = arg(ins, 2);
        const Type array_type = slot_type(array);
        const ArrayShape& shape = shape_of(ctx_.module, array_type);
        if (slot_type(index) != Type::I32 || slot_type(val_slot) != shape.element) {
            invalid("array set operand type mismatch");
        }
        const std::string position = load(index);
        const std::string in_bounds = temp();
        line(in_bounds + " = icmp ult i32 " + position + ", " + std::to_string(shape.length));
        check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
        if (ctx_.unboxed.is_unboxed_array(array_type)) {
            const std::string& arr_ty = ctx_.unboxed.arrays[array_type.shape].llvm_type;
            std::string dst_ptr;
            if (owns_type(array_type)) {
                dst_ptr = unboxed_ptr(array);
            } else {
                if (ins.dst == none || slot_type(ins.dst) != array_type) {
                    invalid("copy array set requires matching destination slot");
                }
                if (ins.dst != array) {
                    emit_unboxed_copy(slot_name(ins.dst), unboxed_ptr(array), array_type);
                }
                dst_ptr = slot_name(ins.dst);
            }
            const std::string cell = temp();
            line(cell + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " + position);
            if (ctx_.unboxed.type_needs_drop(shape.element)) {
                const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
                emit_unboxed_copy(old_ptr, cell, shape.element);
                hit("mir.bind", ins.pos);
                const std::string vp = unboxed_ptr(val_slot);
                emit_unboxed_copy(cell, vp, shape.element);
                emit_clear_unboxed_at(vp, shape.element);
                emit_drop_unboxed_at(old_ptr, shape.element, false);
                return;
            }
            if (ctx_.unboxed.is_unboxed(shape.element)) {
                hit("mir.bind", ins.pos);
                emit_unboxed_copy(cell, unboxed_ptr(val_slot), shape.element);
                return;
            }
            const std::string next = load_value(val_slot);
            hit("mir.bind", ins.pos);
            line("store " + val_llvm_type(shape.element) + ' ' + next + ", ptr " + cell);
            return;
        }
        const std::string next = load_value(val_slot);
        const std::string handle = load(array);
        if (owns_type(array_type)) {
            const std::string cell = owned_cell(handle, position);
            const bool boxed_owned_elem = owns_type(shape.element) && !ctx_.unboxed.is_unboxed(shape.element);
            std::string old;
            if (boxed_owned_elem || is_counted(shape.element)) {
                old = temp();
                line(old + " = load ptr, ptr " + cell);
            }
            if (is_counted(shape.element)) retain(next, shape.element);
            hit("mir.bind", ins.pos);
            line("store " + val_llvm_type(shape.element) + ' ' + next + ", ptr " + cell);
            if (boxed_owned_elem) {
                clear(val_slot);
                drop_owned(old);
            } else if (is_counted(shape.element)) {
                release(old, shape.element);
            }
            return;
        }
        if (ins.dst == none || slot_type(ins.dst) != array_type) {
            invalid("copy array set requires matching destination slot");
        }
        forbid_class_c_alloc(ins.pos, "array copy-on-write allocation");
        ctx_.runtime.array_for_write = true;
        const std::string args = "ptr " + handle + ", i32 " + std::to_string(shape.length) +
                                 ", i32 " + (ins.dst == array ? "1" : "0");
        std::string writable;
        if (ctx_.repl) {
            writable = throwing_call("ptr", "@salus_array_for_write", args);
        } else {
            writable = temp();
            line(writable + " = call ptr @salus_array_for_write(" + args + ")");
        }
        const std::string cell = array_at(writable, position);
        std::string old;
        if (is_counted(shape.element)) {
            old = temp();
            line(old + " = load ptr, ptr " + cell);
            retain(next, shape.element);
        }
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(shape.element) + ' ' + next + ", ptr " + cell);
        if (is_counted(shape.element)) {
            release(old, shape.element);
        }
        assign(ins.dst, array_type, writable, true);
    }

    void array_detach(const Instruction& ins) {
        if (ins.args.size() != 1) {
            invalid("array detach takes exactly one operand");
        }
        const Index src = arg(ins, 0);
        const Type arr_type = slot_type(src);
        const ArrayShape& shape = shape_of(ctx_.module, arr_type);
        if (ctx_.unboxed.is_unboxed_array(arr_type)) {
            if (ins.dst != none && ins.dst != src) {
                emit_unboxed_copy(slot_name(ins.dst), unboxed_ptr(src), arr_type);
            }
            return;
        }
        if (owns_type(arr_type)) {
            if (ins.dst != none && ins.dst != src) {
                store(ins.dst, arr_type, load(src));
            }
            return;
        }
        forbid_class_c_alloc(ins.pos, "array copy-on-write allocation");
        ctx_.runtime.array_for_write = true;
        const std::string handle = load(src);
        const std::string args = "ptr " + handle + ", i32 " + std::to_string(shape.length) +
                                 ", i32 " + (ins.dst == src ? "1" : "0");
        std::string writable;
        if (ctx_.repl) {
            writable = throwing_call("ptr", "@salus_array_for_write", args);
        } else {
            writable = temp();
            line(writable + " = call ptr @salus_array_for_write(" + args + ")");
        }
        assign(ins.dst, arr_type, writable, true);
    }

    void make_slice(const Instruction& ins) {
        if (ins.args.size() != 3) {
            invalid("make slice takes three operands");
        }
        const Index base = arg(ins, 0);
        const Index lo_slot = arg(ins, 1);
        const Index hi_slot = arg(ins, 2);
        if (slot_type(lo_slot) != Type::I32 || slot_type(hi_slot) != Type::I32) {
            invalid("slice bounds must be i32");
        }
        const Type raw_base_type = slot_type(base);
        const bool from_ref = raw_base_type.kind == Type::Ref;
        const Type base_type = from_ref ? ctx_.module.refs.at(raw_base_type.shape).element : raw_base_type;
        const bool inclusive = (ins.integer & 1) != 0;
        const std::string lo = load(lo_slot);
        const std::string hi = load(hi_slot);

        const auto check_and_len = [&](const std::string& base_len_val) -> std::string {
            const std::string lo_nonneg = temp();
            const std::string hi_ge_lo = temp();
            const std::string lo_hi_ok = temp();
            const std::string hi_ok = temp();
            const std::string ok = temp();
            line(lo_nonneg + " = icmp sge i32 " + lo + ", 0");
            line(hi_ge_lo + " = icmp sge i32 " + hi + ", " + lo);
            line(lo_hi_ok + " = and i1 " + lo_nonneg + ", " + hi_ge_lo);
            line(hi_ok + " = icmp " + std::string(inclusive ? "slt " : "sle ") + "i32 " + hi + ", " + base_len_val);
            line(ok + " = and i1 " + lo_hi_ok + ", " + hi_ok);
            check(ok, ins.pos, "panic.index", "slice range out of bounds");
            const std::string diff = temp();
            line(diff + " = sub nsw i32 " + hi + ", " + lo);
            if (!inclusive) return diff;
            const std::string new_len = temp();
            line(new_len + " = add nsw i32 " + diff + ", 1");
            return new_len;
        };

        std::string new_len;
        std::string data;
        std::string stride;
        if (base_type.kind == Type::Slice) {
            if (base_type.shape >= ctx_.module.slices.size()) invalid("slice shape index out of range");
            const std::string parent = load(base);
            const std::string parent_data = temp();
            const std::string parent_len = temp();
            stride = temp();
            line(parent_data + " = extractvalue { ptr, i32, i32 } " + parent + ", 0");
            line(parent_len + " = extractvalue { ptr, i32, i32 } " + parent + ", 1");
            line(stride + " = extractvalue { ptr, i32, i32 } " + parent + ", 2");
            new_len = check_and_len(parent_len);
            const std::string lo64 = temp();
            const std::string stride64 = temp();
            const std::string off = temp();
            const std::string shifted = temp();
            const std::string is_empty = temp();
            data = temp();
            line(lo64 + " = zext i32 " + lo + " to i64");
            line(stride64 + " = zext i32 " + stride + " to i64");
            line(off + " = mul i64 " + lo64 + ", " + stride64);
            line(shifted + " = getelementptr i8, ptr " + parent_data + ", i64 " + off);
            line(is_empty + " = icmp eq i32 " + new_len + ", 0");
            line(data + " = select i1 " + is_empty + ", ptr null, ptr " + shifted);
        } else if (base_type.kind == Type::Array && ctx_.unboxed.is_unboxed_array(base_type)) {
            const ArrayShape& ash = shape_of(ctx_.module, base_type);
            new_len = check_and_len(std::to_string(ash.length));
            const std::string base_ptr = from_ref ? load(base) : unboxed_ptr(base);
            const std::string elem_ty = val_llvm_type(ash.element);
            const std::string sp = temp();
            const std::string stride64 = temp();
            stride = temp();
            const std::string lo64 = temp();
            const std::string off = temp();
            const std::string shifted = temp();
            const std::string is_empty = temp();
            data = temp();
            line(sp + " = getelementptr " + elem_ty + ", ptr null, i32 1");
            line(stride64 + " = ptrtoint ptr " + sp + " to i64");
            line(stride + " = trunc i64 " + stride64 + " to i32");
            line(lo64 + " = zext i32 " + lo + " to i64");
            line(off + " = mul i64 " + lo64 + ", " + stride64);
            line(shifted + " = getelementptr i8, ptr " + base_ptr + ", i64 " + off);
            line(is_empty + " = icmp eq i32 " + new_len + ", 0");
            line(data + " = select i1 " + is_empty + ", ptr null, ptr " + shifted);
        } else if (base_type.kind == Type::Array && !owns_type(base_type)) {
            const ArrayShape& ash = shape_of(ctx_.module, base_type);
            new_len = check_and_len(std::to_string(ash.length));
            std::string handle;
            if (from_ref) {
                const std::string ref_ptr = load(base);
                handle = temp();
                line(handle + " = load ptr, ptr " + ref_ptr);
            } else {
                handle = load(base);
            }
            ctx_.runtime.array_slice = true;
            data = temp();
            stride = temp();
            line(data + " = call ptr @salus_array_slice_data(ptr " + handle + ", i32 " + lo + ", i32 " + new_len + ")");
            line(stride + " = call i32 @salus_array_slice_stride(ptr " + handle + ")");
        } else {
            std::string base_len;
            std::string handle;
            if (from_ref) {
                const std::string ref_ptr = load(base);
                handle = temp();
                line(handle + " = load ptr, ptr " + ref_ptr);
            } else {
                handle = load(base);
            }
            if (base_type.kind == Type::Array) {
                base_len = std::to_string(shape_of(ctx_.module, base_type).length);
            } else {
                const auto& sh = structure_of(ctx_.module, base_type);
                if (!sh.vector_element) invalid("slice base must be array, Vec, or slice");
                base_len = vector_length(handle);
            }
            new_len = check_and_len(base_len);
            ctx_.runtime.object_slice = true;
            data = temp();
            stride = temp();
            line(data + " = call ptr @salus_object_slice_data(ptr " + handle + ", i32 " + lo + ", i32 " + new_len + ")");
            line(stride + " = call i32 @salus_object_slice_stride()");
        }
        if (ins.dst == none) return;
        const Type dst_type = slot_type(ins.dst);
        if (dst_type.kind != Type::Slice || dst_type.shape >= ctx_.module.slices.size()) {
            invalid("make slice destination must be slice");
        }
        const std::string s0 = temp();
        const std::string s1 = temp();
        const std::string packed = temp();
        line(s0 + " = insertvalue { ptr, i32, i32 } poison, ptr " + data + ", 0");
        line(s1 + " = insertvalue { ptr, i32, i32 } " + s0 + ", i32 " + new_len + ", 1");
        line(packed + " = insertvalue { ptr, i32, i32 } " + s1 + ", i32 " + stride + ", 2");
        store(ins.dst, dst_type, packed);
    }

    void slice_len(const Instruction& ins) {
        if (ins.args.size() != 1) invalid("slice len takes one operand");
        const Index sl = arg(ins, 0);
        const Type sl_type = slot_type(sl);
        if (sl_type.kind != Type::Slice || sl_type.shape >= ctx_.module.slices.size()) {
            invalid("slice len requires slice operand");
        }
        if (ins.dst == none) return;
        const std::string sv = load(sl);
        const std::string len = temp();
        line(len + " = extractvalue { ptr, i32, i32 } " + sv + ", 1");
        store(ins.dst, Type::I32, len);
    }

    void slice_index(const Instruction& ins) {
        if (ins.args.size() != 2) invalid("slice index takes two operands");
        const Index sl = arg(ins, 0);
        const Index idx_slot = arg(ins, 1);
        const Type sl_type = slot_type(sl);
        if (sl_type.kind != Type::Slice || sl_type.shape >= ctx_.module.slices.size()) {
            invalid("slice index requires slice operand");
        }
        if (slot_type(idx_slot) != Type::I32) invalid("slice index must be i32");
        const Type elem = ctx_.module.slices[sl_type.shape].element;
        if (ins.dst != none && slot_type(ins.dst) != elem) invalid("slice index result type mismatch");
        const std::string sv = load(sl);
        const std::string pos = load(idx_slot);
        const std::string len = temp();
        const std::string in_bounds = temp();
        line(len + " = extractvalue { ptr, i32, i32 } " + sv + ", 1");
        line(in_bounds + " = icmp ult i32 " + pos + ", " + len);
        check(in_bounds, ins.pos, "panic.index", "slice index out of bounds");
        if (ins.dst == none) return;
        const std::string data = temp();
        const std::string stride = temp();
        const std::string pos64 = temp();
        const std::string stride64 = temp();
        const std::string off = temp();
        const std::string cell = temp();
        line(data + " = extractvalue { ptr, i32, i32 } " + sv + ", 0");
        line(stride + " = extractvalue { ptr, i32, i32 } " + sv + ", 2");
        line(pos64 + " = zext i32 " + pos + " to i64");
        line(stride64 + " = zext i32 " + stride + " to i64");
        line(off + " = mul i64 " + pos64 + ", " + stride64);
        line(cell + " = getelementptr inbounds i8, ptr " + data + ", i64 " + off);
        if (is_unboxed_borrowed_slot(ins.dst)) {
            store_borrowed_ptr(ins.dst, cell);
            return;
        }
        if (ctx_.unboxed.is_unboxed(elem)) {
            emit_unboxed_copy(slot_name(ins.dst), cell, elem);
            return;
        }
        const std::string val = temp();
        line(val + " = load " + val_llvm_type(elem) + ", ptr " + cell);
        if (owns_type(elem)) {
            store(ins.dst, elem, val);
        } else {
            assign(ins.dst, elem, val, false);
        }
    }

    void slice_set(const Instruction& ins) {
        if (ins.args.size() != 3) invalid("slice set takes three operands");
        const Index sl = arg(ins, 0);
        const Index idx_slot = arg(ins, 1);
        const Index val_slot = arg(ins, 2);
        const Type sl_type = slot_type(sl);
        if (sl_type.kind != Type::Slice || sl_type.shape >= ctx_.module.slices.size()) {
            invalid("slice set requires slice operand");
        }
        const Type elem = ctx_.module.slices[sl_type.shape].element;
        if (slot_type(idx_slot) != Type::I32 || slot_type(val_slot) != elem) {
            invalid("slice set operand type mismatch");
        }
        const std::string sv = load(sl);
        const std::string pos = load(idx_slot);
        const std::string len = temp();
        const std::string in_bounds = temp();
        line(len + " = extractvalue { ptr, i32, i32 } " + sv + ", 1");
        line(in_bounds + " = icmp ult i32 " + pos + ", " + len);
        check(in_bounds, ins.pos, "panic.index", "slice index out of bounds");
        const std::string data = temp();
        const std::string stride = temp();
        const std::string pos64 = temp();
        const std::string stride64 = temp();
        const std::string off = temp();
        const std::string cell = temp();
        line(data + " = extractvalue { ptr, i32, i32 } " + sv + ", 0");
        line(stride + " = extractvalue { ptr, i32, i32 } " + sv + ", 2");
        line(pos64 + " = zext i32 " + pos + " to i64");
        line(stride64 + " = zext i32 " + stride + " to i64");
        line(off + " = mul i64 " + pos64 + ", " + stride64);
        line(cell + " = getelementptr inbounds i8, ptr " + data + ", i64 " + off);
        if (ctx_.unboxed.type_needs_drop(elem)) {
            const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
            emit_unboxed_copy(old_ptr, cell, elem);
            hit("mir.bind", ins.pos);
            const std::string vp = unboxed_ptr(val_slot);
            emit_unboxed_copy(cell, vp, elem);
            emit_clear_unboxed_at(vp, elem);
            emit_drop_unboxed_at(old_ptr, elem, false);
            return;
        }
        if (ctx_.unboxed.is_unboxed(elem)) {
            hit("mir.bind", ins.pos);
            emit_unboxed_copy(cell, unboxed_ptr(val_slot), elem);
            return;
        }
        const std::string next = load_value(val_slot);
        const bool boxed_owned_elem = owns_type(elem) && !ctx_.unboxed.is_unboxed(elem);
        const bool counted_elem = is_counted(elem);
        std::string old;
        if (boxed_owned_elem || counted_elem) {
            old = temp();
            line(old + " = load ptr, ptr " + cell);
        }
        if (counted_elem) retain(next, elem);
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + cell);
        if (boxed_owned_elem) {
            clear(val_slot);
            drop_owned(old);
        } else if (counted_elem) {
            release(old, elem);
        }
    }

    void make_struct(const Instruction& ins) {
        if (ins.dst == none) {
            invalid("struct constructor without destination slot");
        }
        const Type type = slot_type(ins.dst);
        const StructShape& shape = structure_of(ctx_.module, type);
        const auto& fields = shape.layout(ins.integer);
        if (ins.args.size() != fields.size()) {
            invalid("struct initializer count does not match its shape");
        }
        if (ctx_.unboxed.is_unboxed_struct(type)) {
            const auto& st = ctx_.unboxed.structs[type.shape];
            const std::string dst_ptr = slot_name(ins.dst);
            if (st.is_enum || st.repr_c || fields.empty()) {
                line("store " + st.llvm_type + " zeroinitializer, ptr " + dst_ptr);
            }
            const std::string& gep_ty =
                st.is_enum ? st.variant_types.at(static_cast<std::size_t>(ins.integer)) : st.llvm_type;
            for (std::size_t i = 0; i < fields.size(); ++i) {
                const Index src = ins.args[i];
                if (slot_type(src) != fields[i]) invalid("aggregate member type mismatch");
                const std::string fp = temp();
                line(fp + " = getelementptr inbounds " + gep_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                     std::to_string(i));
                if (ctx_.unboxed.is_unboxed(fields[i])) {
                    const std::string sp = unboxed_ptr(src);
                    emit_unboxed_copy(fp, sp, fields[i]);
                    if (ctx_.unboxed.type_needs_drop(fields[i])) {
                        emit_clear_unboxed_at(sp, fields[i]);
                    }
                } else {
                    std::string v = load_value(src);
                    std::string fty = val_llvm_type(fields[i]);
                    if (st.repr_c && fields[i] == Type::Bool) {
                        const std::string widened = temp();
                        line(widened + " = zext i1 " + v + " to i8");
                        v = widened;
                        fty = "i8";
                    }
                    line("store " + fty + ' ' + v + ", ptr " + fp);
                }
            }
            if (shape.destructor != none) {
                const std::string flag_ptr = temp();
                line(flag_ptr + " = getelementptr inbounds " + st.llvm_type + ", ptr " + dst_ptr + ", i32 0, i32 " +
                     std::to_string(st.live_flag_index));
                line("store i8 1, ptr " + flag_ptr);
            }
            return;
        }
        std::string destructor = "null";
        std::string drop_hit = "null";
        if (shape.destructor != none) {
            if (shape.destructor >= ctx_.module.functions.size()) {
                invalid("destructor index out of range");
            }
            destructor = destructor_symbol(shape.destructor);
            if (ctx_.hits && ctx_.located()) {
                const std::uint32_t file = ctx_.file_of(ins.pos);
                ctx_.runtime.drop_hit_files.insert(file);
                drop_hit = std::string(kDropHit) + '.' + std::to_string(file);
            } else if (ctx_.hits) {
                drop_hit = std::string(kDropHit);
            }
        }
        if (shape.is_box) {
            forbid_class_c_alloc(ins.pos, "Box::new");
        }
        const std::string object =
            owned_new(static_cast<std::int32_t>(fields.size()), destructor, drop_hit, ins.pos, shape.destructor);
        for (std::size_t i = 0; i < fields.size(); ++i) {
            store_child(object, static_cast<std::int32_t>(i), fields[i], ins.args[i]);
        }
        place_owned(ins.dst, type, object);
    }

    void vector_operation(const Instruction& ins) {
        const Index receiver = arg(ins, 0);
        const auto& shape = structure_of(ctx_.module, slot_type(receiver));
        if (!shape.vector_element) invalid("vector operation requires a Vec receiver");
        const std::string object = load(receiver);
        if (ins.op == Op::VecLen) {
            store(ins.dst, Type::I32, vector_length(object));
            return;
        }
        if (ins.op == Op::VecRetainFinish) {
            ctx_.runtime.vector_retain = true;
            line("call void @salus_vector_retain_finish(ptr " + object + ")");
            return;
        }
        const Type element = *shape.vector_element;
        const bool boxed_owned_elem = owns_type(element) && !ctx_.unboxed.is_unboxed(element);
        const Index src = arg(ins, 1);
        if (ins.op == Op::VecRetainKeep) {
            if (slot_type(src) != Type::I32) invalid("vector retain index type mismatch");
            ctx_.runtime.vector_retain = true;
            line("call void @salus_vector_retain_keep(ptr " + object + ", i32 " + load(src) + ")");
            return;
        }
        if (ins.op == Op::VecSet) {
            const Index idx_slot = arg(ins, 1);
            const Index val_slot = arg(ins, 2);
            if (slot_type(idx_slot) != Type::I32 || slot_type(val_slot) != element)
                invalid("vector set operand type mismatch");
            const std::string index = load(idx_slot);
            const std::string length = vector_length(object);
            const std::string in_bounds = temp();
            line(in_bounds + " = icmp ult i32 " + index + ", " + length);
            check(in_bounds, ins.pos, "panic.index", vector_index_error);
            const std::string cell = owned_cell(object, index);
            const std::string next = load_value(val_slot);
            std::string old;
            if (boxed_owned_elem || is_counted(element)) {
                old = temp();
                line(old + " = load ptr, ptr " + cell);
            }
            if (is_counted(element)) retain(next, element);
            hit("mir.bind", ins.pos);
            line("store " + val_llvm_type(element) + ' ' + next + ", ptr " + cell);
            if (boxed_owned_elem) {
                clear(val_slot);
                drop_owned(old);
            } else if (is_counted(element)) {
                release(old, element);
            }
            return;
        }
        const bool reject = ins.op == Op::VecRetainReject;
        const bool remove = ins.op == Op::VecRemove;
        const bool swap_remove = ins.op == Op::VecSwapRemove;
        if (ins.op == Op::VecElement || ins.op == Op::VecIndex || remove || swap_remove || reject) {
            if (slot_type(src) != Type::I32 || (ins.dst != none && slot_type(ins.dst) != element))
                invalid("vector index or element type mismatch");
            const bool moves = remove || swap_remove || reject;
            const std::string index = load(src);
            // 부호 없는 비교라 음수 첨자도 범위 밖으로 걸린다.
            if (remove || swap_remove || ins.op == Op::VecIndex) {
                const std::string length = vector_length(object);
                const std::string in_bounds = temp();
                line(in_bounds + " = icmp ult i32 " + index + ", " + length);
                check(in_bounds, ins.pos, "panic.index", vector_index_error);
            }
            const std::string cell = owned_cell(object, index);
            if (ins.dst != none && is_unboxed_borrowed_slot(ins.dst)) {
                if (moves) invalid("cannot move vector element into borrowed slot");
                store_borrowed_ptr(ins.dst, cell);
                return;
            }
            std::string value;
            const bool needs_discard_drop = ins.dst == none && moves && (boxed_owned_elem || is_counted(element));
            if (ins.dst != none || needs_discard_drop) {
                value = temp();
                line(value + " = load " + val_llvm_type(element) + ", ptr " + cell);
            }
            if (swap_remove) {
                ctx_.runtime.vector_swap_erase = true;
                line("call void @salus_vector_swap_erase(ptr " + object + ", i32 " + index + ")");
            } else if (remove) {
                ctx_.runtime.vector_erase = true;
                line("call void @salus_vector_erase(ptr " + object + ", i32 " + index + ")");
            } else if (reject) {
                ctx_.runtime.vector_retain = true;
                line("call void @salus_vector_retain_reject(ptr " + object + ", i32 " + index + ")");
            }
            if (ins.dst == none) {
                if (boxed_owned_elem && moves) drop_owned(value);
                else if (is_counted(element) && moves) release(value, element);
                return;
            }
            if (ctx_.unboxed.is_unboxed(element)) store_unboxed_owned(ins.dst, element, value);
            else if (moves && owns_type(element)) place_owned(ins.dst, element, value);
            else assign(ins.dst, element, value, moves);
            return;
        }
        if (slot_type(src) != element) invalid("vector element type mismatch");
        using salus::native::OwnedChild;
        const OwnedChild kind = child_kind_of(element);
        forbid_class_c_alloc(ins.pos, "Vec::push");
        ctx_.runtime.vector_append = true;
        const std::string cell = temp();
        line(cell + " = call ptr @salus_vector_append(ptr " + object + ", i32 " +
             std::to_string(static_cast<std::int32_t>(kind)) + ")");
        const std::string ok = temp();
        line(ok + " = icmp ne ptr " + cell + ", null");
        // 할당에 실패하면 원래 슬롯이 원소를 계속 소유한다.
        check(ok, ins.pos, "panic.vector", vector_growth_error);
        const std::string value = load_value(src);
        if (is_counted(element)) retain(value, element);
        line("store " + val_llvm_type(element) + ' ' + value + ", ptr " + cell);
        if (boxed_owned_elem) clear(src);
    }

    std::string vector_length(const std::string& object) {
        ctx_.runtime.vector_len = true;
        const std::string length = temp();
        line(length + " = call i32 @salus_vector_len(ptr " + object + ")");
        return length;
    }

    // Field는 이동 전용 자식은 빌리고 복사 가능한 자식은 복사한다. TakeField는
    // 자식을 꺼내 이동하고 그 셀을 비운다.
    void field(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type raw_src_type = slot_type(src);
        const bool from_ref = raw_src_type.kind == Type::Ref;
        const Type src_type = from_ref ? ctx_.module.refs.at(raw_src_type.shape).element : raw_src_type;
        const auto& shape = structure_of(ctx_.module, src_type);
        const Type type = shape.layout(ins.integer).at(ins.target);
        std::string cell;
        bool repr_c_bool = false;
        if (ctx_.unboxed.is_unboxed_struct(src_type)) {
            const auto& st = ctx_.unboxed.structs[src_type.shape];
            const std::string& gep_ty =
                st.is_enum ? st.variant_types.at(static_cast<std::size_t>(ins.integer)) : st.llvm_type;
            repr_c_bool = st.repr_c && type == Type::Bool;
            const std::string struct_ptr = from_ref ? load(src) : unboxed_ptr(src);
            cell = temp();
            line(cell + " = getelementptr inbounds " + gep_ty + ", ptr " + struct_ptr + ", i32 0, i32 " +
                 std::to_string(ins.target));
        } else {
            std::string obj_handle;
            if (from_ref) {
                const std::string ref_ptr = load(src);
                obj_handle = temp();
                line(obj_handle + " = load ptr, ptr " + ref_ptr);
            } else {
                obj_handle = load(src);
            }
            cell = owned_cell(obj_handle, std::to_string(ins.target));
        }
        if (ins.dst == none) return;
        if (is_unboxed_borrowed_slot(ins.dst)) {
            if (ins.op == Op::TakeField) invalid("cannot take a field into a borrowed slot");
            store_borrowed_ptr(ins.dst, cell);
            return;
        }
        if (ctx_.unboxed.is_unboxed(type)) {
            if (ins.op != Op::TakeField && ctx_.unboxed.type_needs_drop(type)) {
                invalid("cannot copy a needs_drop field into an owned slot");
            }
            emit_unboxed_copy(slot_name(ins.dst), cell, type);
            if (ins.op == Op::TakeField && ctx_.unboxed.type_needs_drop(type)) {
                emit_clear_unboxed_at(cell, type);
            }
            return;
        }
        const std::string mem_ty = repr_c_bool ? std::string("i8") : val_llvm_type(type);
        const std::string raw = temp();
        line(raw + " = load " + mem_ty + ", ptr " + cell);
        std::string value = raw;
        if (repr_c_bool) {
            value = temp();
            line(value + " = icmp ne i8 " + raw + ", 0");
        }
        if (ins.op == Op::TakeField) {
            if (!owns_type(type)) invalid("taking a field requires a move-only type");
            line("store ptr null, ptr " + cell);
            place_owned(ins.dst, type, value);
        } else {
            assign(ins.dst, type, value, false); // 이동 전용 필드를 빌리거나 공유 복사 배열을 retain한다.
        }
    }

    void store_field(const Instruction& ins) {
        const Index receiver = arg(ins, 0);
        const Index source = arg(ins, 1);
        const Type raw_rec_type = slot_type(receiver);
        const bool from_ref = raw_rec_type.kind == Type::Ref;
        const Type rec_type = from_ref ? ctx_.module.refs.at(raw_rec_type.shape).element : raw_rec_type;
        const Type type = structure_of(ctx_.module, rec_type).fields.at(ins.target);
        if (slot_type(source) != type) invalid("field assignment type mismatch");
        if (ctx_.unboxed.is_unboxed_struct(rec_type)) {
            const auto& st = ctx_.unboxed.structs[rec_type.shape];
            const std::string struct_ptr = from_ref ? load(receiver) : unboxed_ptr(receiver);
            const std::string cell = temp();
            line(cell + " = getelementptr inbounds " + st.llvm_type + ", ptr " + struct_ptr +
                 ", i32 0, i32 " + std::to_string(ins.target));
            if (ctx_.unboxed.type_needs_drop(type)) {
                const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
                emit_unboxed_copy(old_ptr, cell, type);
                hit("mir.bind", ins.pos);
                const std::string sp = unboxed_ptr(source);
                emit_unboxed_copy(cell, sp, type);
                emit_clear_unboxed_at(sp, type);
                emit_drop_unboxed_at(old_ptr, type, false);
                return;
            }
            if (ctx_.unboxed.is_unboxed(type)) {
                hit("mir.bind", ins.pos);
                emit_unboxed_copy(cell, unboxed_ptr(source), type);
                return;
            }
            std::string next = load_value(source);
            std::string fty = val_llvm_type(type);
            if (st.repr_c && type == Type::Bool) {
                const std::string widened = temp();
                line(widened + " = zext i1 " + next + " to i8");
                next = widened;
                fty = "i8";
            }
            hit("mir.bind", ins.pos);
            line("store " + fty + ' ' + next + ", ptr " + cell);
            return;
        }
        std::string obj_handle;
        if (from_ref) {
            const std::string ref_ptr = load(receiver);
            obj_handle = temp();
            line(obj_handle + " = load ptr, ptr " + ref_ptr);
        } else {
            obj_handle = load(receiver);
        }
        const std::string cell = owned_cell(obj_handle, std::to_string(ins.target));
        const std::string next = load_value(source);
        const bool boxed_owned_field = owns_type(type) && !ctx_.unboxed.is_unboxed(type);
        std::string old;
        if (boxed_owned_field || is_counted(type)) {
            old = temp();
            line(old + " = load ptr, ptr " + cell);
        }
        if (is_counted(type)) retain(next, type);
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(type) + ' ' + next + ", ptr " + cell);
        if (boxed_owned_field) {
            clear(source);
            drop_owned(old);
        } else if (is_counted(type)) {
            release(old, type);
        }
    }

    // 소유 슬롯을 피연산자 순서대로 drop하며, 파괴 전에 각 슬롯을 비운다.
    void drop(const Instruction& ins) {
        for (Index slot : ins.args) {
            const Type t = slot_type(slot);
            if (!owns_type(t)) invalid("drop requires a move-only slot");
            if (ctx_.unboxed.is_unboxed(t)) {
                if (ctx_.unboxed.type_needs_drop(t) && !is_unboxed_borrowed_slot(slot)) {
                    emit_drop_unboxed_at(slot_name(slot), t, false);
                }
                continue;
            }
            const std::string value = load(slot);
            clear(slot);
            drop_owned(value);
        }
    }

    std::string coro_position(Position pos) const {
        return "i32 " + std::to_string(ctx_.file_of(pos)) + ", " + position_args(pos);
    }

    std::string coro_suspend_req(const std::string& result_type, std::string_view req_symbol,
                                 const std::string& req_args) {
        const Index sid = suspend_id_.at(current_pc_);
        if (sid == 0) invalid("missing coroutine suspend id");
        line("call void " + std::string(req_symbol) + "(" + req_args + ")");
        line("store i32 " + std::to_string(sid) + ", ptr %state_ptr");
        line("ret i32 1");
        start_block("resume." + std::to_string(sid));
        ctx_.runtime.coro_core = true;
        const std::string raw = throwing_call("i32", "@salus_coro_take_reply", "ptr %cx");
        if (result_type == "void") return "";
        if (result_type == "i1") {
            const std::string b = temp();
            line(b + " = icmp ne i32 " + raw + ", 0");
            return b;
        }
        return raw;
    }

    void coro_task_req(const Instruction& ins, const char* req_symbol, bool& used, Type result,
                       std::initializer_list<Type> parameters) {
        if (!ctx_.module.tasks || ins.args.size() != parameters.size()) invalid("invalid task operation");
        std::string args = "ptr %cx, ";
        Index index = 0;
        for (Type type : parameters) {
            const Index slot = arg(ins, index++);
            if (slot_type(slot) != type) invalid("task argument type mismatch");
            args += llvm_type(type) + ' ' + load(slot) + ", ";
        }
        args += coro_position(ins.pos);
        used = true;
        if (result == Type::Bool) {
            const std::string flag = coro_suspend_req("i1", req_symbol, args);
            if (ins.dst != none) store(ins.dst, Type::Bool, flag);
            return;
        }
        if (result == Type::Unit && ins.dst != none) invalid("unit task operation with destination slot");
        const std::string value = coro_suspend_req(result == Type::Unit ? "void" : llvm_type(result), req_symbol, args);
        if (result != Type::Unit) store(ins.dst, result, value);
    }

    // ---- 협력 태스크: 채널, 스코프와 spawn -------------------

    void task_call(const Instruction& ins, const char* callee, Type result,
                   std::initializer_list<Type> parameters) {
        if (!ctx_.module.tasks || ins.args.size() != parameters.size()) invalid("invalid task operation");
        std::string args;
        Index index = 0;
        for (Type type : parameters) {
            const Index slot = arg(ins, index++);
            if (slot_type(slot) != type) invalid("task argument type mismatch");
            args += llvm_type(type) + ' ' + load(slot) + ", ";
        }
        args += ctx_.task_position(ins.pos);
        const std::string symbol = ctx_.task_entry(callee);
        if (result == Type::Bool) {
            // C ABI 플래그는 i32이고, MIR 결과는 i1이다(또는 버려진다).
            const std::string flag = throwing_call("i32", symbol, args);
            if (ins.dst == none) return;
            const std::string value = temp();
            line(value + " = icmp ne i32 " + flag + ", 0");
            store(ins.dst, Type::Bool, value);
            return;
        }
        if (result == Type::Unit && ins.dst != none) invalid("unit task operation with destination slot");
        store(ins.dst, result, throwing_call(llvm_type(result), symbol, args));
    }

    // JumpExpired(scope) / JumpCancelled(): 예외를 던지지 않는 폴링으로, 0이 아니면
    // 대상으로 분기하고 그렇지 않으면 다음으로 진행한다(분기 적중 없음).
    void poll_jump(const Instruction& ins) {
        if (!ctx_.module.tasks) invalid("task operation in a module without tasks");
        if (ins.dst != none) invalid("conditional jump has no result");
        if (ins.target >= fn_.code.size()) invalid("control-flow target out of range");
        const std::string flag = temp();
        if (ins.op == Op::JumpExpired) {
            if (ins.args.size() != 1) invalid("invalid task operation");
            const Index scope = arg(ins, 0);
            if (slot_type(scope) != Type::TaskScope) invalid("task argument type mismatch");
            const std::string handle = load(scope);
            ctx_.runtime.scope_expired = true;
            line(flag + " = call i32 @salus_scope_expired(i32 " + handle + ")");
        } else {
            if (!ins.args.empty()) invalid("invalid task operation");
            ctx_.runtime.task_cancelled = true;
            line(flag + " = call i32 @salus_task_cancelled()");
        }
        const std::string taken = temp();
        line(taken + " = icmp ne i32 " + flag + ", 0");
        const std::string next = fresh_label();
        line("br i1 " + taken + ", label %" + pc_label(ins.target) + ", label %" + next);
        start_block(next);
    }

    // 취소를 전파한다. MIR이 이미 일반 drop을 생성했으므로
    // 반환 전에 프레임의 복사 배열 참조만 해제하고 0 값을 반환하며,
    // 반환 적중, 사후 조건과 %retval을 우회한다.
    void cancel_return(const Instruction& ins) {
        if (!ctx_.module.tasks) invalid("task operation in a module without tasks");
        if (ins.dst != none || !ins.args.empty()) invalid("cancel return takes no operands");
        release_counted_slots();
        if (coroutine_) {
            if (fn_.result != Type::Unit) {
                line("store " + coro_result_storage_type(fn_) + " zeroinitializer, ptr %retval");
            }
            line("ret i32 0");
            open_ = false;
            return;
        }
        if (fn_.result == Type::Unit || is_unboxed_indirect_ret(fn_)) {
            line("ret void");
        } else {
            line("ret " + ret_llvm_type(fn_) + " zeroinitializer");
        }
        open_ = false;
    }

    // 평가된 인수를 런타임 소유 상자에 담고 대상의
    // 콜백을 제출한다. 복사 배열은 런타임이 저장하고 retain한다.
    void spawn(const Instruction& ins) {
        if (!ctx_.module.tasks) invalid("task operation in a module without tasks");
        if (ins.dst != none) invalid("spawn has no result");
        if (ins.target >= ctx_.module.functions.size()) invalid("spawn target out of range");
        const Function& callee = ctx_.module.functions[ins.target];
        const bool job = ins.op == Op::SpawnJob;
        if (callee.result != (job ? Type::I32 : Type::Unit)) invalid("spawn target result type mismatch");
        if (ins.args.size() != 1 + callee.parameters + job ||
            callee.parameters > callee.slots.size()) {
            invalid("spawn argument count mismatch");
        }
        const Index scope = arg(ins, 0);
        if (slot_type(scope) != Type::TaskScope) invalid("expected a spawn scope");
        for (std::size_t k = 0; k < callee.parameters; ++k) {
            const Type type = callee.slots[k];
            if (slot_type(arg(ins, k + 1)) != type) invalid("spawn argument type mismatch");
            if (owns_type(type) && !is_arc_type(ctx_.module, type)) invalid("move-only spawn parameter");
        }
        const std::string scope_value = load(scope);
        ctx_.runtime.args_new = true;
        const std::string box = throwing_call("ptr", "@salus_args_new", "i32 " + std::to_string(callee.parameters));
        for (std::size_t k = 0; k < callee.parameters; ++k) {
            const Type type = callee.slots[k];
            const std::string value = load(ins.args[k + 1]);
            const std::string index = std::to_string(k);
            if (is_copy_array(type)) {
                ctx_.runtime.args_keep_array = true;
                line("call void @salus_args_keep_array(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else if (is_counted_text(type)) {
                ctx_.runtime.args_keep_text = true;
                line("call void @salus_args_keep_text(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else if (is_arc_type(ctx_.module, type)) {
                ctx_.runtime.args_keep_owned = true;
                line("call void @salus_args_keep_owned(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
                clear(ins.args[k + 1]);
            } else {
                ctx_.runtime.args_cell = true;
                const std::string cell = temp();
                line(cell + " = call ptr @salus_args_cell(ptr " + box + ", i32 " + index + ")");
                line("store " + llvm_type(type) + ' ' + value + ", ptr " + cell);
            }
        }
        if (coroutine_) {
            if (job) {
                if (slot_type(ins.args.back()) != Type::I32) invalid("expected a job priority");
                ctx_.runtime.coro_req_spawn_job = true;
                const std::string ahead = ctx_.ahead_kernels[ins.target] ? "1" : "0";
                const std::string prio = load(ins.args.back());
                const std::string operands = "ptr %cx, i32 " + scope_value + ", ptr " +
                    coro_task_symbol(ins.target) + ", ptr " + coro_poll_symbol(ins.target) + ", ptr " +
                    task_symbol(ins.target) + ", ptr " + box + ", i32 " + ahead + ", i32 " + prio + ", " +
                    coro_position(ins.pos);
                coro_suspend_req("void", "@salus_coro_req_spawn_job", operands);
            } else {
                ctx_.runtime.coro_req_spawn = true;
                const std::string operands = "ptr %cx, i32 " + scope_value + ", ptr " +
                    coro_task_symbol(ins.target) + ", ptr " + coro_poll_symbol(ins.target) + ", ptr " + box + ", " +
                    coro_position(ins.pos);
                coro_suspend_req("void", "@salus_coro_req_spawn", operands);
            }
            return;
        }
        const char* symbol = "@salus_task_spawn";
        std::string operands = "i32 " + scope_value + ", ptr " + task_symbol(ins.target) + ", ptr " + box +
                               ", " + ctx_.task_position(ins.pos);
        if (job) {
            if (slot_type(ins.args.back()) != Type::I32) invalid("expected a job priority");
            operands += ", i32 " + load(ins.args.back());
            if (ctx_.ahead_kernels[ins.target]) {
                ctx_.runtime.job_spawn_ahead = true;
                symbol = "@salus_job_spawn_ahead";
            } else {
                ctx_.runtime.job_spawn = true;
                symbol = "@salus_job_spawn";
            }
        } else {
            ctx_.runtime.task_spawn = true;
        }
        throwing_call("void", ctx_.task_entry(symbol), operands);
    }

    void supervise(const Instruction& ins) {
        if (!ctx_.module.tasks) invalid("supervise operation in a module without tasks");
        if (ins.target >= ctx_.module.functions.size() || ins.secondary_target >= ctx_.module.functions.size())
            invalid("supervise target out of range");
        const Function& callee = ctx_.module.functions[ins.target];
        if (ins.args.size() != 2 + callee.parameters || callee.parameters > callee.slots.size())
            invalid("supervise argument count mismatch");
        const std::string max_r = load(arg(ins, 0));
        const std::string win_t = load(arg(ins, 1));
        ctx_.runtime.args_new = true;
        const std::string box = throwing_call("ptr", "@salus_args_new", "i32 " + std::to_string(callee.parameters));
        for (std::size_t k = 0; k < callee.parameters; ++k) {
            const Type type = callee.slots[k];
            const std::string value = load(ins.args[k + 2]);
            const std::string index = std::to_string(k);
            if (is_copy_array(type)) {
                ctx_.runtime.args_keep_array = true;
                line("call void @salus_args_keep_array(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else if (is_counted_text(type)) {
                ctx_.runtime.args_keep_text = true;
                line("call void @salus_args_keep_text(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else if (is_arc_type(ctx_.module, type)) {
                ctx_.runtime.args_keep_owned = true;
                line("call void @salus_args_keep_owned(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
                clear(ins.args[k + 2]);
            } else {
                ctx_.runtime.args_cell = true;
                const std::string cell = temp();
                line(cell + " = call ptr @salus_args_cell(ptr " + box + ", i32 " + index + ")");
                line("store " + llvm_type(type) + ' ' + value + ", ptr " + cell);
            }
        }
        const std::string notify_sym = "@salus_notify_" + std::to_string(ins.secondary_target);
        if (coroutine_) {
            const Index sid = suspend_id_.at(current_pc_);
            if (sid == 0) invalid("missing supervise suspend id");
            ctx_.runtime.coro_supervise = true;
            const std::string operands = "i32 " + max_r + ", i32 " + win_t + ", ptr " +
                coro_task_symbol(ins.target) + ", ptr " + coro_poll_symbol(ins.target) + ", ptr " + box + ", ptr " +
                notify_sym + ", " + coro_position(ins.pos);
            const std::string sup = throwing_call("ptr", "@salus_coro_supervise_new", operands);
            line("store ptr " + sup + ", ptr %child_ptr");
            line("store ptr @salus_coro_supervise_free, ptr %child_free_ptr");
            const std::string loop_lbl = "sup.loop." + std::to_string(sid);
            const std::string pend_lbl = "sup.pend." + std::to_string(sid);
            const std::string done_lbl = "sup.done." + std::to_string(sid);
            line("br label %" + loop_lbl);
            start_block(loop_lbl);
            const std::string cur_sup = temp();
            line(cur_sup + " = load ptr, ptr %child_ptr");
            const std::string st = throwing_call("i32", "@salus_coro_supervise_poll",
                                                 "ptr " + cur_sup + ", ptr %cx, ptr %sup_out");
            const std::string is_pend = temp();
            line(is_pend + " = icmp ne i32 " + st + ", 0");
            line("br i1 " + is_pend + ", label %" + pend_lbl + ", label %" + done_lbl);
            start_block(pend_lbl);
            line("store i32 " + std::to_string(sid) + ", ptr %state_ptr");
            line("ret i32 1");
            start_block("resume." + std::to_string(sid));
            line("br label %" + loop_lbl);
            start_block(done_lbl);
            const std::string raw = temp();
            line(raw + " = load i32, ptr %sup_out");
            line("store ptr null, ptr %child_ptr");
            line("store ptr null, ptr %child_free_ptr");
            line("call void @salus_coro_supervise_free(ptr " + cur_sup + ")");
            const std::string ok = temp();
            line(ok + " = icmp ne i32 " + raw + ", 0");
            store(ins.dst, Type::Bool, ok);
            return;
        }
        ctx_.runtime.task_supervise = true;
        const std::string operands = "i32 " + max_r + ", i32 " + win_t + ", ptr " + task_symbol(ins.target) +
                                     ", ptr " + box + ", ptr " + notify_sym + ", i32 " +
                                     std::to_string(ins.pos.file) + ", i32 " + std::to_string(ins.pos.line) +
                                     ", i32 " + std::to_string(ins.pos.column);
        const std::string raw = throwing_call("i32", "@salus_task_supervise_at", operands);
        const std::string ok = temp();
        line(ok + " = icmp ne i32 " + raw + ", 0");
        store(ins.dst, Type::Bool, ok);
    }

    void ref_address(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported reference operation");
        if (ins.args.size() != 1) invalid("RefAddress takes one operand");
        const Index src = arg(ins, 0);
        const Type dst_t = slot_type(ins.dst);
        if (dst_t.kind != Type::Ref || dst_t.shape >= ctx_.module.refs.size())
            invalid("RefAddress destination must be Ref");
        if (slot_type(src) != ctx_.module.refs[dst_t.shape].element)
            invalid("RefAddress source type mismatch");
        const std::string addr = is_unboxed_borrowed_slot(src) ? unboxed_ptr(src) : slot_name(src);
        store(ins.dst, dst_t, addr);
    }

    void ref_field(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported reference operation");
        if (ins.args.size() != 1) invalid("RefField takes one operand");
        const Index base = arg(ins, 0);
        const Type raw_base_t = slot_type(base);
        const bool from_ref = raw_base_t.kind == Type::Ref;
        const Type base_t = from_ref ? ctx_.module.refs.at(raw_base_t.shape).element : raw_base_t;
        const Type dst_t = slot_type(ins.dst);
        if (dst_t.kind != Type::Ref || dst_t.shape >= ctx_.module.refs.size())
            invalid("RefField destination must be Ref");
        const StructShape& sh = structure_of(ctx_.module, base_t);
        if (ctx_.module.refs[dst_t.shape].element != sh.fields.at(ins.target))
            invalid("RefField element type mismatch");
        std::string cell;
        if (ctx_.unboxed.is_unboxed_struct(base_t)) {
            const auto& st = ctx_.unboxed.structs[base_t.shape];
            const std::string struct_ptr = from_ref ? load(base) : unboxed_ptr(base);
            cell = temp();
            line(cell + " = getelementptr inbounds " + st.llvm_type + ", ptr " + struct_ptr +
                 ", i32 0, i32 " + std::to_string(ins.target));
        } else {
            std::string obj_handle;
            if (from_ref) {
                const std::string ref_ptr = load(base);
                obj_handle = temp();
                line(obj_handle + " = load ptr, ptr " + ref_ptr);
            } else {
                obj_handle = load(base);
            }
            cell = owned_cell(obj_handle, std::to_string(ins.target));
        }
        store(ins.dst, dst_t, cell);
    }

    void ref_index(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported reference operation");
        if (ins.args.size() != 2) invalid("RefIndex takes two operands");
        const Index base = arg(ins, 0);
        const Index idx_slot = arg(ins, 1);
        if (slot_type(idx_slot) != Type::I32) invalid("RefIndex index must be i32");
        const Type raw_t = slot_type(base);
        const bool from_ref = raw_t.kind == Type::Ref;
        const Type seq_t = from_ref ? ctx_.module.refs.at(raw_t.shape).element : raw_t;
        const Type dst_t = slot_type(ins.dst);
        if (dst_t.kind != Type::Ref || dst_t.shape >= ctx_.module.refs.size())
            invalid("RefIndex destination must be Ref");
        const Type elem = ctx_.module.refs[dst_t.shape].element;
        const std::string pos = load(idx_slot);
        std::string cell;
        if (seq_t.kind == Type::Slice) {
            if (seq_t.shape >= ctx_.module.slices.size() || ctx_.module.slices[seq_t.shape].element != elem)
                invalid("RefIndex slice element mismatch");
            std::string sv;
            if (from_ref) {
                const std::string ptr_addr = load(base);
                sv = temp();
                line(sv + " = load { ptr, i32, i32 }, ptr " + ptr_addr);
            } else {
                sv = load(base);
            }
            const std::string data = temp();
            const std::string len = temp();
            const std::string stride = temp();
            line(data + " = extractvalue { ptr, i32, i32 } " + sv + ", 0");
            line(len + " = extractvalue { ptr, i32, i32 } " + sv + ", 1");
            line(stride + " = extractvalue { ptr, i32, i32 } " + sv + ", 2");
            const std::string in_bounds = temp();
            line(in_bounds + " = icmp ult i32 " + pos + ", " + len);
            check(in_bounds, ins.pos, "panic.index", "slice index out of bounds");
            const std::string pos64 = temp();
            const std::string stride64 = temp();
            const std::string off = temp();
            cell = temp();
            line(pos64 + " = zext i32 " + pos + " to i64");
            line(stride64 + " = zext i32 " + stride + " to i64");
            line(off + " = mul i64 " + pos64 + ", " + stride64);
            line(cell + " = getelementptr i8, ptr " + data + ", i64 " + off);
        } else if (seq_t.kind == Type::Struct) {
            const auto& sh = structure_of(ctx_.module, seq_t);
            if (!sh.vector_element || *sh.vector_element != elem)
                invalid("RefIndex vector element mismatch");
            std::string handle;
            if (from_ref) {
                const std::string ptr_addr = load(base);
                handle = temp();
                line(handle + " = load ptr, ptr " + ptr_addr);
            } else {
                handle = load(base);
            }
            const std::string length = vector_length(handle);
            const std::string in_bounds = temp();
            line(in_bounds + " = icmp ult i32 " + pos + ", " + length);
            check(in_bounds, ins.pos, "panic.index", vector_index_error);
            cell = owned_cell(handle, pos);
        } else {
            const ArrayShape& ash = shape_of(ctx_.module, seq_t);
            if (ash.element != elem) invalid("RefIndex array element mismatch");
            const std::string in_bounds = temp();
            line(in_bounds + " = icmp ult i32 " + pos + ", " + std::to_string(ash.length));
            check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
            if (ctx_.unboxed.is_unboxed_array(seq_t)) {
                const std::string& arr_ty = ctx_.unboxed.arrays[seq_t.shape].llvm_type;
                const std::string arr_ptr = from_ref ? load(base) : unboxed_ptr(base);
                cell = temp();
                line(cell + " = getelementptr inbounds " + arr_ty + ", ptr " + arr_ptr + ", i32 0, i32 " + pos);
            } else if (owns_type(seq_t)) {
                std::string handle;
                if (from_ref) {
                    const std::string ptr_addr = load(base);
                    handle = temp();
                    line(handle + " = load ptr, ptr " + ptr_addr);
                } else {
                    handle = load(base);
                }
                cell = owned_cell(handle, pos);
            } else {
                std::string handle;
                if (from_ref) {
                    const std::string ref_slot_addr = load(base);
                    handle = temp();
                    line(handle + " = load ptr, ptr " + ref_slot_addr);
                    if ((ins.integer & 1) != 0) {
                        forbid_class_c_alloc(ins.pos, "array copy-on-write allocation");
                        ctx_.runtime.array_for_write = true;
                        ctx_.runtime.array_release = true;
                        const std::string writable = temp();
                        line(writable + " = call ptr @salus_array_for_write(ptr " + handle + ", i32 " +
                             std::to_string(ash.length) + ", i32 1)");
                        line("store ptr " + writable + ", ptr " + ref_slot_addr);
                        line("call void @salus_array_release(ptr " + handle + ")");
                        handle = writable;
                    }
                } else {
                    handle = load(base);
                    if ((ins.integer & 1) != 0) {
                        forbid_class_c_alloc(ins.pos, "array copy-on-write allocation");
                        ctx_.runtime.array_for_write = true;
                        const std::string writable = temp();
                        line(writable + " = call ptr @salus_array_for_write(ptr " + handle + ", i32 " +
                             std::to_string(ash.length) + ", i32 1)");
                        assign(base, seq_t, writable, true);
                        handle = load(base);
                    }
                }
                cell = array_at(handle, pos);
            }
        }
        store(ins.dst, dst_t, cell);
    }

    void ref_read(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported reference operation");
        if (ins.args.size() != 1) invalid("RefRead takes one operand");
        const Index src = arg(ins, 0);
        const Type src_t = slot_type(src);
        if (src_t.kind == Type::Struct) {
            if (slot_type(ins.dst) != src_t) invalid("RefRead struct type mismatch");
            if (ctx_.unboxed.is_unboxed(src_t)) {
                emit_unboxed_copy(slot_name(ins.dst), unboxed_ptr(src), src_t);
                return;
            }
            ctx_.runtime.owned_clone_copy = true;
            const std::string cloned = throwing_call("ptr", "@salus_owned_clone_copy", "ptr " + load(src));
            place_owned(ins.dst, src_t, cloned);
            return;
        }
        if (src_t.kind != Type::Ref || src_t.shape >= ctx_.module.refs.size())
            invalid("RefRead requires Ref operand");
        const Type elem = ctx_.module.refs[src_t.shape].element;
        if (slot_type(ins.dst) != elem) invalid("RefRead destination type mismatch");
        const std::string addr = load(src);
        if (is_unboxed_borrowed_slot(ins.dst)) {
            store_borrowed_ptr(ins.dst, addr);
            return;
        }
        if (ctx_.unboxed.is_unboxed(elem)) {
            emit_unboxed_copy(slot_name(ins.dst), addr, elem);
            return;
        }
        const std::string val = temp();
        line(val + " = load " + val_llvm_type(elem) + ", ptr " + addr);
        if (owns_type(elem) && owner_slot_[ins.dst]) {
            ctx_.runtime.owned_clone_copy = true;
            const std::string cloned = throwing_call("ptr", "@salus_owned_clone_copy", "ptr " + val);
            place_owned(ins.dst, elem, cloned);
            return;
        }
        assign(ins.dst, elem, val, false);
    }

    void ref_write(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported reference operation");
        if (ins.args.size() != 2) invalid("RefWrite takes two operands");
        const Index target = arg(ins, 0);
        const Index val_slot = arg(ins, 1);
        const Type target_t = slot_type(target);
        if (target_t.kind == Type::Struct) {
            if (slot_type(val_slot) != target_t) invalid("RefWrite struct type mismatch");
            if (ctx_.unboxed.is_unboxed(target_t)) {
                const std::string cell = unboxed_ptr(target);
                if (ctx_.unboxed.type_needs_drop(target_t)) {
                    const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
                    emit_unboxed_copy(old_ptr, cell, target_t);
                    hit("mir.bind", ins.pos);
                    const std::string sp = unboxed_ptr(val_slot);
                    emit_unboxed_copy(cell, sp, target_t);
                    emit_clear_unboxed_at(sp, target_t);
                    emit_drop_unboxed_at(old_ptr, target_t, false);
                    return;
                }
                hit("mir.bind", ins.pos);
                emit_unboxed_copy(cell, unboxed_ptr(val_slot), target_t);
                return;
            }
            const std::string dst_obj = load(target);
            const std::string src_obj = load(val_slot);
            hit("mir.bind", ins.pos);
            clear(val_slot);
            ctx_.runtime.owned_assign = true;
            throwing_call("void", "@salus_owned_assign", "ptr " + dst_obj + ", ptr " + src_obj + ", i32 %depth");
            return;
        }
        if (target_t.kind != Type::Ref || target_t.shape >= ctx_.module.refs.size())
            invalid("RefWrite requires Ref operand");
        const Type elem = ctx_.module.refs[target_t.shape].element;
        if (!types_match(slot_type(val_slot), elem)) invalid("RefWrite value type mismatch");
        const std::string addr = load(target);
        if (ctx_.unboxed.is_unboxed(elem)) {
            if (ctx_.unboxed.type_needs_drop(elem)) {
                const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
                emit_unboxed_copy(old_ptr, addr, elem);
                hit("mir.bind", ins.pos);
                const std::string vp = unboxed_ptr(val_slot);
                emit_unboxed_copy(addr, vp, elem);
                emit_clear_unboxed_at(vp, elem);
                emit_drop_unboxed_at(old_ptr, elem, false);
                return;
            }
            hit("mir.bind", ins.pos);
            emit_unboxed_copy(addr, unboxed_ptr(val_slot), elem);
            return;
        }
        const bool boxed_owned = owns_type(elem);
        std::string old;
        if (boxed_owned || is_counted(elem)) {
            old = temp();
            line(old + " = load ptr, ptr " + addr);
        }
        const std::string next = load_value(val_slot);
        if (is_counted(elem)) retain(next, elem);
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + addr);
        if (boxed_owned) {
            clear(val_slot);
            drop_owned(old);
        } else if (is_counted(elem)) {
            release(old, elem);
        }
    }

    void raw_ptr_from_ref(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported raw pointer operation");
        if (ins.args.size() != 1) invalid("RawPtrFromRef takes one operand");
        const Index src = arg(ins, 0);
        const Type src_t = slot_type(src);
        std::string ptr_val;
        if (src_t.kind == Type::Struct) {
            ptr_val = ctx_.unboxed.is_unboxed(src_t) ? unboxed_ptr(src) : load(src);
        } else if (src_t.kind == Type::Ref) {
            ptr_val = load(src);
        } else {
            invalid("RawPtrFromRef requires Ref or Struct operand");
        }
        store(ins.dst, Type::RawPtr, ptr_val);
    }

    void raw_ptr_read(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported raw pointer operation");
        if (ins.args.size() != 1) invalid("RawPtrRead takes one operand");
        const std::string addr = load(arg(ins, 0));
        const std::string nonnull = temp();
        line(nonnull + " = icmp ne ptr " + addr + ", null");
        check(nonnull, ins.pos, "panic.null", "null pointer dereference");
        if (ins.dst == none) return;
        const Type elem = slot_type(ins.dst);
        if (ctx_.unboxed.is_unboxed(elem)) {
            emit_unboxed_copy(slot_name(ins.dst), addr, elem);
            return;
        }
        if (elem.kind == Type::Struct) invalid("RawPtrRead on boxed struct");
        const std::string val = temp();
        line(val + " = load " + val_llvm_type(elem) + ", ptr " + addr);
        assign(ins.dst, elem, val, false);
    }

    void raw_ptr_write(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported raw pointer operation");
        if (ins.args.size() != 2) invalid("RawPtrWrite takes two operands");
        const Index target = arg(ins, 0);
        const Index val_slot = arg(ins, 1);
        const Type elem = slot_type(val_slot);
        const std::string addr = load(target);
        const std::string nonnull = temp();
        line(nonnull + " = icmp ne ptr " + addr + ", null");
        check(nonnull, ins.pos, "panic.null", "null pointer dereference");
        if (ctx_.unboxed.is_unboxed(elem)) {
            hit("mir.bind", ins.pos);
            emit_unboxed_copy(addr, unboxed_ptr(val_slot), elem);
            return;
        }
        if (elem.kind == Type::Struct) invalid("RawPtrWrite on boxed struct");
        const std::string next = load_value(val_slot);
        const bool counted = is_counted(elem);
        std::string old;
        if (counted) {
            old = temp();
            line(old + " = load ptr, ptr " + addr);
            retain(next, elem);
        }
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + addr);
        if (counted) release(old, elem);
    }

    void slice_from_raw_parts(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported raw pointer operation");
        if (ins.args.size() != 2) invalid("SliceFromRawParts takes two operands");
        const Type dst_t = slot_type(ins.dst);
        if (dst_t.kind != Type::Slice || dst_t.shape >= ctx_.module.slices.size())
            invalid("SliceFromRawParts destination must be Slice");
        const Type elem = ctx_.module.slices[dst_t.shape].element;
        const std::string addr = load(arg(ins, 0));
        const std::string len64 = load(arg(ins, 1));
        const std::string nonnull = temp();
        line(nonnull + " = icmp ne ptr " + addr + ", null");
        check(nonnull, ins.pos, "panic.null", "null pointer passed to slice::from_raw_parts");
        const std::string fits = temp();
        line(fits + " = icmp ule i64 " + len64 + ", 2147483647");
        check(fits, ins.pos, "panic.index", "slice::from_raw_parts length exceeds i32 range");
        if (ins.dst == none) return;
        const std::string len32 = temp();
        line(len32 + " = trunc i64 " + len64 + " to i32");
        const std::string sp = temp();
        const std::string stride64 = temp();
        const std::string stride = temp();
        line(sp + " = getelementptr " + val_llvm_type(elem) + ", ptr null, i32 1");
        line(stride64 + " = ptrtoint ptr " + sp + " to i64");
        line(stride + " = trunc i64 " + stride64 + " to i32");
        const std::string is_empty = temp();
        const std::string data = temp();
        line(is_empty + " = icmp eq i32 " + len32 + ", 0");
        line(data + " = select i1 " + is_empty + ", ptr null, ptr " + addr);
        const std::string s0 = temp();
        const std::string s1 = temp();
        const std::string packed = temp();
        line(s0 + " = insertvalue { ptr, i32, i32 } poison, ptr " + data + ", 0");
        line(s1 + " = insertvalue { ptr, i32, i32 } " + s0 + ", i32 " + len32 + ", 1");
        line(packed + " = insertvalue { ptr, i32, i32 } " + s1 + ", i32 " + stride + ", 2");
        store(ins.dst, dst_t, packed);
    }

    void fn_ref(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported function pointer operation");
        if (ins.target >= ctx_.module.functions.size()) invalid("FnRef target out of range");
        const Type dst_t = slot_type(ins.dst);
        if (dst_t.kind != Type::FnPtr) invalid("FnRef destination must be FnPtr");
        store(ins.dst, dst_t, function_symbol(ins.target));
    }

    void call_indirect(const Instruction& ins) {
        if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported function pointer operation");
        if (ins.args.empty()) invalid("CallIndirect requires callee operand");
        const Index fp_slot = arg(ins, 0);
        const Type fp_ty = slot_type(fp_slot);
        if (fp_ty.kind != Type::FnPtr || fp_ty.shape >= ctx_.module.fn_ptrs.size())
            invalid("CallIndirect callee must be FnPtr");
        const FnPtrShape& shape = ctx_.module.fn_ptrs[fp_ty.shape];
        if (ins.args.size() != 1 + shape.params.size()) invalid("CallIndirect argument count mismatch");
        const auto is_shape_borrowed_param = [&](std::size_t k) {
            const Type pt = shape.params[k];
            const bool borrowed = k < shape.param_borrowed.size() && shape.param_borrowed[k];
            return owns_type(pt) && ctx_.unboxed.is_unboxed(pt) && borrowed;
        };
        const auto is_shape_indirect_param = [&](std::size_t k) {
            const Type pt = shape.params[k];
            return !is_shape_borrowed_param(k) && is_unboxed_indirect(pt);
        };
        const auto shape_param_ll_type = [&](std::size_t k) {
            if (is_shape_borrowed_param(k) || is_shape_indirect_param(k)) return std::string("ptr");
            return val_llvm_type(shape.params[k]);
        };
        const bool indirect_ret =
            shape.result != Type::Unit && !shape.result_borrowed && is_unboxed_indirect(shape.result);
        const std::string res_ll_ty = indirect_ret ? std::string("void")
            : (shape.result != Type::Unit && owns_type(shape.result) && ctx_.unboxed.is_unboxed(shape.result) &&
               shape.result_borrowed)
                ? std::string("ptr")
                : val_llvm_type(shape.result);
        const std::string callee_ptr = load(fp_slot);
        std::vector<std::string> values;
        values.reserve(shape.params.size());
        for (std::size_t k = 0; k < shape.params.size(); ++k) {
            const Index src = arg(ins, 1 + k);
            const Type pt = shape.params[k];
            if (!types_match(slot_type(src), pt)) invalid("CallIndirect argument type mismatch");
            const bool borrowed = k < shape.param_borrowed.size() && shape.param_borrowed[k];
            if (ctx_.unboxed.is_unboxed(pt)) {
                if (is_shape_borrowed_param(k)) {
                    values.push_back(unboxed_ptr(src));
                } else if (is_shape_indirect_param(k)) {
                    if (!borrowed && ctx_.unboxed.type_needs_drop(pt)) {
                        values.emplace_back();
                    } else {
                        values.push_back(unboxed_ptr(src));
                    }
                } else {
                    values.push_back(load_unboxed_val(src));
                }
            } else {
                values.push_back(load(src));
            }
        }
        hit("mir.call", ins.pos);
        if (ctx_.owning) {
            ctx_.runtime.check_call = true;
            throwing_call("void", "@salus_check_call",
                          "i32 %depth, ptr " + ctx_.pool.c_string("<fn>") + ", ptr " +
                              ctx_.pool.c_string(ctx_.source_of(ins.pos)) + ", " + position_args(ins.pos));
            for (std::size_t k = 0; k < shape.params.size(); ++k) {
                const Type pt = shape.params[k];
                const bool borrowed = k < shape.param_borrowed.size() && shape.param_borrowed[k];
                if (borrowed) continue;
                if (ctx_.unboxed.is_unboxed(pt)) {
                    if (ctx_.unboxed.type_needs_drop(pt)) {
                        const std::string sp = unboxed_ptr(arg(ins, 1 + k));
                        if (is_shape_indirect_param(k)) {
                            const std::string arg_ptr =
                                "%unbox.arg." + std::to_string(current_pc_) + "." + std::to_string(k);
                            emit_unboxed_copy(arg_ptr, sp, pt);
                            values[k] = arg_ptr;
                        }
                        emit_clear_unboxed_at(sp, pt);
                    }
                } else if (owns_type(pt)) {
                    clear(arg(ins, 1 + k));
                }
            }
        } else {
            ctx_.runtime.check_call_fail = true;
            line("call void @salus_check_call_fail(i32 %depth, ptr " + ctx_.pool.c_string("<fn>") + ", ptr " +
                 ctx_.pool.c_string(ctx_.source_of(ins.pos)) + ", " + position_args(ins.pos) + ")");
        }
        const std::string depth = temp();
        line(depth + " = add nuw nsw i32 %depth, 1");
        if (shape.result == Type::Unit && ins.dst != none) invalid("unit CallIndirect with destination slot");
        std::string list = "i32 " + depth;
        std::string indirect_sret_ptr;
        if (indirect_ret) {
            indirect_sret_ptr =
                ins.dst != none ? slot_name(ins.dst) : ("%unbox.discard." + std::to_string(current_pc_));
            list += ", ptr " + indirect_sret_ptr;
        }
        for (std::size_t k = 0; k < values.size(); ++k)
            list += ", " + shape_param_ll_type(k) + ' ' + values[k];
        if (!indirect_sret_ptr.empty()) {
            throwing_call("void", callee_ptr, list);
            if (ins.dst == none && ctx_.unboxed.type_needs_drop(shape.result)) {
                emit_drop_unboxed_at(indirect_sret_ptr, shape.result, false);
            }
            return;
        }
        const std::string result = throwing_call(res_ll_ty, callee_ptr, list);
        if (shape.result == Type::Unit) return;
        if (ctx_.unboxed.is_unboxed(shape.result)) {
            if (ins.dst == none) {
                if (!shape.result_borrowed && ctx_.unboxed.type_needs_drop(shape.result)) {
                    const std::string dptr = "%unbox.discard." + std::to_string(current_pc_);
                    line("store " + res_ll_ty + ' ' + result + ", ptr " + dptr);
                    emit_drop_unboxed_at(dptr, shape.result, false);
                }
                return;
            }
            if (is_unboxed_borrowed_slot(ins.dst)) {
                store_borrowed_ptr(ins.dst, result);
            } else if (shape.result_borrowed) {
                emit_unboxed_copy(slot_name(ins.dst), result, shape.result);
            } else {
                store_unboxed_owned(ins.dst, shape.result, result);
            }
            return;
        }
        if (owns_type(shape.result)) {
            if (shape.result_borrowed) {
                if (ins.dst != none) store(ins.dst, shape.result, result);
            } else {
                place_owned(ins.dst, shape.result, result);
            }
        } else {
            assign(ins.dst, shape.result, result, true);
        }
    }

    void call(const Instruction& ins) {
        if (ins.target >= ctx_.module.functions.size()) {
            invalid("call target out of range");
        }
        const Function& callee = ctx_.module.functions[ins.target];
        if (ins.args.size() != callee.parameters || callee.parameters > callee.slots.size()) {
            invalid("call argument count mismatch");
        }
        const bool repl_dispatch = ctx_.repl && !ins.local_closure_call;
        std::vector<std::string> values;
        for (std::size_t k = 0; k < ins.args.size(); ++k) {
            const Index src = arg(ins, k);
            if (!types_match(slot_type(src), callee.slots[k])) {
                invalid("call argument type mismatch");
            }
            if (ctx_.unboxed.is_unboxed(callee.slots[k])) {
                if (is_unboxed_param_borrowed(callee, k)) {
                    values.push_back(unboxed_ptr(src));
                } else if (is_unboxed_indirect_param(callee, k)) {
                    if (!repl_dispatch && has_owner_param(callee, k) &&
                        ctx_.unboxed.type_needs_drop(callee.slots[k])) {
                        values.emplace_back(); // Copy and clear after recursion check succeeds.
                    } else {
                        values.push_back(unboxed_ptr(src));
                    }
                } else {
                    values.push_back(load_unboxed_val(src));
                }
            } else {
                values.push_back(load(src));
            }
        }
        hit("mir.call", ins.pos);
        if (ctx_.owning) {
            ctx_.runtime.check_call = true;
            throwing_call("void", "@salus_check_call",
                          "i32 %depth, ptr " + ctx_.pool.c_string(callee.name) + ", ptr " +
                              ctx_.pool.c_string(ctx_.source_of(ins.pos)) + ", " + position_args(ins.pos));
            // 직접 호출은 피호출자가 소유하는 인수만 옮긴다. REPL 디스패치는 실제 진입을 확인한 뒤 옮긴다.
            if (!repl_dispatch) {
                for (std::size_t k = 0; k < ins.args.size(); ++k) {
                    const Type pt = callee.slots[k];
                    if (ctx_.unboxed.is_unboxed(pt)) {
                        if (has_owner_param(callee, k) && ctx_.unboxed.type_needs_drop(pt)) {
                            const std::string sp = unboxed_ptr(ins.args[k]);
                            if (is_unboxed_indirect_param(callee, k)) {
                                const std::string arg_ptr =
                                    "%unbox.arg." + std::to_string(current_pc_) + "." + std::to_string(k);
                                emit_unboxed_copy(arg_ptr, sp, pt);
                                values[k] = arg_ptr;
                            }
                            emit_clear_unboxed_at(sp, pt);
                        }
                    } else if (owns_type(pt) && has_owner_param(callee, k)) {
                        clear(ins.args[k]);
                    }
                }
            }
        } else {
            ctx_.runtime.check_call_fail = true;
            line("call void @salus_check_call_fail(i32 %depth, ptr " + ctx_.pool.c_string(callee.name) + ", ptr " +
                 ctx_.pool.c_string(ctx_.source_of(ins.pos)) + ", " + position_args(ins.pos) + ")");
        }
        const std::string depth = temp();
        line(depth + " = add nuw nsw i32 %depth, 1");
        if (callee.result == Type::Unit && ins.dst != none) {
            invalid("unit call with destination slot");
        }
        if (repl_dispatch) {
            repl_call(ins, callee, values, depth);
            return;
        }
        if (coroutine_ && ins.target < ctx_.suspendable.size() && ctx_.suspendable[ins.target]) {
            const Index sid = suspend_id_.at(current_pc_);
            if (sid == 0) invalid("missing call suspend id");
            std::string ctor_args = "i32 " + depth;
            for (std::size_t k = 0; k < values.size(); ++k)
                ctor_args += ", " + param_llvm_type(callee, k) + ' ' + values[k];
            const std::string cf = temp();
            line(cf + " = call ptr " + coro_new_symbol(ins.target) + '(' + ctor_args + ')');
            line("store ptr " + cf + ", ptr %child_ptr");
            line("store ptr @salus_coro_free, ptr %child_free_ptr");
            const std::string poll_lbl = "call.poll." + std::to_string(sid);
            const std::string pend_lbl = "call.pend." + std::to_string(sid);
            const std::string done_lbl = "call.done." + std::to_string(sid);
            line("br label %" + poll_lbl);
            start_block(poll_lbl);
            const std::string cur = temp();
            line(cur + " = load ptr, ptr %child_ptr");
            const std::string st = throwing_call("i32", coro_poll_symbol(ins.target), "ptr " + cur + ", ptr %cx");
            const std::string is_pend = temp();
            line(is_pend + " = icmp ne i32 " + st + ", 0");
            line("br i1 " + is_pend + ", label %" + pend_lbl + ", label %" + done_lbl);
            start_block(pend_lbl);
            line("store i32 " + std::to_string(sid) + ", ptr %state_ptr");
            line("ret i32 1");
            start_block("resume." + std::to_string(sid));
            line("br label %" + poll_lbl);
            start_block(done_lbl);
            std::string result;
            std::string discard_drop_ptr;
            if (callee.result != Type::Unit) {
                const std::string res_ptr = temp();
                line(res_ptr + " = getelementptr inbounds " + coro_frame_type(ins.target) + ", ptr " + cur +
                     ", i32 0, i32 5");
                if (ctx_.unboxed.is_unboxed(callee.result)) {
                    if (callee.result_borrowed) {
                        result = temp();
                        line(result + " = load ptr, ptr " + res_ptr);
                        if (ins.dst != none && is_unboxed_borrowed_slot(ins.dst)) {
                            store_borrowed_ptr(ins.dst, result);
                        } else if (ins.dst != none) {
                            emit_unboxed_copy(slot_name(ins.dst), result, callee.result);
                        }
                    } else if (ins.dst != none) {
                        emit_unboxed_copy(slot_name(ins.dst), res_ptr, callee.result);
                    } else if (ctx_.unboxed.type_needs_drop(callee.result)) {
                        discard_drop_ptr = "%unbox.discard." + std::to_string(current_pc_);
                        emit_unboxed_copy(discard_drop_ptr, res_ptr, callee.result);
                    }
                } else {
                    result = temp();
                    line(result + " = load " + coro_result_storage_type(callee) + ", ptr " + res_ptr);
                }
            }
            line("store ptr null, ptr %child_ptr");
            line("store ptr null, ptr %child_free_ptr");
            line("call void @salus_coro_free(ptr " + cur + ")");
            if (!discard_drop_ptr.empty()) {
                emit_drop_unboxed_at(discard_drop_ptr, callee.result, false);
            }
            if (callee.result == Type::Unit || ctx_.unboxed.is_unboxed(callee.result)) return;
            if (owns_type(callee.result)) {
                if (callee.result_borrowed) {
                    if (ins.dst != none) store(ins.dst, callee.result, result);
                } else {
                    place_owned(ins.dst, callee.result, result);
                }
            } else assign(ins.dst, callee.result, result, true);
            return;
        }
        std::string list = "i32 " + depth;
        std::string indirect_sret_ptr;
        if (is_unboxed_indirect_ret(callee)) {
            indirect_sret_ptr =
                ins.dst != none ? slot_name(ins.dst) : ("%unbox.discard." + std::to_string(current_pc_));
            list += ", ptr " + indirect_sret_ptr;
        }
        for (std::size_t k = 0; k < values.size(); ++k)
            list += ", " + param_llvm_type(callee, k) + ' ' + values[k];
        if (!indirect_sret_ptr.empty()) {
            throwing_call("void", function_symbol(ins.target), list);
            if (ins.dst == none && ctx_.unboxed.type_needs_drop(callee.result)) {
                emit_drop_unboxed_at(indirect_sret_ptr, callee.result, false);
            }
            return;
        }
        const std::string res_ty = ret_llvm_type(callee);
        const std::string result = throwing_call(res_ty, function_symbol(ins.target), list);
        if (callee.result == Type::Unit) return;
        if (ctx_.unboxed.is_unboxed(callee.result)) {
            if (ins.dst == none) {
                if (!callee.result_borrowed && ctx_.unboxed.type_needs_drop(callee.result)) {
                    const std::string dptr = "%unbox.discard." + std::to_string(current_pc_);
                    line("store " + res_ty + ' ' + result + ", ptr " + dptr);
                    emit_drop_unboxed_at(dptr, callee.result, false);
                }
                return;
            }
            if (is_unboxed_borrowed_slot(ins.dst)) {
                store_borrowed_ptr(ins.dst, result);
            } else if (callee.result_borrowed) {
                emit_unboxed_copy(slot_name(ins.dst), result, callee.result);
            } else {
                store_unboxed_owned(ins.dst, callee.result, result);
            }
            return;
        }
        if (owns_type(callee.result)) {
            if (callee.result_borrowed) {
                if (ins.dst != none) store(ins.dst, callee.result, result);
            } else {
                place_owned(ins.dst, callee.result, result);
            }
        } else assign(ins.dst, callee.result, result, true);
    }

    void repl_call(const Instruction& ins, const Function& callee, const std::vector<std::string>& values,
                   const std::string& depth) {
        for (std::size_t k = 0; k < values.size(); ++k) {
            const Type type = callee.slots[k];
            std::string value = values[k];
            if (repl_widen_bit(type)) {
                value = temp();
                line(value + " = zext i1 " + values[k] + " to i32");
            }
            const bool owned = owns_type(type);
            if (owned) value = slot_name(ins.args[k]);
            const std::string slot = temp();
            line(slot + " = getelementptr %salus.repl.value, ptr %repl.args, i64 " + std::to_string(k) +
                 ", i32 " + std::to_string(owned ? repl_owner_field : repl_value_field(ctx_.module, type)));
            line("store " + repl_value_type(type) + ' ' + value + ", ptr " + slot);
        }
        const std::string dispatch = temp(), context = temp();
        line(dispatch + " = load ptr, ptr @salus_repl_dispatch");
        line(context + " = load ptr, ptr @salus_repl_context");
        throwing_call("void", dispatch, "ptr " + context + ", i32 " + std::to_string(callee.pos.file) +
            ", ptr " + ctx_.pool.c_string(callee.name) + ", i32 " + (ins.direct_repl_call ? "0" : depth) +
            ", i32 " + (ins.predicate_call ? "1" : "0") + ", ptr " +
            (values.empty() ? "null" : "%repl.args") + ", i64 " + std::to_string(values.size()) + ", ptr %repl.result");
        if (callee.result == Type::Unit) return;
        const std::string field = temp(), result = temp();
        line(field + " = getelementptr %salus.repl.value, ptr %repl.result, i64 0, i32 " +
             std::to_string(repl_value_field(ctx_.module, callee.result)));
        line(result + " = load " + repl_value_type(callee.result) + ", ptr " + field);
        if (owns_type(callee.result)) {
            place_owned(ins.dst, callee.result, result);
        } else if (repl_widen_bit(callee.result)) {
            const std::string decoded = temp();
            line(decoded + " = trunc i32 " + result + " to i1");
            assign(ins.dst, callee.result, decoded, true);
        } else assign(ins.dst, callee.result, result, true);
    }

    void print_call(const char* symbol, const std::string& args) {
        if (ctx_.repl) throwing_call("void", symbol, args);
        else line("call void " + std::string(symbol) + '(' + args + ')');
    }

    void print(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type type = slot_type(src);
        if (!ins.text.empty() && type != Type::F64 && type != Type::F32 && type != Type::I32 && type != Type::I64) {
            invalid("unit suffix on a non-quantity print");
        }
        switch (type.kind) {
        case Type::I64: {
            const std::string value = load(src);
            if (ins.text.empty()) {
                ctx_.runtime.write_i64 = true;
                print_call("@salus_write_i64", "i64 " + value);
            } else {
                ctx_.runtime.write_i64_quantity = true;
                const std::string unit = ctx_.pool.bytes(ins.text);
                print_call("@salus_write_i64_quantity", "i64 " + value + ", ptr " + unit + ", i64 " +
                           std::to_string(ins.text.size()));
            }
            return;
        }
        case Type::U32:
            ctx_.runtime.write_u32 = true;
            print_call("@salus_write_u32", "i32 " + load(src));
            return;
        case Type::U64: case Type::USize:
            ctx_.runtime.write_u64 = true;
            print_call("@salus_write_u64", "i64 " + load(src));
            return;
        case Type::Char:
            ctx_.runtime.write_char = true;
            print_call("@salus_write_char", "i32 " + load(src));
            return;
        case Type::I8: case Type::I16: {
            const std::string ext = temp();
            line(ext + " = sext " + llvm_type(type) + " " + load(src) + " to i32");
            ctx_.runtime.write_i32 = true;
            print_call("@salus_write_i32", "i32 " + ext);
            return;
        }
        case Type::I32: case Type::U8: case Type::U16: {
            const std::string value = type == Type::I32 ? load(src) : extend_unsigned(src, Type::I32);
            if (ins.text.empty()) {
                ctx_.runtime.write_i32 = true;
                print_call("@salus_write_i32", "i32 " + value);
            } else {
                ctx_.runtime.write_i32_quantity = true;
                const std::string unit = ctx_.pool.bytes(ins.text);
                print_call("@salus_write_i32_quantity", "i32 " + value + ", ptr " + unit + ", i64 " +
                           std::to_string(ins.text.size()));
            }
            return;
        }
        case Type::Range:
            ctx_.runtime.write_range = true;
            line("call void @salus_write_range(ptr " + slot_name(src) + ")");
            return;
        case Type::F32: {
            ctx_.runtime.write_f32 = true;
            const std::string unit = ins.text.empty() ? "null" : ctx_.pool.bytes(ins.text);
            print_call("@salus_write_f32", "float " + load(src) + ", ptr " + unit + ", i64 " +
                       std::to_string(ins.text.size()));
            return;
        }
        case Type::F64: {
            const std::string value = load(src);
            if (ins.text.empty()) {
                ctx_.runtime.write_f64 = true;
                print_call("@salus_write_f64", "double " + value);
            } else {
                ctx_.runtime.write_quantity = true;
                const std::string unit = ctx_.pool.bytes(ins.text);
                print_call("@salus_write_quantity", "double " + value + ", ptr " + unit + ", i64 " +
                           std::to_string(ins.text.size()));
            }
            return;
        }
        case Type::Bool: {
            const std::string value = load(src);
            ctx_.runtime.write_bool = true;
            const std::string wide = temp();
            line(wide + " = zext i1 " + value + " to i32");
            print_call("@salus_write_bool", "i32 " + wide);
            return;
        }
        case Type::Text: {
            const std::string value = load(src);
            ctx_.runtime.write_text = true;
            const auto [data, size] = text_parts(value);
            print_call("@salus_write_text", "ptr " + data + ", i64 " + size);
            return;
        }
        case Type::Phi:
        case Type::PatientId:
            invalid("print of protected value");
        case Type::Array:
            invalid("print of array value");
        case Type::Slice:
            invalid("print of slice value");
        case Type::Struct:
            invalid("print of struct value");
        case Type::CellRef:
            invalid("print of shared Cell reference");
        case Type::Ref:
            invalid("print of reference");
        case Type::FnPtr:
            invalid("print of function pointer");
        case Type::RawPtr:
            invalid("print of raw pointer");
        case Type::Channel:
        case Type::TaskScope:
        case Type::Atomic:
            invalid("print of task handle");
        case Type::PointLps:
        case Type::PointRas:
        case Type::PointSpace: {
            const std::string value = load(src);
            const auto [x, y, z] = point_parts(value);
            const std::string label(ctx_.module.spatial_label(type));
            ctx_.runtime.write_point = true;
            print_call("@salus_write_point", "double " + x + ", double " + y + ", double " + z + ", ptr " +
                       ctx_.pool.bytes(label) + ", i64 " + std::to_string(label.size()));
            return;
        }
        case Type::AffineLpsRas:
        case Type::AffineRasLps: {
            const std::string label = spatial_label(type);
            ctx_.runtime.write_text = true;
            print_call("@salus_write_text", "ptr " + ctx_.pool.bytes(label) + ", i64 " + std::to_string(label.size()));
            return;
        }
        case Type::Unit:
            break;
        }
        invalid("print of unit value");
    }

    // 검사를 마친 f-문자열의 각 피연산자는 코드를 생성하기 전에 정적 표시 종류와 대조한다.
    // 새 빌더에 피연산자를 순서대로 한 번씩 덧붙인다.
    // 각 호출에 검사된 프레임 슬롯의 주소와 표시 레이블을 넘긴다.
    // 두 호출 사이에는 사용자 코드가 실행되지 않는다.
    // 빌더는 %fmt에 두므로 덧붙이는 도중 예외가 발생해도 해제된다.
    // 완성된 텍스트는 참조 하나를 소유하며, 그 참조를 목적지로 넘긴다.
    void format(const Instruction& ins) {
        using salus::native::FormatKind;
        if (ins.format_units.size() != ins.args.size()) invalid("format unit count does not match its operands");
        if (ins.dst != none && slot_type(ins.dst) != Type::Text) invalid("format result must be text");
        const std::string parked(kFormatSlot);
        forbid_class_c_alloc(ins.pos, "format string");
        ctx_.runtime.format_new = true;
        const std::string builder = throwing_call("ptr", "@salus_format_new", "");
        line("store ptr " + builder + ", ptr " + parked);
        for (std::size_t i = 0; i < ins.args.size(); ++i) {
            const Index slot = arg(ins, i);
            const Type type = slot_type(slot);
            std::string label = ins.format_units[i];
            if (!label.empty() && type != Type::F64 && type != Type::F32 && type != Type::I32 && type != Type::I64) invalid("format unit on a non-quantity operand");
            FormatKind kind;
            switch (type.kind) {
            case Type::Text: kind = FormatKind::Text; break;
            case Type::I8: kind = FormatKind::I8; break;
            case Type::I16: kind = FormatKind::I16; break;
            case Type::I32: kind = FormatKind::I32; break;
            case Type::Char: kind = FormatKind::Char; break;
            case Type::U8: kind = FormatKind::U8; break;
            case Type::U16: kind = FormatKind::U16; break;
            case Type::U32: kind = FormatKind::U32; break;
            case Type::U64: case Type::USize: kind = FormatKind::U64; break;
            case Type::I64: kind = FormatKind::I64; break;
            case Type::Range: kind = FormatKind::Range; break;
            case Type::F64: kind = FormatKind::F64; break;
            case Type::F32: kind = FormatKind::F32; break;
            case Type::Bool: kind = FormatKind::Bool; break;
            case Type::PointLps: case Type::PointRas: case Type::PointSpace:
                kind = FormatKind::Point;
                label = ctx_.module.spatial_label(type);
                break;
            case Type::AffineLpsRas: case Type::AffineRasLps:
                kind = FormatKind::Affine;
                label = spatial_label(type);
                break;
            default: invalid("format operand cannot be displayed");
            }
            const std::string bytes = label.empty() ? "null" : ctx_.pool.bytes(label);
            ctx_.runtime.format_append = true;
            throwing_call("void", "@salus_format_append",
                          "ptr " + builder + ", i32 " + std::to_string(static_cast<std::int32_t>(kind)) +
                          ", ptr " + slot_name(slot) + ", ptr " + bytes + ", i64 " + std::to_string(label.size()));
        }
        line("store ptr null, ptr " + parked); // 소유권이 빌더 슬롯을 떠난다.
        assign(ins.dst, Type::Text, builder, true);
    }

    void live_call(const Instruction& ins) {
        if (salus::live_io::allocates_memory(static_cast<salus::live_io::Op>(ins.integer))) {
            forbid_class_c_alloc(ins.pos, "runtime allocation");
        }
        std::array<std::string, 4> scalars{"0", "0", "0", "0"};
        std::array<std::string, 2> resources{"null", "null"};
        std::string text = "null";
        std::string extra = "null";
        bool has_text = false;
        for (Index i = 0; i < ins.args.size(); ++i) {
            const Index source = arg(ins, i);
            const Type type = slot_type(source);
            if (type == Type::I32) scalars.at(i) = load(source);
            else if (type == Type::Text) {
                if (!has_text) { text = load(source); has_text = true; }
                else extra = load(source);
            }
            else if (owns_type(type)) resources.at(i) = load(source);
            else invalid("binary I/O operand type mismatch");
        }
        const bool resource_result = ins.dst != none && owns_type(slot_type(ins.dst));
        const bool text_result = ins.dst != none && slot_type(ins.dst) == Type::Text;
        const bool i64_result = ins.dst != none && slot_type(ins.dst) == Type::I64;
        std::string output = "null";
        if (resource_result) {
            const std::string previous = load(ins.dst);
            clear(ins.dst);
            drop_owned(previous);
            output = slot_name(ins.dst);
        } else if (text_result) {
            const std::string previous = load(ins.dst);
            clear(ins.dst);
            release(previous, Type::Text);
            output = slot_name(ins.dst);
        } else if (i64_result) {
            output = slot_name(ins.dst);
        }
        std::string args = "i32 " + std::to_string(ins.integer);
        for (const auto& scalar : scalars) args += ", i32 " + scalar;
        for (const auto& resource : resources) args += ", ptr " + resource;
        args += ", ptr " + text + ", ptr " + extra + ", ptr " + output + ", ptr " +
                ctx_.pool.c_string(ctx_.source_of(ins.pos)) + ", " + position_args(ins.pos);
        if (coroutine_ && suspend_id_.at(current_pc_) != 0) {
            ctx_.runtime.coro_live_io = true;
            const std::string result = coro_suspend_req("i32", "@salus_coro_req_live_io", "ptr %cx, " + args);
            if (ins.dst != none && !resource_result && !text_result && !i64_result) store(ins.dst, Type::I32, result);
            return;
        }
        ctx_.runtime.live_call = true;
        const std::string result = throwing_call("i32", "@salus_live_call", args);
        if (ins.dst != none && !resource_result && !text_result && !i64_result) store(ins.dst, Type::I32, result);
    }

    // 텍스트 피연산자는 호출 동안 빌려진다. 텍스트 결과는 새 참조 하나를 가진다.
    void text_call(const Instruction& ins, const char* callee, bool& used, Type result,
                   std::initializer_list<Type> parameters) {
        if (ins.args.size() != parameters.size()) invalid("text operation arity mismatch");
        used = true;
        std::string args;
        Index index = 0;
        for (Type parameter : parameters) {
            const Index slot = arg(ins, index++);
            if (slot_type(slot) != parameter) invalid("text operand type mismatch");
            if (!args.empty()) args += ", ";
            args += llvm_type(parameter) + ' ' + load(slot);
        }
        if (result == Type::Text) {
            forbid_class_c_alloc(ins.pos, "text allocation");
            const std::string output = throwing_call("ptr", callee, args);
            if (ins.op == Op::ReadLine) {
                const std::string ok = temp();
                line(ok + " = icmp ne ptr " + output + ", null");
                check(ok, ins.pos, "", "cannot read a UTF-8 input line");
            }
            assign(ins.dst, result, output, true);
            return;
        }
        const std::string scalar = temp();
        line(scalar + " = call i32 " + callee + "(" + args + ")");
        if (result == Type::Bool) {
            const std::string flag = temp();
            line(flag + " = icmp ne i32 " + scalar + ", 0");
            store(ins.dst, result, flag);
        } else {
            store(ins.dst, result, scalar);
        }
    }

    // ---- 공간 값: 인라인 [3 x double] 점, i1 아핀 표지 ----

    using PointParts = std::array<std::string, 3>;

    PointParts point_parts(const std::string& point) {
        PointParts parts;
        for (std::size_t axis = 0; axis < parts.size(); ++axis) {
            parts[axis] = temp();
            line(parts[axis] + " = extractvalue " + std::string(kPointType) + ' ' + point + ", " + std::to_string(axis));
        }
        return parts;
    }

    std::string make_point_value(const PointParts& parts) {
        std::string point = "poison";
        for (std::size_t axis = 0; axis < parts.size(); ++axis) {
            const std::string next = temp();
            line(next + " = insertvalue " + std::string(kPointType) + ' ' + point + ", double " +
                 parts[axis] + ", " + std::to_string(axis));
            point = next;
        }
        return point;
    }

    void make_point(const Instruction& ins) {
        if (ins.args.size() != 3) invalid("point constructor takes exactly three operands");
        PointParts values;
        for (std::size_t axis = 0; axis < values.size(); ++axis) {
            const Index coordinate = arg(ins, axis);
            if (slot_type(coordinate) != Type::F64) invalid("point coordinates must be f64");
            values[axis] = load(coordinate);
        }
        if (ins.dst == none) return;
        const Type type = slot_type(ins.dst);
        if (!is_point(type)) invalid("point constructor destination must be a point");
        store(ins.dst, type, make_point_value(values));
    }

    void affine_flip(const Instruction& ins) {
        if (!ins.args.empty()) invalid("affine constructor takes no operands");
        if (ins.dst == none) return;
        const Type type = slot_type(ins.dst);
        if (!is_affine(type)) invalid("affine constructor destination must be an affine");
        store(ins.dst, type, "false");
    }

    // 변환 방향이 점의 좌표계를 결정하며, LPS/RAS가 맞지 않으면 MIR 오류로 처리한다.
    void apply_affine(const Instruction& ins) {
        if (ins.args.size() != 2) invalid("affine application takes exactly two operands");
        const Index transform = arg(ins, 0);
        const Index point = arg(ins, 1);
        const Type affine_type = slot_type(transform);
        const Type point_type = slot_type(point);
        Type from = Type::Unit;
        Type to = Type::Unit;
        if (affine_type == Type::AffineLpsRas) {
            from = Type::PointLps;
            to = Type::PointRas;
        } else if (affine_type == Type::AffineRasLps) {
            from = Type::PointRas;
            to = Type::PointLps;
        } else {
            invalid("affine application requires an affine operand");
        }
        if (point_type != from) invalid("affine application point frame mismatch");
        if (ins.dst != none && slot_type(ins.dst) != to) invalid("affine application result type mismatch");
        const std::string value = load(point);
        hit("mir.arithmetic", ins.pos);
        const auto [x, y, z] = point_parts(value);
        const std::string nx = temp();
        const std::string ny = temp();
        line(nx + " = fneg double " + x);
        line(ny + " = fneg double " + y);
        const std::string result = make_point_value({nx, ny, z});
        store(ins.dst, to, result);
    }

    void distance(const Instruction& ins) {
        if (ins.args.size() != 2) invalid("distance takes exactly two operands");
        const Index left = arg(ins, 0);
        const Index right = arg(ins, 1);
        const Type type = slot_type(left);
        if (!is_point(type)) invalid("distance requires point operands");
        if (slot_type(right) != type) invalid("distance operand frames differ");
        if (ins.dst != none && slot_type(ins.dst) != Type::F64) invalid("distance result must be f64");
        const std::string a = load(left);
        const std::string b = load(right);
        hit("mir.arithmetic", ins.pos);
        const auto from = point_parts(a);
        const auto to = point_parts(b);
        PointParts delta;
        for (std::size_t axis = 0; axis < delta.size(); ++axis) {
            delta[axis] = temp();
            line(delta[axis] + " = fsub double " + from[axis] + ", " + to[axis]);
        }
        ctx_.runtime.hypot3 = true;
        const std::string result = temp();
        line(result + " = call double @salus_hypot3(double " + delta[0] + ", double " + delta[1] +
             ", double " + delta[2] + ")");
        require_finite(result, ins.pos, "numeric overflow: the distance is not a finite f64");
        store(ins.dst, Type::F64, result);
    }

    void guard(const Instruction& ins) {
        const Index cond = arg(ins, 0);
        if (slot_type(cond) != Type::Bool) {
            invalid("guard condition must be bool");
        }
        std::string panic;
        std::string message;
        if (ins.text == "pre") {
            panic = "panic.pre";
            message = "precondition failed in `" + fn_.name + "`";
        } else if (ins.text == "post") {
            panic = "panic.post";
            message = "postcondition failed in `" + fn_.name + "`";
        } else if (ins.text == "assert") {
            panic = "panic.assert";
            message = "assertion failed";
        } else if (ins.text == "bounded") {
            panic = "panic.bounded";
            message = "bounded loop exceeded iteration limit " + std::to_string(ins.integer);
        } else {
            invalid("unknown guard kind `" + ins.text + "`");
        }
        check(load(cond), ins.pos, panic, message);
    }

    void branch(const Instruction& ins) {
        const Index cond = arg(ins, 0);
        if (slot_type(cond) != Type::Bool) {
            invalid("branch condition must be bool");
        }
        const std::string value = load(cond);
        if (!ctx_.hits) {
            line("br i1 " + value + ", label %" + pc_label(ins.target) + ", label %" + pc_label(ins.otherwise));
            open_ = false;
            return;
        }
        const std::string taken = fresh_label();
        const std::string not_taken = fresh_label();
        line("br i1 " + value + ", label %" + taken + ", label %" + not_taken);
        start_block(taken);
        hit("mir.branch.true", ins.pos);
        line("br label %" + pc_label(ins.target));
        start_block(not_taken);
        hit("mir.branch.false", ins.pos);
        line("br label %" + pc_label(ins.otherwise));
        open_ = false;
    }

    bool exports_repl_bindings() const {
        return ctx_.repl && index_ == 0 && !ctx_.module.repl_binding_outputs.empty();
    }

    void export_repl_bindings() {
        // 첫 출력은 식의 결과 자리다. 이 슬롯들은 성공할 때에만 쓰며,
        // 공통 프레임 정리가 각 슬롯의 기존 값을 놓기 전에 실행한다.
        for (Index i = 0; i < ctx_.module.repl_binding_outputs.size(); ++i) {
            const auto slot = ctx_.module.repl_binding_outputs[i];
            const auto type = slot_type(slot);
            if (owns_type(type)) invalid("persistent native REPL bindings must be copyable");
            auto value = load(slot);
            if (is_counted(type)) retain(value, type);
            if (repl_widen_bit(type)) {
                auto encoded = temp();
                line(encoded + " = zext i1 " + value + " to i32");
                value = std::move(encoded);
            }
            const auto address = temp();
            line(address + " = getelementptr %salus.repl.value, ptr %bindings_out, i64 " +
                 std::to_string(i + 1) + ", i32 " + std::to_string(repl_value_field(ctx_.module, type)));
            line("store " + repl_value_type(type) + ' ' + value + ", ptr " + address);
        }
    }

    void ret(const Instruction& ins) {
        if (ins.args.size() != (fn_.result == Type::Unit ? 0u : 1u)) {
            invalid("return operand count does not match the function result");
        }
        std::string value;
        const std::string res_ty = ret_llvm_type(fn_);
        if (fn_.result != Type::Unit) {
            const Index src = arg(ins, 0);
            if (!types_match(slot_type(src), fn_.result)) invalid("return type mismatch");
            if (ctx_.unboxed.is_unboxed(fn_.result)) {
                if (is_unboxed_indirect_ret(fn_)) {
                    const std::string sp = unboxed_ptr(src);
                    emit_unboxed_copy(coroutine_ ? std::string("%retval") : std::string("%sret"), sp, fn_.result);
                    if (ctx_.unboxed.type_needs_drop(fn_.result)) emit_clear_unboxed_at(sp, fn_.result);
                } else {
                    value = fn_.result_borrowed ? unboxed_ptr(src) : load_unboxed_val(src);
                    if (!fn_.result_borrowed && ctx_.unboxed.type_needs_drop(fn_.result)) {
                        emit_clear_unboxed_at(unboxed_ptr(src), fn_.result);
                    }
                    if (coroutine_ || has_counted_slots_) line("store " + res_ty + ' ' + value + ", ptr %retval");
                }
            } else {
                value = load(src);
                if (is_counted(fn_.result)) retain(value, fn_.result); // 프레임 정리 후 호출자에게 이전된다.
                if (owns_type(fn_.result) && !fn_.result_borrowed) clear(src); // 호출자에게 이동된다.
                if (coroutine_ || has_counted_slots_) line("store " + res_ty + ' ' + value + ", ptr %retval");
            }
        }
        if (exports_repl_bindings()) export_repl_bindings();
        hit("mir.return", ins.pos);
        if (has_counted_slots_) {
            exit_used_ = true;
            line("br label %exit");
        } else if (coroutine_) {
            line("ret i32 0");
        } else if (fn_.result == Type::Unit || is_unboxed_indirect_ret(fn_)) {
            line("ret void");
        } else {
            line("ret " + res_ty + ' ' + value);
        }
        open_ = false;
    }

    void emit_channel_send(const Instruction& ins) {
        const Type elem = slot_type(arg(ins, 1));
        if (elem == Type::I32) {
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_send", ctx_.runtime.coro_req_send, Type::Unit,
                              {Type::Channel, Type::I32});
            } else {
                ctx_.runtime.channel_send = true;
                task_call(ins, "@salus_channel_send", Type::Unit, {Type::Channel, Type::I32});
            }
            return;
        }
        const auto kind = child_kind_of(elem);
        ctx_.runtime.chan_box = true;
        const std::string box = throwing_call(
            "ptr", "@salus_chan_box_new", "i32 " + std::to_string(static_cast<std::int32_t>(kind)));
        const std::string cell = temp();
        line(cell + " = call ptr @salus_chan_box_cell(ptr " + box + ")");
        const std::string val = load_value(ins.args[1]);
        if (is_counted(elem)) retain(val, elem);
        line("store " + val_llvm_type(elem) + ' ' + val + ", ptr " + cell);
        if (kind == salus::native::OwnedChild::Owned) clear(ins.args[1]);
        if (coroutine_) {
            ctx_.runtime.coro_req_send_box = true;
            const std::string req_args = "ptr %cx, i32 " + load(arg(ins, 0)) + ", ptr " + box + ", " +
                coro_position(ins.pos);
            (void)coro_suspend_req("void", "@salus_coro_req_send_box", req_args);
        } else {
            ctx_.runtime.channel_send_box = true;
            const std::string operands = "i32 " + load(arg(ins, 0)) + ", ptr " + box + ", " +
                ctx_.task_position(ins.pos);
            throwing_call("void", ctx_.task_entry("@salus_channel_send_box"), operands);
        }
    }

    void emit_channel_recv(const Instruction& ins) {
        const Type elem = slot_type(ins.dst);
        if (elem == Type::I32) {
            if (coroutine_) {
                coro_task_req(ins, "@salus_coro_req_recv", ctx_.runtime.coro_req_recv, Type::I32,
                              {Type::Channel});
            } else {
                ctx_.runtime.channel_receive = true;
                task_call(ins, "@salus_channel_receive", Type::I32, {Type::Channel});
            }
            return;
        }
        std::string box;
        if (coroutine_) {
            ctx_.runtime.coro_req_recv_box = true;
            const std::string req_args = "ptr %cx, i32 " + load(arg(ins, 0)) + ", " + coro_position(ins.pos);
            (void)coro_suspend_req("void", "@salus_coro_req_recv_box", req_args);
            box = temp();
            line(box + " = call ptr @salus_coro_take_box(ptr %cx)");
        } else {
            ctx_.runtime.channel_recv_box = true;
            const std::string operands = "i32 " + load(arg(ins, 0)) + ", " + ctx_.task_position(ins.pos);
            box = throwing_call("ptr", ctx_.task_entry("@salus_channel_recv_box"), operands);
        }
        ctx_.runtime.chan_box = true;
        const std::string is_null = temp();
        const std::string unpack_lbl = fresh_label();
        const std::string skip_lbl = fresh_label();
        const std::string done_lbl = fresh_label();
        line(is_null + " = icmp eq ptr " + box + ", null");
        line("br i1 " + is_null + ", label %" + skip_lbl + ", label %" + unpack_lbl);
        start_block(unpack_lbl);
        const std::string cell = temp();
        line(cell + " = call ptr @salus_chan_box_cell(ptr " + box + ")");
        const std::string val = temp();
        line(val + " = load " + val_llvm_type(elem) + ", ptr " + cell);
        line("call void @salus_chan_box_take(ptr " + box + ")");
        if (ctx_.unboxed.is_unboxed(elem)) store_unboxed_owned(ins.dst, elem, val);
        else if (owns_type(elem)) place_owned(ins.dst, elem, val);
        else assign(ins.dst, elem, val, true);
        line("br label %" + done_lbl);
        start_block(skip_lbl);
        line("br label %" + done_lbl);
        start_block(done_lbl);
    }

    void emit_sync_new(const Instruction& ins) {
        const bool is_mtx = ins.op == Op::MutexNew;
        forbid_class_c_alloc(ins.pos, is_mtx ? "Mutex::new" : "RwLock::new");
        if (is_mtx) ctx_.runtime.sync_mutex = true;
        else ctx_.runtime.sync_rwlock = true;
        const Type payload = slot_type(arg(ins, 0));
        const auto kind = child_kind_of(payload);
        const std::string obj = throwing_call(
            "ptr", is_mtx ? "@salus_mutex_new" : "@salus_rwlock_new",
            "i32 " + std::to_string(static_cast<std::int32_t>(kind)) + ", " + position_args(ins.pos));
        const std::string cell = temp();
        line(cell + " = call ptr " + std::string(is_mtx ? "@salus_mutex_cell" : "@salus_rwlock_cell") +
             "(ptr " + obj + ")");
        const std::string val = load_value(ins.args[0]);
        if (is_counted(payload)) retain(val, payload);
        line("store " + val_llvm_type(payload) + ' ' + val + ", ptr " + cell);
        if (kind == salus::native::OwnedChild::Owned) clear(ins.args[0]);
        place_owned(ins.dst, slot_type(ins.dst), obj);
    }

    void emit_sync_acquire(const Instruction& ins) {
        const bool is_into = ins.op == Op::MutexIntoInner || ins.op == Op::RwLockIntoInner;
        const bool is_mtx = ins.op == Op::MutexLock || ins.op == Op::MutexTryLock || ins.op == Op::MutexIntoInner;
        if (is_mtx) ctx_.runtime.sync_mutex = true;
        else ctx_.runtime.sync_rwlock = true;
        const Type res_type = slot_type(ins.dst);
        const StructShape& res_shape = structure_of(ctx_.module, res_type);
        const Type ok_type = res_shape.variants.at(0).at(1);
        const Type err_type = res_shape.variants.at(1).at(1);
        const std::string lock_ptr = load(arg(ins, 0));
        std::string st;
        if (is_into) {
            line("store [3 x i64] zeroinitializer, ptr %sync.cell");
            clear(ins.args.at(0));
            st = throwing_call("i32", is_mtx ? "@salus_mutex_into_inner" : "@salus_rwlock_into_inner",
                               "ptr " + lock_ptr + ", ptr %sync.cell");
        } else if (is_mtx) {
            line("store ptr null, ptr %sync.guard");
            const std::string src = ctx_.pool.c_string(ctx_.source_of(ins.pos));
            const int is_try = (ins.op == Op::MutexTryLock) ? 1 : 0;
            st = throwing_call("i32", "@salus_mutex_lock",
                               "ptr " + lock_ptr + ", i32 " + std::to_string(is_try) +
                                   ", ptr %sync.guard, ptr " + src + ", " + position_args(ins.pos));
        } else {
            line("store ptr null, ptr %sync.guard");
            const std::string src = ctx_.pool.c_string(ctx_.source_of(ins.pos));
            const int mode = ins.op == Op::RwLockRead ? 0 :
                             ins.op == Op::RwLockWrite ? 1 :
                             ins.op == Op::RwLockTryRead ? 2 : 3;
            st = throwing_call("i32", "@salus_rwlock_acquire",
                               "ptr " + lock_ptr + ", i32 " + std::to_string(mode) +
                                   ", ptr %sync.guard, ptr " + src + ", " + position_args(ins.pos));
        }
        const std::string ok_cond = temp();
        const std::string ok_lbl = fresh_label();
        const std::string err_lbl = fresh_label();
        const std::string done_lbl = fresh_label();
        line(ok_cond + " = icmp eq i32 " + st + ", 0");
        line("br i1 " + ok_cond + ", label %" + ok_lbl + ", label %" + err_lbl);

        start_block(ok_lbl);
        std::string ok_val;
        if (is_into) {
            ok_val = temp();
            line(ok_val + " = load " + val_llvm_type(ok_type) + ", ptr %sync.cell");
        } else {
            ok_val = temp();
            line(ok_val + " = load ptr, ptr %sync.guard");
        }
        if (ctx_.unboxed.is_unboxed_struct(res_type)) {
            const auto& st_layout = ctx_.unboxed.structs[res_type.shape];
            const std::string dst_ptr = slot_name(ins.dst);
            line("store " + st_layout.llvm_type + " zeroinitializer, ptr " + dst_ptr);
            const std::string tag_ptr = temp();
            line(tag_ptr + " = getelementptr inbounds " + st_layout.variant_types.at(0) + ", ptr " + dst_ptr +
                 ", i32 0, i32 0");
            line("store i32 0, ptr " + tag_ptr);
            const std::string pay_ptr = temp();
            line(pay_ptr + " = getelementptr inbounds " + st_layout.variant_types.at(0) + ", ptr " + dst_ptr +
                 ", i32 0, i32 1");
            line("store " + val_llvm_type(ok_type) + ' ' + ok_val + ", ptr " + pay_ptr);
        } else {
            const std::string res_ok = owned_new(2, "null", "null", ins.pos, res_shape.destructor);
            const std::string tag_cell = owned_cell(res_ok, "0");
            line("store i32 0, ptr " + tag_cell);
            const std::string pay_cell = owned_cell(res_ok, "1");
            line("store " + val_llvm_type(ok_type) + ' ' + ok_val + ", ptr " + pay_cell);
            const auto kind = child_kind_of(ok_type);
            if (kind != salus::native::OwnedChild::Scalar) {
                ctx_.runtime.owned_tag = true;
                line("call void @salus_owned_tag(ptr " + res_ok + ", i32 1, i32 " +
                     std::to_string(static_cast<std::int32_t>(kind)) + ")");
            }
            place_owned(ins.dst, res_type, res_ok);
        }
        line("br label %" + done_lbl);

        start_block(err_lbl);
        const std::string is_poisoned = temp();
        const std::string err_tag = temp();
        line(is_poisoned + " = icmp eq i32 " + st + ", 1");
        line(err_tag + " = select i1 " + is_poisoned + ", i32 0, i32 1");
        if (ctx_.unboxed.is_unboxed_struct(res_type)) {
            const auto& st_layout = ctx_.unboxed.structs[res_type.shape];
            const std::string dst_ptr = slot_name(ins.dst);
            line("store " + st_layout.llvm_type + " zeroinitializer, ptr " + dst_ptr);
            const std::string tag_ptr = temp();
            line(tag_ptr + " = getelementptr inbounds " + st_layout.variant_types.at(1) + ", ptr " + dst_ptr +
                 ", i32 0, i32 0");
            line("store i32 1, ptr " + tag_ptr);
            const std::string err_ptr = temp();
            line(err_ptr + " = getelementptr inbounds " + st_layout.variant_types.at(1) + ", ptr " + dst_ptr +
                 ", i32 0, i32 1");
            if (ctx_.unboxed.is_unboxed_struct(err_type)) {
                const auto& err_layout = ctx_.unboxed.structs[err_type.shape];
                const std::string et_ptr = temp();
                line(et_ptr + " = getelementptr inbounds " + err_layout.variant_types.at(0) + ", ptr " + err_ptr +
                     ", i32 0, i32 0");
                line("store i32 " + err_tag + ", ptr " + et_ptr);
            } else {
                const std::string err_obj = owned_new(1, "null", "null", ins.pos);
                const std::string e_cell = owned_cell(err_obj, "0");
                line("store i32 " + err_tag + ", ptr " + e_cell);
                line("store ptr " + err_obj + ", ptr " + err_ptr);
            }
        } else {
            const std::string res_err = owned_new(2, "null", "null", ins.pos, res_shape.destructor);
            const std::string tag_cell = owned_cell(res_err, "0");
            line("store i32 1, ptr " + tag_cell);
            const std::string err_cell = owned_cell(res_err, "1");
            if (ctx_.unboxed.is_unboxed_struct(err_type)) {
                const auto& err_layout = ctx_.unboxed.structs[err_type.shape];
                const std::string et_ptr = temp();
                line(et_ptr + " = getelementptr inbounds " + err_layout.variant_types.at(0) + ", ptr " + err_cell +
                     ", i32 0, i32 0");
                line("store i32 " + err_tag + ", ptr " + et_ptr);
            } else {
                const std::string err_obj = owned_new(1, "null", "null", ins.pos);
                const std::string e_cell = owned_cell(err_obj, "0");
                line("store i32 " + err_tag + ", ptr " + e_cell);
                line("store ptr " + err_obj + ", ptr " + err_cell);
                ctx_.runtime.owned_tag = true;
                line("call void @salus_owned_tag(ptr " + res_err + ", i32 1, i32 " +
                     std::to_string(static_cast<std::int32_t>(salus::native::OwnedChild::Owned)) + ")");
            }
            place_owned(ins.dst, res_type, res_err);
        }
        line("br label %" + done_lbl);
        start_block(done_lbl);
    }

    void emit_guard_op(const Instruction& ins) {
        ctx_.runtime.sync_guard = true;
        const std::string guard = load(arg(ins, 0));
        const std::string cell = temp();
        line(cell + " = call ptr @salus_guard_cell(ptr " + guard + ")");
        if (ins.op == Op::GuardGet) {
            const Type elem = slot_type(ins.dst);
            const std::string val = temp();
            line(val + " = load " + val_llvm_type(elem) + ", ptr " + cell);
            if (ctx_.unboxed.is_unboxed(elem)) store_unboxed_owned(ins.dst, elem, val);
            else assign(ins.dst, elem, val, false);
            return;
        }
        const Type elem = slot_type(ins.args.at(1));
        const bool boxed_owned = owns_type(elem) && !ctx_.unboxed.is_unboxed(elem);
        if (ins.op == Op::GuardSet) {
            const bool need_old = boxed_owned || is_counted(elem);
            if (need_old) {
                line("store [3 x i64] zeroinitializer, ptr %sync.cell");
                const std::string old = temp();
                line(old + " = load " + val_llvm_type(elem) + ", ptr " + cell);
                line("store " + val_llvm_type(elem) + ' ' + old + ", ptr %sync.cell");
            }
            const std::string next = load_value(ins.args.at(1));
            if (is_counted(elem)) retain(next, elem);
            line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + cell);
            if (boxed_owned) clear(ins.args.at(1));
            if (need_old) {
                throwing_call("void", "@salus_guard_drop_old", "ptr " + guard + ", ptr %sync.cell");
            }
            return;
        }
        const std::string old = temp();
        line(old + " = load " + val_llvm_type(elem) + ", ptr " + cell);
        const std::string next = load_value(ins.args.at(1));
        if (is_counted(elem)) retain(next, elem);
        line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + cell);
        if (boxed_owned) clear(ins.args.at(1));
        if (ctx_.unboxed.is_unboxed(elem)) store_unboxed_owned(ins.dst, elem, old);
        else if (boxed_owned) place_owned(ins.dst, elem, old);
        else assign(ins.dst, elem, old, true);
    }

    // 계수되는 모든 프레임 참조를 해제한다: 복사 배열, 동적 텍스트 슬롯
    // 및 대기 중인 형식 빌더(null 참조는 아무 일도 하지 않는다).
    void release_counted_slots() {
        for (Index s = 0; s < fn_.slots.size(); ++s) {
            if (is_counted(fn_.slots[s])) {
                const std::string handle = temp();
                line(handle + " = load ptr, ptr " + slot_name(s));
                release(handle, fn_.slots[s]);
            }
        }
        if (format_slot_) {
            const std::string builder = temp();
            line(builder + " = load ptr, ptr " + std::string(kFormatSlot));
            release(builder, Type::Text);
        }
    }

    // 프레임 소유 참조를 위한 공유 정상 반환 경로다.
    void emit_exit() {
        start_block("exit");
        release_counted_slots();
        if (coroutine_) {
            line("ret i32 0");
            open_ = false;
            return;
        }
        if (fn_.result == Type::Unit || is_unboxed_indirect_ret(fn_)) {
            line("ret void");
        } else {
            const std::string res_ty = ret_llvm_type(fn_);
            const std::string value = temp();
            line(value + " = load " + res_ty + ", ptr %retval");
            line("ret " + res_ty + ' ' + value);
        }
        open_ = false;
    }

    void unwind_drop(Index slot) {
        const std::string value = temp();
        line(value + " = load ptr, ptr " + slot_name(slot));
        clear(slot);
        ctx_.runtime.owned_drop = true;
        if (ctx_.repl) line("call void @salus_repl_owned_drop(ptr " + value + ", i32 %depth, i32 1)");
        else line("call void @salus_owned_drop(ptr " + value + ", i32 %depth)");
    }

    // 예외 프레임 정리: 살아 있는 소유자를 할당 역순으로 해제하고,
    // 보호된 결과를 마지막으로 해제한 뒤, 모든 공유 참조를 해제한다.
    void emit_landing_pad() {
        start_block("lpad");
        line("%lp = landingpad { ptr, i32 } cleanup");
        if (coroutine_ && (has_child_calls_ || has_supervise_)) {
            const std::string cp = temp(), cf = temp();
            line(cp + " = load ptr, ptr %child_ptr");
            line(cf + " = load ptr, ptr %child_free_ptr");
            line("store ptr null, ptr %child_ptr");
            line("store ptr null, ptr %child_free_ptr");
            line("call void @salus_coro_free_with(ptr " + cp + ", ptr " + cf + ")");
        }
        auto drop_owner_at_unwind = [&](Index slot) {
            const Type t = fn_.slots[slot];
            if (!ctx_.unboxed.is_unboxed(t)) {
                unwind_drop(slot);
            } else if (ctx_.unboxed.type_needs_drop(t) && !is_unboxed_borrowed_slot(slot)) {
                emit_drop_unboxed_at(slot_name(slot), t, true);
            }
        };
        for (auto it = fn_.owners.rbegin(); it != fn_.owners.rend(); ++it) {
            if (*it != fn_.protected_result) {
                drop_owner_at_unwind(*it);
            }
        }
        if (fn_.protected_result != none) {
            drop_owner_at_unwind(fn_.protected_result);
        }
        release_counted_slots();
        line("resume { ptr, i32 } %lp");
        open_ = false;
    }
};

// 암시적 소멸자 진입점: 선언에 대해 재귀를 검사한 다음,
// 빌린 self로 한 프레임 더 깊이 낮춘 소멸자 본문을 실행한다.
void emit_destructor_callback(const Context& ctx, Index function, std::ostream& out) {
    const Function& dtor = ctx.module.functions.at(function);
    if (dtor.parameters != 1 || dtor.slots.empty() || dtor.slots[0].kind != Type::Struct) {
        invalid("destructor must take exactly one struct parameter");
    }
    if (dtor.result != Type::Unit) {
        invalid("destructor must return unit");
    }
    ctx.runtime.check_call = true;
    const std::string name = ctx.pool.c_string(dtor.name);
    const std::string source = ctx.pool.c_string(ctx.source_of(dtor.pos));
    out << (ctx.repl ? "define void @salus_repl_destroy_" + std::to_string(function) :
                      "define internal void " + destructor_symbol(function))
        << "(i32 %parent, ptr %self)" << ctx.attributes
        << " {\nentry:\n";
    out << "  call void @salus_check_call(i32 %parent, ptr " << name << ", ptr " << source << ", "
        << position_args(dtor.pos) << ")\n";
    out << "  %depth = add nuw nsw i32 %parent, 1\n";
    out << "  call void " << function_symbol(function) << "(i32 %depth, ptr %self)\n";
    out << "  ret void\n}\n\n";
}

void emit_unboxed_drop_helpers(const Context& ctx, std::ostream& out) {
    std::set<std::size_t> done_drop_s, done_drop_a, done_clear_s, done_clear_a;
    for (;;) {
        bool work_done = false;
        for (const std::size_t s : std::vector<std::size_t>(
                 ctx.unboxed_uses.clear_structs.begin(), ctx.unboxed_uses.clear_structs.end())) {
            if (!done_clear_s.insert(s).second) continue;
            work_done = true;
            const auto& sh = ctx.module.structures.at(s);
            const auto& st = ctx.unboxed.structs.at(s);
            out << "define internal void @salus.clear.s" << s << "(ptr %self)" << ctx.attributes << " {\nentry:\n";
            if (st.is_enum) {
                out << "  store i32 -1, ptr %self\n  ret void\n}\n\n";
                continue;
            }
            if (sh.destructor != none) {
                out << "  %fp = getelementptr inbounds " << st.llvm_type << ", ptr %self, i32 0, i32 "
                    << st.live_flag_index << '\n'
                    << "  store i8 0, ptr %fp\n";
            }
            for (std::size_t i = 0; i < sh.fields.size(); ++i) {
                if (ctx.unboxed.type_needs_drop(sh.fields[i])) {
                    const std::string csym = ctx.unboxed_uses.record_clear(ctx.unboxed, sh.fields[i]);
                    out << "  %f" << i << " = getelementptr inbounds " << st.llvm_type
                        << ", ptr %self, i32 0, i32 " << i << '\n'
                        << "  call void " << csym << "(ptr %f" << i << ")\n";
                }
            }
            out << "  ret void\n}\n\n";
        }
        for (const std::size_t a : std::vector<std::size_t>(
                 ctx.unboxed_uses.clear_arrays.begin(), ctx.unboxed_uses.clear_arrays.end())) {
            if (!done_clear_a.insert(a).second) continue;
            work_done = true;
            const auto& ash = ctx.module.arrays.at(a);
            const auto& al = ctx.unboxed.arrays.at(a);
            out << "define internal void @salus.clear.a" << a << "(ptr %self)" << ctx.attributes << " {\nentry:\n";
            if (ash.length <= 0 || !al.needs_drop) {
                out << "  ret void\n}\n\n";
                continue;
            }
            const std::string elem_clear = ctx.unboxed_uses.record_clear(ctx.unboxed, ash.element);
            if (ash.length <= 8) {
                for (std::int32_t i = 0; i < ash.length; ++i) {
                    out << "  %e" << i << " = getelementptr inbounds " << al.llvm_type
                        << ", ptr %self, i32 0, i32 " << i << '\n'
                        << "  call void " << elem_clear << "(ptr %e" << i << ")\n";
                }
                out << "  ret void\n}\n\n";
            } else {
                out << "  br label %loop\n"
                    << "loop:\n"
                    << "  %i = phi i32 [ 0, %entry ], [ %next, %loop ]\n"
                    << "  %ep = getelementptr inbounds " << al.llvm_type << ", ptr %self, i32 0, i32 %i\n"
                    << "  call void " << elem_clear << "(ptr %ep)\n"
                    << "  %next = add nuw nsw i32 %i, 1\n"
                    << "  %more = icmp slt i32 %next, " << ash.length << '\n'
                    << "  br i1 %more, label %loop, label %done\n"
                    << "done:\n  ret void\n}\n\n";
            }
        }
        for (const std::size_t s : std::vector<std::size_t>(
                 ctx.unboxed_uses.drop_structs.begin(), ctx.unboxed_uses.drop_structs.end())) {
            if (!done_drop_s.insert(s).second) continue;
            work_done = true;
            const auto& sh = ctx.module.structures.at(s);
            const auto& st = ctx.unboxed.structs.at(s);
            if (st.is_enum) {
                struct ActiveVar {
                    std::size_t v;
                    std::vector<std::size_t> rev_fields;
                };
                std::vector<ActiveVar> active;
                bool need_personality = false;
                for (std::size_t v = 0; v < sh.variants.size(); ++v) {
                    std::vector<std::size_t> rf;
                    for (std::size_t i = sh.variants[v].size(); i-- > 0;) {
                        if (ctx.unboxed.type_needs_drop(sh.variants[v][i])) rf.push_back(i);
                    }
                    if (!rf.empty()) {
                        if (rf.size() >= 2) need_personality = true;
                        active.push_back({v, std::move(rf)});
                    }
                }
                if (need_personality) ctx.runtime.personality = true;
                out << "define internal void @salus.drop.s" << s << "(ptr %self, i32 %depth)" << ctx.attributes
                    << (need_personality ? (" personality ptr " + std::string(kPersonality)) : "")
                    << " {\nentry:\n";
                if (active.empty()) {
                    out << "  ret void\n}\n\n";
                    continue;
                }
                out << "  %tag = load i32, ptr %self\n"
                    << "  switch i32 %tag, label %done [";
                for (const auto& av : active) out << " i32 " << av.v << ", label %v" << av.v;
                out << " ]\n";
                for (const auto& av : active) {
                    const std::string& gty = st.variant_types.at(av.v);
                    out << "v" << av.v << ":\n"
                        << "  store i32 -1, ptr %self\n";
                    if (av.rev_fields.size() == 1) {
                        const std::size_t fi = av.rev_fields[0];
                        const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, sh.variants[av.v][fi]);
                        out << "  %f." << av.v << " = getelementptr inbounds " << gty << ", ptr %self, i32 0, i32 " << fi << '\n'
                            << "  call void " << dsym << "(ptr %f." << av.v << ", i32 %depth)\n"
                            << "  br label %done\n";
                    } else {
                        for (std::size_t k = 0; k < av.rev_fields.size(); ++k) {
                            const std::size_t fi = av.rev_fields[k];
                            const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, sh.variants[av.v][fi]);
                            out << "  %f." << av.v << '.' << k << " = getelementptr inbounds " << gty
                                << ", ptr %self, i32 0, i32 " << fi << '\n';
                            if (k + 1 < av.rev_fields.size()) {
                                const std::string next_lbl = "v" + std::to_string(av.v) + ".s" + std::to_string(k + 1);
                                out << "  invoke void " << dsym << "(ptr %f." << av.v << '.' << k
                                    << ", i32 %depth) to label %" << next_lbl << " unwind label %lpad.v" << av.v << '\n'
                                    << next_lbl << ":\n";
                            } else {
                                out << "  call void " << dsym << "(ptr %f." << av.v << '.' << k << ", i32 %depth)\n"
                                    << "  br label %done\n";
                            }
                        }
                        out << "lpad.v" << av.v << ":\n"
                            << "  %lp.v" << av.v << " = landingpad { ptr, i32 } cleanup\n";
                        for (std::size_t k = 0; k < av.rev_fields.size(); ++k) {
                            const std::size_t fi = av.rev_fields[k];
                            const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, sh.variants[av.v][fi]);
                            out << "  %uf." << av.v << '.' << k << " = getelementptr inbounds " << gty
                                << ", ptr %self, i32 0, i32 " << fi << '\n'
                                << "  call void " << dsym << "(ptr %uf." << av.v << '.' << k << ", i32 %depth)\n";
                        }
                        out << "  resume { ptr, i32 } %lp.v" << av.v << '\n';
                    }
                }
                out << "done:\n  ret void\n}\n\n";
                continue;
            }

            std::vector<std::size_t> rev_fields;
            for (std::size_t i = sh.fields.size(); i-- > 0;) {
                if (ctx.unboxed.type_needs_drop(sh.fields[i])) rev_fields.push_back(i);
            }
            const bool has_dtor = (sh.destructor != none);
            const bool need_personality = !rev_fields.empty() && (has_dtor || rev_fields.size() >= 2);
            if (need_personality) ctx.runtime.personality = true;
            if (has_dtor) ctx.runtime.unboxed_dtor = true;
            out << "define internal void @salus.drop.s" << s << "(ptr %self, i32 %depth)" << ctx.attributes
                << (need_personality ? (" personality ptr " + std::string(kPersonality)) : "")
                << " {\nentry:\n";
            if (!has_dtor && rev_fields.empty()) {
                out << "  ret void\n}\n\n";
                continue;
            }
            if (has_dtor) {
                out << "  %fp = getelementptr inbounds " << st.llvm_type << ", ptr %self, i32 0, i32 "
                    << st.live_flag_index << '\n'
                    << "  %fval = load i8, ptr %fp\n"
                    << "  %live = icmp ne i8 %fval, 0\n"
                    << "  br i1 %live, label %run, label %done\n"
                    << "run:\n"
                    << "  store i8 0, ptr %fp\n";
                const std::string dtor_sym = destructor_symbol(sh.destructor);
                if (rev_fields.empty()) {
                    out << "  call void @salus_unboxed_dtor(ptr " << dtor_sym << ", ptr %self, i32 %depth)\n"
                        << "  br label %done\n";
                } else {
                    out << "  invoke void @salus_unboxed_dtor(ptr " << dtor_sym
                        << ", ptr %self, i32 %depth) to label %fields unwind label %lpad\n"
                        << "fields:\n";
                }
            }
            if (!rev_fields.empty()) {
                for (std::size_t k = 0; k < rev_fields.size(); ++k) {
                    const std::size_t fi = rev_fields[k];
                    const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, sh.fields[fi]);
                    out << "  %f." << k << " = getelementptr inbounds " << st.llvm_type
                        << ", ptr %self, i32 0, i32 " << fi << '\n';
                    if (need_personality && k + 1 < rev_fields.size()) {
                        const std::string next_lbl = "fld." + std::to_string(k + 1);
                        out << "  invoke void " << dsym << "(ptr %f." << k
                            << ", i32 %depth) to label %" << next_lbl << " unwind label %lpad\n"
                            << next_lbl << ":\n";
                    } else {
                        out << "  call void " << dsym << "(ptr %f." << k << ", i32 %depth)\n";
                        if (has_dtor) out << "  br label %done\n";
                        else out << "  ret void\n";
                    }
                }
                if (need_personality) {
                    out << "lpad:\n"
                        << "  %lp = landingpad { ptr, i32 } cleanup\n";
                    for (std::size_t k = 0; k < rev_fields.size(); ++k) {
                        const std::size_t fi = rev_fields[k];
                        const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, sh.fields[fi]);
                        out << "  %uf." << k << " = getelementptr inbounds " << st.llvm_type
                            << ", ptr %self, i32 0, i32 " << fi << '\n'
                            << "  call void " << dsym << "(ptr %uf." << k << ", i32 %depth)\n";
                    }
                    out << "  resume { ptr, i32 } %lp\n";
                }
            }
            if (has_dtor) out << "done:\n  ret void\n";
            out << "}\n\n";
        }
        for (const std::size_t a : std::vector<std::size_t>(
                 ctx.unboxed_uses.drop_arrays.begin(), ctx.unboxed_uses.drop_arrays.end())) {
            if (!done_drop_a.insert(a).second) continue;
            work_done = true;
            const auto& ash = ctx.module.arrays.at(a);
            const auto& al = ctx.unboxed.arrays.at(a);
            if (ash.length <= 0 || !al.needs_drop) {
                out << "define internal void @salus.drop.a" << a << "(ptr %self, i32 %depth)" << ctx.attributes
                    << " {\nentry:\n  ret void\n}\n\n";
                continue;
            }
            const std::string elem_drop = ctx.unboxed_uses.record_drop(ctx.unboxed, ash.element);
            if (ash.length == 1) {
                out << "define internal void @salus.drop.a" << a << "(ptr %self, i32 %depth)" << ctx.attributes
                    << " {\nentry:\n"
                    << "  %e0 = getelementptr inbounds " << al.llvm_type << ", ptr %self, i32 0, i32 0\n"
                    << "  call void " << elem_drop << "(ptr %e0, i32 %depth)\n"
                    << "  ret void\n}\n\n";
            } else {
                ctx.runtime.personality = true;
                out << "define internal void @salus.drop.a" << a << "(ptr %self, i32 %depth)" << ctx.attributes
                    << " personality ptr " << kPersonality << " {\nentry:\n  br label %loop\n"
                    << "loop:\n"
                    << "  %i = phi i32 [ " << (ash.length - 1) << ", %entry ], [ %next, %latch ]\n"
                    << "  %ep = getelementptr inbounds " << al.llvm_type << ", ptr %self, i32 0, i32 %i\n"
                    << "  invoke void " << elem_drop << "(ptr %ep, i32 %depth) to label %latch unwind label %lpad\n"
                    << "latch:\n"
                    << "  %done = icmp eq i32 %i, 0\n"
                    << "  %next = add nsw i32 %i, -1\n"
                    << "  br i1 %done, label %ret, label %loop\n"
                    << "ret:\n  ret void\n"
                    << "lpad:\n  %lp = landingpad { ptr, i32 } cleanup\n  br label %ul\n"
                    << "ul:\n"
                    << "  %ui = phi i32 [ " << (ash.length - 1) << ", %lpad ], [ %unext, %ulatch ]\n"
                    << "  %uep = getelementptr inbounds " << al.llvm_type << ", ptr %self, i32 0, i32 %ui\n"
                    << "  call void " << elem_drop << "(ptr %uep, i32 %depth)\n"
                    << "  br label %ulatch\n"
                    << "ulatch:\n"
                    << "  %udone = icmp eq i32 %ui, 0\n"
                    << "  %unext = add nsw i32 %ui, -1\n"
                    << "  br i1 %udone, label %uresume, label %ul\n"
                    << "uresume:\n  resume { ptr, i32 } %lp\n}\n\n";
            }
        }
        if (!work_done) break;
    }
}

// 소멸자를 부른 경로가 정상 종료인지 패닉 정리인지 관측에 남긴다. 같은 효과를 내도 잘못된 정리 경로로 실행된 경우를 구별할 수 있다.
// 다중 파일 모듈은 생성 파일마다 훅을 하나씩 두고 그 파일의 경로 상수와 번호로 salus_hit_at을 부른다.
void emit_drop_hit(const Context& ctx, std::ostream& out) {
    const std::string normal = ctx.pool.c_string("mir.drop.normal");
    const std::string unwind = ctx.pool.c_string("mir.drop.unwind");
    auto hook = [&](const std::string& symbol, const std::string& call) {
        out << "define internal void " << symbol << "(i32 %unwinding, i32 %line, i32 %col)" << ctx.attributes
            << " {\nentry:\n";
        out << "  %unwind = icmp ne i32 %unwinding, 0\n";
        out << "  %point = select i1 %unwind, ptr " << unwind << ", ptr " << normal << '\n';
        out << "  call void " << call << "\n";
        out << "  ret void\n}\n\n";
    };
    if (!ctx.located()) {
        ctx.runtime.hit = true;
        hook(std::string(kDropHit), "@salus_hit(ptr %point, i32 %line, i32 %col)");
        return;
    }
    for (const std::uint32_t file : ctx.runtime.drop_hit_files) {
        ctx.runtime.hit_at = true;
        const std::string path = ctx.pool.c_string(ctx.source_of({1, 1, file}));
        hook(std::string(kDropHit) + '.' + std::to_string(file),
             "@salus_hit_at(ptr %point, ptr " + path + ", i32 " + std::to_string(file) + ", i32 %line, i32 %col)");
    }
}

void emit_trace(const Function& entry, bool result, RuntimeUse& runtime, std::ostream& out) {
    if (!result) {
        return;
    }
    if (entry.result == Type::Unit) {
        runtime.result_unit = true;
        out << "  call void @salus_result_unit()\n";
        return;
    }
    if (entry.result != Type::I32) {
        invalid("entry result must be unit or i32 to be traced");
    }
    runtime.result_i32 = true;
    out << "  call void @salus_result_i32(i32 %result)\n";
}

std::string emit_entry_call(const Context& ctx, std::ostream& out, std::uint32_t dbg_loc = 0) {
    const auto& module = ctx.module;
    auto& runtime = ctx.runtime;
    const Function& entry = module.functions[module.entry];
    const auto result = entry.result;
    const std::string dbg = dbg_loc != 0 ? ", !dbg !" + std::to_string(dbg_loc) : "";
    const std::string res_ty = ctx.unboxed.val_type(result);
    if (result == Type::Unit) {
        out << "  call void " << function_symbol(module.entry) << "(i32 1)" << dbg << '\n';
        return "0";
    }
    const bool indirect =
        !entry.result_borrowed && ctx.unboxed.is_unboxed(result) && ctx.unboxed.size_of(result) > kIndirectUnboxedThreshold;
    bool boxed_unboxed = false;
    if (indirect) {
        out << "  %main.box = alloca " << res_ty << '\n'
            << "  call void " << function_symbol(module.entry) << "(i32 1, ptr %main.box)" << dbg << '\n';
        boxed_unboxed = true;
    } else {
        out << "  %result = call " << res_ty << ' ' << function_symbol(module.entry) << "(i32 1)" << dbg << '\n';
    }
    if (module.result_main) {
        if (ctx.unboxed.is_unboxed(result)) {
            if (!boxed_unboxed) {
                out << "  %main.box = alloca " << res_ty << "\n"
                       "  store " << res_ty << " %result, ptr %main.box\n";
                boxed_unboxed = true;
            }
            out << "  %main.status = load i32, ptr %main.box\n";
        } else {
            runtime.owned_cell = true;
            out << "  %main.tag = call ptr @salus_owned_cell(ptr %result, i32 0)\n"
                   "  %main.status = load i32, ptr %main.tag\n";
        }
    }
    if (ctx.unboxed.type_needs_drop(result)) {
        if (!boxed_unboxed) {
            out << "  %main.box = alloca " << res_ty << "\n"
                   "  store " << res_ty << " %result, ptr %main.box\n";
        }
        const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, result);
        out << "  call void " << dsym << "(ptr %main.box, i32 0)\n";
    } else if (module.owns(result) && !ctx.unboxed.is_unboxed(result)) {
        runtime.owned_drop = true;
        out << "  call void @salus_owned_drop(ptr %result, i32 0)\n";
    } else if (is_array(result) && !ctx.unboxed.is_unboxed(result)) {
        runtime.array_release = true;
        out << "  call void @salus_array_release(ptr %result)\n";
    } else if (ctx.dynamic_text && is_text_like(result)) {
        runtime.text_release = true;
        out << "  call void @salus_text_release(ptr %result)\n";
    }
    return module.result_main ? "%main.status" : result == Type::I32 ? "%result" : "0";
}

void emit_entry_report(const Context& ctx, bool trace, const std::string& status, std::ostream& out) {
    if (ctx.module.result_main) {
        ctx.runtime.result_checked = true;
        out << "  call void @salus_result_checked(i32 " << status << ", i32 " << trace << ")\n";
    } else {
        emit_trace(ctx.module.functions[ctx.module.entry], trace, ctx.runtime, out);
    }
}

// 기록 가능한 진입 래퍼가 받는 경로 상수 표다. 연결 순서(0번이 시작 소스)이고, 패닉 호출이 넘기는 경로와 같은
// 상수를 가리키므로 런타임이 실패한 파일을 포인터로 찾는다. 다중 파일 태스크 모듈이 쓰던 @salus.sources와 같다.
std::string emit_source_table(const Context& ctx, std::ostream& out) {
    const std::size_t count = std::max<std::size_t>(ctx.module.sources.size(), 1);
    out << "@salus.sources = private unnamed_addr constant [" << count << " x ptr] [";
    for (std::size_t i = 0; i < count; ++i)
        out << (i ? ", " : "") << "ptr " << ctx.pool.c_string(ctx.source_of({1, 1, static_cast<std::uint32_t>(i)}));
    out << "]\n\n";
    return "ptr @salus.sources, i32 " + std::to_string(count);
}

std::string template_args(const Context& ctx, const std::string& recording) {
    return "ptr " + ctx.pool.bytes(recording) + ", i64 " + std::to_string(recording.size());
}

int schedule_order(const RunOptions& options) { return options.child_first ? 1 : options.newest_first ? 2 : 0; }

// 기록 틀을 넣은 태스크 없는 모듈의 진입점이다. 썽크는 진입 함수의 i32, Result 상태 또는 void의 0을 돌려주고,
// 런타임 래퍼가 인수(--record ...)를 읽은 뒤 되감기 모듈의 패닉을 잡는다. 기록 옵션이 없으면 인수를 읽지 않는다.
void emit_recordable_main(const Context& ctx, bool result, const RunOptions& options, const std::string& recording,
                          std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    std::uint32_t entry_loc = 0;
    out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes;
    if (ctx.dwarf) {
        const auto& entry_fn = module.functions[module.entry];
        const auto sp = ctx.dwarf->subprogram("salus.entry", "salus.entry", ctx.source_of(entry_fn.pos), entry_fn.pos.line);
        entry_loc = ctx.dwarf->location(sp, ctx.source_of(entry_fn.pos), entry_fn.pos.line, entry_fn.pos.column);
        out << " !dbg !" << sp;
    }
    out << " {\nentry:\n";
    const auto status = emit_entry_call(ctx, out, entry_loc);
    emit_entry_report(ctx, result, status, out);
    out << "  ret i32 " << status << "\n}\n\n";
    const std::string table = emit_source_table(ctx, out);
    (module.result_main ? runtime.native_main_result : runtime.native_main) = true;
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
    if (module.live_io) {
        runtime.live_set_args = true;
        out << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    }
    out << "  %status = call i32 @salus_native_main" << (module.result_main ? "_result" : "")
        << "(i32 %argc, ptr %argv, ptr " << kEntryThunk << ", " << table
        << ", i32 " << schedule_order(options) << ", " << template_args(ctx, recording) << ")\n";
    out << "  ret i32 %status\n}\n";
}

// Release entry wrapper for non-task modules: rejects recording options and reports panics without linking record/replay machinery.
void emit_release_main(const Context& ctx, bool result, std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes << " {\nentry:\n";
    const auto status = emit_entry_call(ctx, out, 0);
    emit_entry_report(ctx, result, status, out);
    out << "  ret i32 " << status << "\n}\n\n";
    (module.result_main ? runtime.native_main_result_release : runtime.native_main_release) = true;
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
    if (module.live_io) {
        runtime.live_set_args = true;
        out << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    }
    if (ctx.release && ctx.anti_attach) {
        runtime.release_harden_anti_attach = true;
        out << "  call void @salus_release_harden_anti_attach()\n";
    }
    out << "  %status = call i32 @salus_native_main" << (module.result_main ? "_result" : "")
        << "_release(i32 %argc, ptr %argv, ptr " << kEntryThunk << ")\n";
    out << "  ret i32 %status\n}\n";
}

// emit-llvm --no-salus-runtime의 진입점이다. Salus 런타임을 부르지 않는 모듈만 받는다. 기록 옵션은 실행 파일이
// 기록할 수 없으므로 C 런타임의 strcmp·write만으로 찾아 종료 코드 2로 거부한다. 그 밖의 인수는 읽지 않는다.
void emit_self_contained_main(const Context& ctx, std::ostream& out) {
    const Module& module = ctx.module;
    const Function& entry = module.functions[module.entry];
    const std::string record = ctx.pool.c_string("--record"), embed = ctx.pool.c_string("--embed-input");
    const std::string message = "salus: this executable was emitted with --no-salus-runtime and cannot record; "
                                "build it with salus build, or link emit-llvm output without that option to libsalus_rt.a\n";
    const std::string text = ctx.pool.bytes(message);
    out << "declare i32 @strcmp(ptr, ptr)\ndeclare i64 @write(i32, ptr, i64)\n\n";
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n  br label %scan\n";
    out << "scan:\n  %i = phi i32 [ 1, %entry ], [ %next, %other ]\n  %more = icmp slt i32 %i, %argc\n"
        << "  br i1 %more, label %check, label %run\n";
    out << "check:\n  %slot = getelementptr inbounds ptr, ptr %argv, i32 %i\n  %arg = load ptr, ptr %slot\n"
        << "  %r = call i32 @strcmp(ptr %arg, ptr " << record << ")\n  %is_record = icmp eq i32 %r, 0\n"
        << "  %e = call i32 @strcmp(ptr %arg, ptr " << embed << ")\n  %is_embed = icmp eq i32 %e, 0\n"
        << "  %refused = or i1 %is_record, %is_embed\n  br i1 %refused, label %refuse, label %other\n";
    out << "other:\n  %next = add nsw i32 %i, 1\n  br label %scan\n";
    out << "refuse:\n  %written = call i64 @write(i32 2, ptr " << text << ", i64 " << message.size() << ")\n"
        << "  ret i32 2\n";
    out << "run:\n  call " << llvm_type(entry.result) << ' ' << function_symbol(module.entry) << "(i32 1)\n"
        << "  ret i32 0\n}\n";
}

void emit_main(const Context& ctx, bool result, std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    // 예외 기반 모듈(구조체나 동적 텍스트)은 프레임이 풀리고 해제된 뒤
    // salus_try_main에서 Salus 패닉을 잡는다.
    const bool guarded = ctx.owning;
    std::uint32_t entry_loc = 0;
    std::string sp_suffix;
    if (ctx.dwarf) {
        const auto& entry_fn = module.functions[module.entry];
        const auto sp = ctx.dwarf->subprogram(
            guarded ? "salus.entry" : "main", guarded ? "salus.entry" : "main",
            ctx.source_of(entry_fn.pos), entry_fn.pos.line);
        entry_loc = ctx.dwarf->location(sp, ctx.source_of(entry_fn.pos), entry_fn.pos.line, entry_fn.pos.column);
        sp_suffix = " !dbg !" + std::to_string(sp);
    }
    if (guarded) out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes << sp_suffix << " {\nentry:\n";
    else if (module.live_io) {
        runtime.live_set_args = true;
        out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << sp_suffix << " {\nentry:\n"
            << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    } else {
        out << "define i32 @main()" << ctx.attributes << sp_suffix << " {\nentry:\n";
    }
    const auto status = emit_entry_call(ctx, out, entry_loc);
    emit_entry_report(ctx, result, status, out);
    out << "  ret i32 " << (module.result_main ? status : "0") << "\n}\n\n";
    if (!guarded) return;
    runtime.try_main = true;
    if (module.live_io) {
        runtime.live_set_args = true;
        out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n"
            << "  call void @salus_live_set_args(i32 %argc, ptr %argv)\n";
    } else {
        out << "define i32 @main()" << ctx.attributes << " {\nentry:\n";
    }
    out << "  %status = call i32 @salus_try_main(ptr " << kEntryThunk << ")\n";
    out << "  ret i32 %status\n}\n";
}

// spawn 대상 하나의 태스크 진입점: 런타임 소유 상자의 타입이 지정된 인자 셀을 풀고,
// 낮춘 대상을 새 루트 프레임으로 실행한다. 피호출자 프롤로그는
// 자신의 복사 배열 매개변수를 retain하며, 상자는 자신의 것을 유지한다.
void emit_task_callback(const Context& ctx, Index function, std::ostream& out) {
    if (function >= ctx.module.functions.size()) invalid("spawn target out of range");
    const Function& target = ctx.module.functions[function];
    if (target.parameters > target.slots.size()) invalid("function has more parameters than slots");
    const std::string result_type = llvm_type(target.result);
    out << "define internal " << result_type << ' ' << task_symbol(function) << "(ptr %args)"
        << ctx.attributes << " {\nentry:\n";
    std::string list = "i32 1";
    for (Index p = 0; p < target.parameters; ++p) {
        const Type type = target.slots[p];
        if (type == Type::Unit) invalid("unit parameter");
        const bool is_arc = type.kind == Type::Struct && type.shape < ctx.module.structures.size() &&
                            ctx.module.structures[type.shape].is_arc;
        if (ctx.module.owns(type) && !is_arc) invalid("move-only spawn parameter");
        ctx.runtime.args_cell = true;
        const std::string index = std::to_string(p);
        out << "  %c" << index << " = call ptr @salus_args_cell(ptr %args, i32 " << index << ")\n";
        if (is_arc) {
            ctx.runtime.arc = true;
            out << "  %raw" << index << " = load ptr, ptr %c" << index << '\n';
            out << "  %v" << index << " = call ptr @salus_arc_clone(ptr %raw" << index << ")\n";
        } else {
            out << "  %v" << index << " = load " << llvm_type(type) << ", ptr %c" << index << '\n';
        }
        list += ", " + llvm_type(type) + " %v" + index;
    }
    if (target.result == Type::I32) {
        out << "  %result = call i32 " << function_symbol(function) << '(' << list << ")\n  ret i32 %result\n";
    } else {
        out << "  call void " << function_symbol(function) << '(' << list << ")\n  ret void\n";
    }
    out << "}\n\n";
}

void emit_coro_task_callback(const Context& ctx, Index function, std::ostream& out) {
    if (function >= ctx.module.functions.size()) invalid("spawn target out of range");
    const Function& target = ctx.module.functions[function];
    if (target.parameters > target.slots.size()) invalid("function has more parameters than slots");
    out << "define internal ptr " << coro_task_symbol(function) << "(ptr %args)"
        << ctx.attributes << " {\nentry:\n";
    std::string list = "i32 1";
    for (Index p = 0; p < target.parameters; ++p) {
        const Type type = target.slots[p];
        if (type == Type::Unit) invalid("unit parameter");
        const bool is_arc = type.kind == Type::Struct && type.shape < ctx.module.structures.size() &&
                            ctx.module.structures[type.shape].is_arc;
        if (ctx.module.owns(type) && !is_arc) invalid("move-only spawn parameter");
        ctx.runtime.args_cell = true;
        const std::string index = std::to_string(p);
        out << "  %c" << index << " = call ptr @salus_args_cell(ptr %args, i32 " << index << ")\n";
        if (is_arc) {
            ctx.runtime.arc = true;
            out << "  %raw" << index << " = load ptr, ptr %c" << index << '\n';
            out << "  %v" << index << " = call ptr @salus_arc_clone(ptr %raw" << index << ")\n";
        } else {
            out << "  %v" << index << " = load " << llvm_type(type) << ", ptr %c" << index << '\n';
        }
        list += ", " + llvm_type(type) + " %v" + index;
    }
    out << "  %frame = call ptr " << coro_new_symbol(function) << '(' << list << ")\n"
        << "  ret ptr %frame\n}\n\n";
}

void emit_supervise_notify_callback(const Context& ctx, Index function, std::ostream& out) {
    if (function >= ctx.module.functions.size()) invalid("supervise notify target out of range");
    out << "define internal void @salus_notify_" << function << "(i32 %attempt)" << ctx.attributes << " {\nentry:\n";
    out << "  call void " << function_symbol(function) << "(i32 1, i32 %attempt)\n  ret void\n}\n\n";
}

std::string emit_coro_entry_helpers(const Context& ctx, std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    const Function& entry = module.functions[module.entry];
    const Type result = entry.result;
    out << "define internal ptr @salus.entry.coro_new()" << ctx.attributes << " {\nentry:\n"
        << "  %frame = call ptr " << coro_new_symbol(module.entry) << "(i32 1)\n"
        << "  ret ptr %frame\n}\n\n";

    out << "define internal i32 @salus.entry.coro_result(ptr %frame)" << ctx.attributes << " {\nentry:\n";
    if (result == Type::Unit) {
        out << "  ret i32 0\n}\n\n";
        return coro_poll_symbol(module.entry);
    }
    const std::string res_ty = ctx.unboxed.val_type(result);
    out << "  %slot = getelementptr inbounds " << coro_frame_type(module.entry) << ", ptr %frame, i32 0, i32 5\n";
    if (!ctx.unboxed.is_unboxed(result)) {
        out << "  %result = load " << res_ty << ", ptr %slot\n";
    }
    if (module.result_main) {
        if (ctx.unboxed.is_unboxed(result)) {
            out << "  %main.status = load i32, ptr %slot\n";
        } else {
            runtime.owned_cell = true;
            out << "  %is_null = icmp eq ptr %result, null\n"
                << "  br i1 %is_null, label %null_res, label %nonnull_res\n"
                << "null_res:\n  ret i32 0\n"
                << "nonnull_res:\n"
                << "  %main.tag = call ptr @salus_owned_cell(ptr %result, i32 0)\n"
                << "  %main.status = load i32, ptr %main.tag\n";
        }
    } else if (ctx.unboxed.is_unboxed(result) && result == Type::I32) {
        out << "  %result = load i32, ptr %slot\n";
    }
    if (ctx.unboxed.type_needs_drop(result)) {
        const std::string dsym = ctx.unboxed_uses.record_drop(ctx.unboxed, result);
        out << "  call void " << dsym << "(ptr %slot, i32 0)\n";
    } else if (module.owns(result) && !ctx.unboxed.is_unboxed(result)) {
        runtime.owned_drop = true;
        out << "  call void @salus_owned_drop(ptr %result, i32 0)\n";
    } else if (is_array(result) && !ctx.unboxed.is_unboxed(result)) {
        runtime.array_release = true;
        out << "  call void @salus_array_release(ptr %result)\n";
    } else if (ctx.dynamic_text && is_text_like(result)) {
        runtime.text_release = true;
        out << "  call void @salus_text_release(ptr %result)\n";
    }
    out << "  ret i32 " << (module.result_main ? "%main.status" : result == Type::I32 ? "%result" : "0") << "\n}\n\n";
    return coro_poll_symbol(module.entry);
}

// 스케줄러 구동 네이티브 진입점: 매개변수 없는 루트 썽크, 스케줄이 성공한 뒤에만
// 실행되는 선택적 결과 훅, 그리고 프로세스 인자와 스케줄링 옵션을
// salus_tasks_main으로 전달하는 @main으로 이루어진다.
void emit_tasks_main(const Context& ctx, const RunOptions& options, const std::string* recording, std::ostream& out) {
    const Module& module = ctx.module;
    const Function& entry = module.functions[module.entry];
    RuntimeUse& runtime = ctx.runtime;

    std::string result_hook = "null";
    if (module.result_main) {
        result_hook = "@salus.result.checked";
    } else if (options.result_trace != nullptr) {
        if (entry.result == Type::Unit) {
            runtime.result_unit = true;
            result_hook = std::string(kResultUnitShim);
        } else if (entry.result == Type::I32) {
            runtime.result_i32 = true;
            result_hook = "@salus_result_i32";
        } else {
            invalid("entry result must be unit or i32 to be traced");
        }
    }

    const std::string entry_poll = emit_coro_entry_helpers(ctx, out);
    out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes << " {\nentry:\n"
        << "  ret i32 0\n}\n\n";

    if (module.result_main) {
        out << "define internal void " << result_hook << "(i32 %status)" << ctx.attributes << " {\nentry:\n";
        emit_entry_report(ctx, options.result_trace != nullptr, "%status", out);
        out << "  ret void\n}\n\n";
    }

    if (options.result_trace != nullptr && entry.result == Type::Unit) {
        out << "define internal void " << kResultUnitShim << "(i32 %ignored)" << ctx.attributes << " {\nentry:\n";
        out << "  call void @salus_result_unit()\n";
        out << "  ret void\n}\n\n";
    }

    // 기록 틀을 넣은 모듈은 파일 수와 상관없이 경로 표와 두 적중 훅 자리를 받는 래퍼 하나를 쓴다.
    if (recording) {
        const std::string table = emit_source_table(ctx, out);
        if (ctx.hits) {
            if (ctx.located()) runtime.hit_at = true;
            else runtime.hit = true;
        }
        const std::string legacy = ctx.hits && !ctx.located() ? "@salus_hit" : "null";
        const std::string located = ctx.hits && ctx.located() ? "@salus_hit_at" : "null";
        const std::string path = options.choices
            ? "ptr " + ctx.pool.c_string(coop::format_schedule_path(options.choices->prefix())) : "ptr null";
        const std::string fingerprint = options.choices && options.fingerprint
            ? "ptr " + ctx.pool.c_string(options.fingerprint->encode()) : "ptr null";
        (module.result_main ? runtime.tasks_main_native_result : runtime.tasks_main_native) = true;
        runtime.coro_core = true;
        out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
        out << "  call void @salus_coro_register_entry(ptr @salus.entry.coro_new, ptr " << entry_poll
            << ", ptr @salus.entry.coro_result)\n";
        out << "  %status = call i32 @salus_tasks_main_native" << (module.result_main ? "_result" : "")
            << "(i32 %argc, ptr %argv, ptr " << kEntryThunk << ", "
            << table << ", " << position_args(entry.pos) << ", i32 " << schedule_order(options) << ", i32 "
            << (options.task_trace != nullptr ? 1 : 0) << ", ptr " << legacy << ", ptr " << located << ", ptr "
            << result_hook << ", " << path << ", " << fingerprint << ", "
            << template_args(ctx, *recording) << ")\n";
        out << "  ret i32 %status\n}\n";
        return;
    }
    if (module.result_main) {
        const std::string table = emit_source_table(ctx, out);
        if (ctx.hits) {
            if (ctx.located()) runtime.hit_at = true;
            else runtime.hit = true;
        }
        const std::string legacy = ctx.hits && !ctx.located() ? "@salus_hit" : "null";
        const std::string located = ctx.hits && ctx.located() ? "@salus_hit_at" : "null";
        const std::string path = options.choices
            ? "ptr " + ctx.pool.c_string(coop::format_schedule_path(options.choices->prefix())) : "ptr null";
        const std::string fingerprint = options.choices && options.fingerprint
            ? "ptr " + ctx.pool.c_string(options.fingerprint->encode()) : "ptr null";
        if (ctx.release) {
            runtime.tasks_main_result_release = true;
        } else {
            runtime.tasks_main_result = true;
        }
        runtime.coro_core = true;
        out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
        if (module.live_io) {
            runtime.live_task_options = true;
            out << "  %option_ok = call i32 @salus_live_task_options(i32 %argc, ptr %argv)\n"
                << "  %allowed = icmp ne i32 %option_ok, 0\n"
                << "  br i1 %allowed, label %run, label %refused\n"
                << "refused:\n  ret i32 2\nrun:\n";
        }
        if (ctx.release && ctx.anti_attach) {
            runtime.release_harden_anti_attach = true;
            out << "  call void @salus_release_harden_anti_attach()\n";
        }
        out << "  call void @salus_coro_register_entry(ptr @salus.entry.coro_new, ptr " << entry_poll
            << ", ptr @salus.entry.coro_result)\n";
        out << "  %status = call i32 "
            << (ctx.release ? "@salus_tasks_main_result_release" : "@salus_tasks_main_result")
            << "(i32 %argc, ptr %argv, ptr " << kEntryThunk
            << ", " << table << ", " << position_args(entry.pos) << ", i32 " << schedule_order(options) << ", i32 "
            << (options.task_trace != nullptr ? 1 : 0) << ", ptr " << legacy << ", ptr " << located << ", ptr "
            << result_hook << ", " << path << ", " << fingerprint << ")\n";
        out << "  ret i32 %status\n}\n";
        return;
    }

    std::string hit_hook = "null";
    if (ctx.hits && ctx.located()) {
        runtime.hit_at = true;
        hit_hook = "@salus_hit_at";
    } else if (ctx.hits) {
        runtime.hit = true;
        hit_hook = "@salus_hit";
    }
    const int order = options.child_first ? 1 : options.newest_first ? 2 : 0;
    const int trace = options.task_trace != nullptr ? 1 : 0;
    std::string wrapper = "@salus_tasks_main";
    std::string path_arg;
    std::string source_arg = "ptr " + ctx.pool.c_string(ctx.source_of({1, 1, 0}));
    if (ctx.located()) {
        // 다중 파일 모듈은 연결 순서의 경로 표를 넘기고, 세 래퍼 대신 경로·지문이 null일 수 있는 래퍼 하나를 쓴다.
        out << "@salus.sources = private unnamed_addr constant [" << module.sources.size() << " x ptr] [";
        for (std::size_t i = 0; i < module.sources.size(); ++i)
            out << (i ? ", " : "") << "ptr " << ctx.pool.c_string(ctx.source_of({1, 1, static_cast<std::uint32_t>(i)}));
        out << "]\n\n";
        source_arg = "ptr @salus.sources, i32 " + std::to_string(module.sources.size());
        // --trace-mir는 적중 훅의 모양이 다르므로(salus_hit_at) 같은 인수의 별도 래퍼를 쓴다.
        if (ctx.hits) {
            wrapper += "_located";
            runtime.tasks_main_located = true;
        } else {
            wrapper += "_sources";
            runtime.tasks_main_sources = true;
        }
        const std::string path = options.choices
            ? "ptr " + ctx.pool.c_string(coop::format_schedule_path(options.choices->prefix())) : "ptr null";
        const std::string fingerprint = options.choices && options.fingerprint
            ? "ptr " + ctx.pool.c_string(options.fingerprint->encode()) : "ptr null";
        path_arg = ", " + path + ", " + fingerprint;
    } else if (options.choices) {
        path_arg = ", ptr " + ctx.pool.c_string(coop::format_schedule_path(options.choices->prefix()));
        if (options.fingerprint) {
            wrapper += "_pinned";
            path_arg += ", ptr " + ctx.pool.c_string(options.fingerprint->encode());
            runtime.tasks_main_pinned = true;
        } else {
            wrapper += "_path";
            runtime.tasks_main_path = true;
        }
    } else {
        runtime.tasks_main = true;
    }
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
    if (module.live_io) {
        runtime.live_task_options = true;
        out << "  %option_ok = call i32 @salus_live_task_options(i32 %argc, ptr %argv)\n"
            << "  %allowed = icmp ne i32 %option_ok, 0\n"
            << "  br i1 %allowed, label %run, label %refused\n"
            << "refused:\n  ret i32 2\nrun:\n";
    }
    runtime.coro_core = true;
    if (ctx.release) {
        runtime.release_harden = true;
        out << "  call void @salus_release_harden()\n";
        if (ctx.anti_attach) {
            runtime.release_harden_anti_attach = true;
            out << "  call void @salus_release_harden_anti_attach()\n";
        }
    }
    out << "  call void @salus_coro_register_entry(ptr @salus.entry.coro_new, ptr " << entry_poll
        << ", ptr @salus.entry.coro_result)\n";
    out << "  %status = call i32 " << wrapper << "(i32 %argc, ptr %argv, ptr " << kEntryThunk << ", "
        << source_arg << ", " << position_args(entry.pos) << ", i32 " << order << ", i32 "
        << trace << ", ptr " << hit_hook << ", ptr " << result_hook << path_arg << ")\n";
    out << "  ret i32 %status\n}\n";
}

} // namespace

void emit_llvm(const Module& module, const std::string& source, std::ostream& ir, bool hits,
               const RunOptions& options, bool sanitize_native, const NativeRecording* recording,
               const std::string& target_triple, bool release, bool anti_attach) {
    validate_target_triple(target_triple);
    verify_entry_or_throw(module);

    std::vector<bool> emit_fn(module.functions.size(), true);
    if (release) {
        emit_fn.assign(module.functions.size(), false);
        std::vector<bool> is_dtor_fn(module.functions.size(), false);
        for (const StructShape& shape : module.structures) {
            if (shape.destructor != none && shape.destructor < module.functions.size()) {
                is_dtor_fn[shape.destructor] = true;
            }
        }
        std::vector<Index> work;
        auto mark_fn = [&](Index idx) {
            if (idx < module.functions.size() && !module.functions[idx].is_test_only && !emit_fn[idx]) {
                emit_fn[idx] = true;
                work.push_back(idx);
            }
        };
        std::vector<bool> visited_shape(module.structures.size(), false);
        std::vector<bool> visited_array(module.arrays.size(), false);
        auto mark_shape = [&](auto& self_shape, auto& self_array, Index sid) -> void {
            if (sid >= module.structures.size() || visited_shape[sid]) return;
            visited_shape[sid] = true;
            const StructShape& sh = module.structures[sid];
            if (sh.destructor != none) mark_fn(sh.destructor);
            auto walk_ty = [&](const Type& ty) {
                if (ty.kind == Type::Struct && ty.shape != none) self_shape(self_shape, self_array, ty.shape);
                else if (ty.kind == Type::Array && ty.shape != none) self_array(self_array, self_shape, ty.shape);
            };
            for (const Type& fty : sh.fields) walk_ty(fty);
            if (sh.vector_element) walk_ty(*sh.vector_element);
            if (sh.sync_payload) walk_ty(*sh.sync_payload);
            for (const auto& v : sh.variants) {
                for (const Type& vty : v) walk_ty(vty);
            }
        };
        auto mark_array = [&](auto& self_array, auto& self_shape, Index aid) -> void {
            if (aid >= module.arrays.size() || visited_array[aid]) return;
            visited_array[aid] = true;
            const Type& elem = module.arrays[aid].element;
            if (elem.kind == Type::Struct && elem.shape != none) self_shape(self_shape, self_array, elem.shape);
            else if (elem.kind == Type::Array && elem.shape != none) self_array(self_array, self_shape, elem.shape);
        };
        auto walk_type = [&](const Type& ty) {
            if (ty.kind == Type::Struct && ty.shape != none) mark_shape(mark_shape, mark_array, ty.shape);
            else if (ty.kind == Type::Array && ty.shape != none) mark_array(mark_array, mark_shape, ty.shape);
        };
        mark_fn(module.entry);
        for (Index i = 0; i < module.functions.size(); ++i) {
            const Function& fn = module.functions[i];
            if (!fn.is_test_only && !fn.block_local && !fn.method_specialization && !is_dtor_fn[i]) {
                mark_fn(i);
            }
        }
        for (std::size_t q = 0; q < work.size(); ++q) {
            const Function& fn = module.functions[work[q]];
            walk_type(fn.result);
            for (const Type& sty : fn.slots) walk_type(sty);
            for (const Instruction& ins : fn.code) {
                if (ins.op == Op::Call || ins.op == Op::FnRef || ins.op == Op::Spawn || ins.op == Op::SpawnJob ||
                    ins.op == Op::Supervise) {
                    mark_fn(ins.target);
                    if (ins.op == Op::Supervise) mark_fn(ins.secondary_target);
                }
                if (ins.op == Op::MakeStruct && ins.target != none) {
                    mark_shape(mark_shape, mark_array, ins.target);
                }
            }
        }
    }

    ConstantPool pool;
    RuntimeUse runtime;
    runtime.located = !module.sources.empty();
    bool dynamic_text = false;
    bool explicit_nonfinite = false;
    std::set<Index> spawn_targets;
    std::set<Index> notify_targets;
    std::vector<Index> job_targets;
    for (Index index = 0; index < module.functions.size(); ++index) {
        if (!emit_fn[index]) continue;
        const Function& function = module.functions[index];
        for (const Instruction& ins : function.code) {
            if (ins.op == Op::ExplicitNonfinite) explicit_nonfinite = true;
            if (ins.op == Op::Spawn || ins.op == Op::SpawnJob || ins.op == Op::Supervise) spawn_targets.insert(ins.target);
            if (ins.op == Op::Supervise) notify_targets.insert(ins.secondary_target);
            if (ins.op == Op::SpawnJob) job_targets.push_back(ins.target);
            // 소유된 동적 텍스트를 생성하는 모든 생산자는 계수 텍스트 슬롯을 활성화한다.
            if (ins.op == Op::Format || ins.op == Op::ReadLine || ins.op == Op::TextField ||
                ins.op == Op::TextTrim || ins.op == Op::TextReplace || ins.op == Op::TextSlice ||
                ins.op == Op::PatientIdNew ||
                (ins.op == Op::ExternCall && ins.dst != none && function.slots.at(ins.dst) == Type::Text) ||
                (ins.op == Op::LiveIo && ins.dst != none && function.slots.at(ins.dst) == Type::Text))
                dynamic_text = true;
        }
    }
    const UnboxedInfo unboxed = compute_unboxed_info(module, false, dynamic_text, hits);
    const bool owning = module.live_io || unboxed.has_boxed_struct || unboxed.has_unboxed_drop ||
                        module.tasks || dynamic_text;
    const std::set<Index> job_target_set(job_targets.begin(), job_targets.end());
    const auto ahead = ahead_kernels(module, std::move(job_targets));
    std::vector<bool> suspendable;
    std::vector<bool> needs_sync;
    analyze_coroutines(module, false, suspendable, needs_sync);
    const bool self_contained = recording && recording->self_contained;
    // 무런타임 실행 파일은 외부에서 f64 값을 받고 들어오는 경로가 없다. 명시
    // 비유한 값도 없으면 항등 변환은 실패하지 않으므로 종전처럼 진단 호출을 생성하지 않는다.
    std::optional<DwarfBuilder> dwarf;
    if (!release) dwarf.emplace(source);
    const bool use_c_abi_ext = target_uses_c_abi_ext(target_triple);
    const UnboxedDropUse unboxed_uses;
    const Context context{module, source, hits, owning, dynamic_text, pool, runtime, ahead, suspendable, unboxed,
                          unboxed_uses, sanitize_native ? " sanitize_address" : "", false,
                          self_contained && !explicit_nonfinite, release, release && anti_attach,
                          dwarf ? &*dwarf : nullptr, use_c_abi_ext};

    std::ostringstream frame_types;
    std::ostringstream body;
    for (Index index = 0; index < module.functions.size(); ++index) {
        if (!emit_fn[index]) continue;
        if (!module.tasks || needs_sync[index]) {
            FunctionEmitter(context, index, body).emit();
        }
        if (module.tasks && suspendable[index]) {
            FunctionEmitter(context, index, body, &frame_types).emit_coroutine();
        }
    }
    bool has_destructor = false;
    for (const StructShape& shape : module.structures) {
        if (shape.destructor == none || !emit_fn[shape.destructor]) continue;
        emit_destructor_callback(context, shape.destructor, body);
        has_destructor = true;
    }
    const Type entry_result = module.functions[module.entry].result;
    if (unboxed.type_needs_drop(entry_result)) {
        (void)unboxed_uses.record_drop(unboxed, entry_result);
    }
    emit_unboxed_drop_helpers(context, body);
    if (hits && has_destructor) emit_drop_hit(context, body);
    for (Index target : job_target_set) {
        emit_task_callback(context, target, body);
    }
    if (module.tasks) {
        for (Index target : spawn_targets) {
            emit_coro_task_callback(context, target, body);
        }
    }
    for (Index target : notify_targets) {
        emit_supervise_notify_callback(context, target, body);
    }
    if (self_contained) {
        // 아무것도 쓰기 전에 거부하므로 표준 출력에는 일부 IR도 남지 않는다.
        if (module.tasks || options.result_trace || runtime.needs_runtime())
            throw NoSalusRuntime("--no-salus-runtime: this program calls the Salus runtime; link the ordinary "
                                 "emit-llvm output with libsalus_rt.a or use salus build");
        emit_self_contained_main(context, body);
    } else if (module.tasks) {
        RunOptions effective_options = options;
        if (release) {
            effective_options.result_trace = nullptr;
            effective_options.task_trace = nullptr;
        }
        emit_tasks_main(context, effective_options,
                        (!release && recording && !module.live_io) ? &recording->template_bytes : nullptr, body);
    } else if (release) {
        emit_release_main(context, false, body);
    } else if (recording) {
        emit_recordable_main(context, options.result_trace != nullptr, options,
                             module.live_io ? std::string{} : recording->template_bytes, body);
    } else {
        emit_main(context, options.result_trace != nullptr, body);
    }

    ir << "; Salus MIR module\n";
    if (!target_triple.empty()) ir << "target triple = \"" << target_triple << "\"\n";
    ir << "\n";
    pool.emit(ir);
    runtime.emit(ir);
    for (const auto& ext : module.externs) {
        if (ext.name == "salus_rt_audit_write_checkpoint_secret" ||
            ext.name == "salus_rt_audit_verify_with_checkpoint_secret") {
            continue;
        }
        if (runtime.audit_checkpoint_c &&
            (ext.name == "salus_rt_audit_write_checkpoint" ||
             ext.name == "salus_rt_audit_verify_with_checkpoint")) {
            continue;
        }
        ir << "declare "
           << (ext.result == Type::Unit ? std::string("void")
               : ext.result == Type::Text ? std::string("ptr")
               : (c_abi_ret_prefix(ext.result, use_c_abi_ext) + llvm_type(ext.result)))
           << " @" << ext.name << '(';
        for (std::size_t i = 0; i < ext.params.size(); ++i) {
            if (i > 0) ir << ", ";
            const bool borrowed = i < ext.param_borrowed.size() && ext.param_borrowed[i];
            ir << ((ext.params[i] == Type::Text || borrowed)
                       ? std::string("ptr")
                       : (llvm_type(ext.params[i]) + c_abi_param_suffix(ext.params[i], use_c_abi_ext)));
        }
        ir << ")\n";
    }
    if (!module.externs.empty()) ir << '\n';
    if (!frame_types.view().empty()) ir << frame_types.view() << '\n';
    ir << body.view();
    if (std::ranges::any_of(module.functions, [](const Function& f) { return f.class_c_no_alloc; })) {
        ir << "attributes #0 = { \"warn-stack-size\"=\"8192\" }\n";
    }
    if (dwarf) dwarf->emit(ir);
}

static void emit_repl_runtime_bridges(std::ostream& ir, std::string_view sanitize) {
    struct Bridge {
        std::string_view symbol, result, parameters;
        bool host_context = false;
    };
    // NativeReplLibrary가 타입을 붙여 set_runtime을 부르는 순서와 같다.
    constexpr Bridge bridges[] = {
        {"salus_repl_text_literal", "ptr", "ptr %bytes, i64 %size"},
        {"salus_text_retain", "void", "ptr %text"},
        {"salus_text_release", "void", "ptr %text"},
        {"salus_format_new", "ptr", ""},
        {"salus_format_append", "void", "ptr %out, i32 %kind, ptr %slot, ptr %label, i64 %size"},
        {"salus_text_equal", "i32", "ptr %a, i64 %an, ptr %b, i64 %bn"},
        {"salus_read_line", "ptr", "", true},
        {"salus_text_field", "ptr", "ptr %value, ptr %separator, i32 %index"},
        {"salus_text_field_count", "i32", "ptr %value, ptr %separator"},
        {"salus_text_byte_len", "i32", "ptr %value"},
        {"salus_text_contains_only", "i32", "ptr %value, ptr %alphabet"},
        {"salus_text_parse_int_ok", "i32", "ptr %value, i32 %kind"},
        {"salus_text_valid_code", "i32", "ptr %value, i32 %system"},
        {"salus_text_parse_int_value", "i64", "ptr %value, i32 %kind"},
        {"salus_hypot3", "double", "double %x, double %y, double %z"},
        {"salus_array_new", "ptr", "i32 %count, i32 %element"},
        {"salus_array_at", "ptr", "ptr %array, i32 %index"},
        {"salus_array_retain", "void", "ptr %array"},
        {"salus_array_release", "void", "ptr %array"},
        {"salus_array_for_write", "ptr", "ptr %array, i32 %length, i32 %reuse"},
        {"salus_array_slice_data", "ptr", "ptr %array, i32 %offset, i32 %length"},
        {"salus_array_slice_stride", "i32", "ptr %array"},
        {"salus_repl_owned_new", "ptr", "i32 %count, i32 %file, ptr %name, i32 %line, i32 %column"},
        {"salus_owned_cell", "ptr", "ptr %object, i32 %field"},
        {"salus_owned_tag", "void", "ptr %object, i32 %field, i32 %kind"},
        {"salus_object_slice_data", "ptr", "ptr %object, i32 %offset, i32 %length"},
        {"salus_object_slice_stride", "i32", ""},
        {"salus_repl_owned_drop", "void", "ptr %object, i32 %depth, i32 %unwind", true},
        {"salus_check_call", "void", "i32 %depth, ptr %name, ptr %source, i32 %line, i32 %col", true},
        {"salus_vector_len", "i32", "ptr %object"},
        {"salus_vector_append", "ptr", "ptr %object, i32 %kind"},
        {"salus_vector_erase", "void", "ptr %object, i32 %index"},
        {"salus_vector_swap_erase", "void", "ptr %object, i32 %index"},
        {"salus_vector_retain_keep", "void", "ptr %object, i32 %index"},
        {"salus_vector_retain_reject", "void", "ptr %object, i32 %index"},
        {"salus_vector_retain_finish", "void", "ptr %object"},
        {"salus_arc_wrap", "ptr", "ptr %box"},
        {"salus_arc_clone", "ptr", "ptr %source"},
        {"salus_arc_borrow", "ptr", "ptr %source"},
        {"salus_audit_validate_phi_reason", "ptr", "ptr %data, i64 %size"},
        {"salus_secret_from_text", "ptr", "ptr %text, i32 %wipe"},
        {"salus_secret_from_bytes", "ptr", "ptr %bytes"},
        {"salus_secret_from_u8_array", "ptr", "ptr %arr, i32 %len"},
        {"salus_secret_from_raw", "ptr", "ptr %buf, i64 %len"},
        {"salus_secret_ct_eq", "i32", "ptr %a, ptr %b"},
        {"salus_secret_byte_len", "i32", "ptr %s"},
        {"salus_secret_try_mlock", "i32", "ptr %s"},
        {"salus_patient_id_normalize", "ptr", "ptr %raw"},
        {"salus_patient_id_ct_eq", "i32", "ptr %a, ptr %b"},
        {"salus_patient_id_is_empty", "i32", "ptr %a"},
    };
    for (const auto& bridge : bridges) ir << '@' << bridge.symbol << ".host = internal global ptr null\n";
    ir << "\ndefine void @salus_repl_set_runtime(";
    for (std::size_t i = 0; i < std::size(bridges); ++i) ir << (i ? ", " : "") << "ptr %p" << i;
    ir << ')' << sanitize << " {\n";
    for (std::size_t i = 0; i < std::size(bridges); ++i)
        ir << "  store ptr %p" << i << ", ptr @" << bridges[i].symbol << ".host\n";
    ir << "  ret void\n}\n\n";
    for (const auto& bridge : bridges) {
        ir << "define internal " << bridge.result << " @" << bridge.symbol << '(' << bridge.parameters << ')'
           << sanitize << " uwtable {\n"
              "  %callback = load ptr, ptr @" << bridge.symbol << ".host\n";
        if (bridge.host_context) ir << "  %context = load ptr, ptr @salus_repl_context\n";
        ir << (bridge.result == "void" ? "  call " : "  %result = call ") << bridge.result << " %callback(";
        if (bridge.host_context) ir << "ptr %context" << (bridge.parameters.empty() ? "" : ", ");
        ir << bridge.parameters << ")\n"
           << "  ret " << bridge.result << (bridge.result == "void" ? "" : " %result") << "\n}\n\n";
    }
}

void emit_repl_llvm(const Module& module, std::ostream& ir, bool sanitize_native, bool cell) {
    if (module.live_io) throw std::runtime_error("binary I/O is unavailable in the REPL");
    if (module.tasks) throw std::runtime_error("native REPL requires synchronous modules");
    verify_repl_entry_or_throw(module, cell);
    ConstantPool pool;
    RuntimeUse runtime;
    const std::vector<bool> ahead(module.functions.size());
    const std::vector<bool> suspendable(module.functions.size());
    const std::string_view entry = cell ? "cell" :
        module.sources.empty() ? "module" : std::string_view(module.sources.front());
    // 문자열 리터럴만 있는 판에서도 네이티브 문자열의 소유권과 언와인드 경로를 사용한다.
    const std::string_view sanitize = sanitize_native ? " sanitize_address" : "";
    const UnboxedInfo unboxed = compute_unboxed_info(module, true, true, false);
    const UnboxedDropUse unboxed_uses;
    const Context context{module, entry, false, true, true, pool, runtime, ahead, suspendable, unboxed,
                          unboxed_uses, sanitize_native ? " sanitize_address uwtable" : " uwtable", true, false, false,
                          false, nullptr, target_uses_c_abi_ext("")};
    std::ostringstream body;
    const auto value_type = [&](Type type) {
        while (is_array(type)) type = shape_of(module, type).element;
        return type == Type::I32 || type == Type::Bool || is_text_like(type) || type == Type::F64 ||
               is_point(type) || is_affine(type) || type.kind == Type::Struct;
    };
    const auto local_slot_type = [&](Type type) {
        if (type.kind == Type::Slice) {
            if (type.shape >= module.slices.size()) return false;
            type = module.slices[type.shape].element;
        }
        while (is_array(type)) type = shape_of(module, type).element;
        return value_type(type) || type == Type::Unit || type == Type::Range || type == Type::F32;
    };
    for (Index index = 0; index < module.functions.size(); ++index) {
        const auto& fn = module.functions[index];
        if (cell && index > 0 && fn.code.empty()) continue;
        if (fn.parameters > fn.slots.size()) invalid("function has more parameters than slots");
        if ((fn.result != Type::Unit && !value_type(fn.result)) ||
            !std::all_of(fn.slots.begin(), fn.slots.begin() + fn.parameters, value_type))
            throw std::runtime_error("unsupported native REPL parameter or result type");
        if (!std::all_of(fn.slots.begin(), fn.slots.end(), local_slot_type))
            throw std::runtime_error("unsupported native REPL function value type");
        for (const auto& ins : fn.code) {
            if (ins.op != Op::Print) continue;
            const auto type = fn.slots.at(ins.args.at(0));
            if (!value_type(type) || is_array(type) || module.owns(type) || type == Type::Phi || type == Type::PatientId)
                throw std::runtime_error("native REPL output requires an unprotected displayable value");
        }
        FunctionEmitter(context, index, body).emit();
        if (fn.name.starts_with('~')) {
            emit_destructor_callback(context, index, body);
            continue;
        }
        if (cell && index > 0) continue;
        body << "define void @salus_repl_call_" << index << "(i32 %depth, ptr %args, ptr %out)" << sanitize
             << " uwtable {\nentry:\n";
        std::string arguments = "i32 %depth";
        if (cell && !module.repl_binding_outputs.empty()) arguments += ", ptr %out";
        for (Index p = 0; p < fn.parameters; ++p) {
            const Type type = fn.slots[p];
            const bool owned = module.owns(type);
            body << "  %addr" << p << " = getelementptr %salus.repl.value, ptr %args, i64 " << p << ", i32 "
                 << (owned ? repl_owner_field : repl_value_field(module, type)) << '\n'
                 << "  %arg" << p << " = load " << repl_value_type(type) << ", ptr %addr" << p << '\n';
            if (owned) {
                // 객체 인수는 슬롯의 주소로 받는다. 래퍼 진입에서 소유 매개변수만 그 슬롯을 비운다.
                body << "  %object" << p << " = load ptr, ptr %arg" << p << '\n';
                if (std::find(fn.owners.begin(), fn.owners.end(), p) != fn.owners.end())
                    body << "  store ptr null, ptr %arg" << p << '\n';
                arguments += ", ptr %object" + std::to_string(p);
            } else if (repl_widen_bit(type)) {
                body << "  %bit" << p << " = trunc i32 %arg" << p << " to i1\n";
                arguments += ", i1 %bit" + std::to_string(p);
            } else arguments += ", " + llvm_type(type) + " %arg" + std::to_string(p);
        }
        body << (fn.result == Type::Unit ? "  call " : "  %result = call ") << llvm_type(fn.result) << ' '
             << function_symbol(index) << '(' << arguments << ")\n";
        if (fn.result != Type::Unit) {
            body << "  %field = getelementptr %salus.repl.value, ptr %out, i64 0, i32 "
                 << repl_value_field(module, fn.result) << '\n';
            if (repl_widen_bit(fn.result))
                body << "  %encoded = zext i1 %result to i32\n  store i32 %encoded, ptr %field\n";
            else body << "  store " << llvm_type(fn.result) << " %result, ptr %field\n";
        }
        body << "  ret void\n}\n\n";
    }
    const bool needs_panic = std::exchange(runtime.fail, false);
    const bool write_i32 = std::exchange(runtime.write_i32, false);
    const bool write_i32_quantity = std::exchange(runtime.write_i32_quantity, false);
    const bool write_f64 = std::exchange(runtime.write_f64, false);
    const bool write_quantity = std::exchange(runtime.write_quantity, false);
    const bool write_bool = std::exchange(runtime.write_bool, false);
    const bool write_text = std::exchange(runtime.write_text, false);
    const bool write_point = std::exchange(runtime.write_point, false);
    const bool audit = std::exchange(runtime.audit, false);
    runtime.audit_validate = false;
    runtime.hypot3 = false;
    runtime.text_retain = runtime.text_release = runtime.format_new = runtime.format_append = false;
    runtime.text_equal = runtime.read_line = false;
    runtime.text_field = runtime.text_field_count = runtime.text_byte_len = runtime.text_contains_only = false;
    runtime.text_parse_int_ok = runtime.text_parse_int_value = runtime.text_valid_code = false;
    runtime.array_new = runtime.array_at = runtime.array_retain = runtime.array_release = runtime.array_for_write =
        runtime.array_slice = false;
    runtime.owned_new = runtime.owned_cell = runtime.owned_tag = runtime.owned_drop = runtime.object_slice =
        runtime.check_call = false;
    runtime.arc = false;
    runtime.vector_len = runtime.vector_append = runtime.vector_erase = runtime.vector_swap_erase =
        runtime.vector_retain = false;
    runtime.secret_ops = false;
    runtime.patient_id_ops = false;
    if (runtime.needs_runtime())
        throw std::runtime_error("native REPL module requires unsupported runtime operations");

    ir << "%salus.repl.value = type { i32, ptr, double, " << kPointType << ", ptr, ptr, ptr }\n\n";
#if defined(__APPLE__)
    // ASan 전역 메타데이터와 보호 영역은 유지하되, 모아 둔 바이트는 데이터 세그먼트에 둔다.
    // Darwin이 자동으로 만드는 __TEXT,__asan_cstring 배치는 dylib 리로드에 실패할 수 있다.
    pool.emit(ir, sanitize_native ? ", section \"__DATA_CONST,__salus_const\"" : "");
    // 상수만 있는 셀은 최적화 뒤 전역 값이 없을 수 있다. 실제 디스패치 문맥을 유지해
    // ASan 패스가 공유 이미지의 등록 플래그를 생성하게 한다.
    if (sanitize_native)
        ir << "@llvm.compiler.used = appending global [1 x ptr] [ptr @salus_repl_context], section \"llvm.metadata\"\n";
#else
    pool.emit(ir);
#endif
    runtime.emit(ir);
    ir << "@salus_repl_panic = internal global ptr null\n\n"
          "@salus_repl_dispatch = internal global ptr null\n"
          "@salus_repl_context = internal global ptr null\n\n"
          "@salus_repl_output = internal global ptr null\n\n"
          "define void @salus_repl_set_dispatch(ptr %context, ptr %handler)" << sanitize << " {\n"
          "  store ptr %context, ptr @salus_repl_context\n"
          "  store ptr %handler, ptr @salus_repl_dispatch\n  ret void\n}\n\n"
          "define void @salus_repl_set_output(ptr %handler)" << sanitize << " {\n"
          "  store ptr %handler, ptr @salus_repl_output\n  ret void\n}\n\n"
          "define void @salus_repl_set_panic(ptr %handler)" << sanitize << " {\n"
          "  store ptr %handler, ptr @salus_repl_panic\n  ret void\n}\n\n";
    if (needs_panic)
        ir << "define internal void @salus_fail(ptr %source, i32 %line, i32 %col, ptr %message)"
           << sanitize << " cold noreturn uwtable {\n"
              "  %handler = load ptr, ptr @salus_repl_panic\n"
              "  %context = load ptr, ptr @salus_repl_context\n"
              "  call void %handler(ptr %context, ptr %source, i32 %line, i32 %col, ptr %message)\n  unreachable\n}\n\n";
    const auto writer = [&](std::string_view signature, NativeReplOutput type, std::string_view args) {
        ir << "define internal void @salus_write_" << signature << sanitize << " uwtable {\n"
              "  %handler = load ptr, ptr @salus_repl_output\n"
              "  %context = load ptr, ptr @salus_repl_context\n"
              "  call void %handler(ptr %context, i32 " << static_cast<std::int32_t>(type) << ", " << args << ")\n"
              "  ret void\n}\n\n";
    };
    if (write_i32) writer("i32(i32 %value)", NativeReplOutput::I32, "i32 %value, ptr null, i64 0, double 0.0, double 0.0, double 0.0");
    if (write_i32_quantity)
        writer("i32_quantity(i32 %value, ptr %unit, i64 %size)", NativeReplOutput::I32,
               "i32 %value, ptr %unit, i64 %size, double 0.0, double 0.0, double 0.0");
    if (write_f64) writer("f64(double %value)", NativeReplOutput::F64, "i32 0, ptr null, i64 0, double %value, double 0.0, double 0.0");
    if (write_quantity)
        writer("quantity(double %value, ptr %unit, i64 %size)", NativeReplOutput::F64,
               "i32 0, ptr %unit, i64 %size, double %value, double 0.0, double 0.0");
    if (write_bool) writer("bool(i32 %value)", NativeReplOutput::Bool, "i32 %value, ptr null, i64 0, double 0.0, double 0.0, double 0.0");
    if (write_text) writer("text(ptr %data, i64 %size)", NativeReplOutput::Text, "i32 0, ptr %data, i64 %size, double 0.0, double 0.0, double 0.0");
    if (write_point)
        writer("point(double %x, double %y, double %z, ptr %label, i64 %size)", NativeReplOutput::Point,
               "i32 0, ptr %label, i64 %size, double %x, double %y, double %z");
    if (audit)
        writer("audit()", NativeReplOutput::Audit, "i32 0, ptr null, i64 0, double 0.0, double 0.0, double 0.0");
    emit_repl_runtime_bridges(ir, sanitize);
    ir << body.str();
}

} // namespace salus::mir
