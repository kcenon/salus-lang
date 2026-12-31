#include "mir_llvm_internal.hpp"
#include "mir_verify.hpp"
#include "live_io.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "schedule_path.hpp"
#include "replay_fingerprint.hpp"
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

namespace salus::mir::llvm_codegen {

using namespace llvm_detail;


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


void FunctionEmitter::emit() {
    emit_impl(false);
}

void FunctionEmitter::emit_coroutine() {
    emit_impl(true);
}

void FunctionEmitter::emit_impl(bool as_coroutine) {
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

void FunctionEmitter::emit_sync_prologue() {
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

void FunctionEmitter::emit_coro_frame_and_ctor() {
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

std::string FunctionEmitter::coro_position(Position pos) const {
    return "i32 " + std::to_string(ctx_.file_of(pos)) + ", " + position_args(pos);
}

std::string FunctionEmitter::coro_suspend_req(const std::string& result_type, std::string_view req_symbol,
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

void FunctionEmitter::coro_task_req(const Instruction& ins, const char* req_symbol, bool& used, Type result,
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

void FunctionEmitter::task_call(const Instruction& ins, const char* callee, Type result,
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

void FunctionEmitter::poll_jump(const Instruction& ins) {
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

void FunctionEmitter::cancel_return(const Instruction& ins) {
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

void FunctionEmitter::spawn(const Instruction& ins) {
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
        const bool borrowed_param = !job && owns_type(type) && !has_owner_param(callee, k);
        if (owns_type(type) && !borrowed_param && !is_arc_type(ctx_.module, type)) invalid("move-only spawn parameter");
    }
    const std::string scope_value = load(scope);
    ctx_.runtime.args_new = true;
    const std::string box = throwing_call("ptr", "@salus_args_new", "i32 " + std::to_string(callee.parameters));
    for (std::size_t k = 0; k < callee.parameters; ++k) {
        const Type type = callee.slots[k];
        const std::string index = std::to_string(k);
        if (is_unboxed_param_borrowed(callee, k)) {
            ctx_.runtime.args_cell = true;
            const std::string addr = unboxed_ptr(ins.args[k + 1]);
            const std::string cell = temp();
            line(cell + " = call ptr @salus_args_cell(ptr " + box + ", i32 " + index + ")");
            line("store ptr " + addr + ", ptr " + cell);
        } else if (ctx_.unboxed.is_unboxed(type)) {
            ctx_.runtime.args_cell = true;
            const std::string value = load_unboxed_val(ins.args[k + 1]);
            const std::string cell = temp();
            line(cell + " = call ptr @salus_args_cell(ptr " + box + ", i32 " + index + ")");
            line("store " + val_llvm_type(type) + ' ' + value + ", ptr " + cell);
        } else {
            const std::string value = load(ins.args[k + 1]);
            if (is_copy_array(type)) {
                ctx_.runtime.args_keep_array = true;
                line("call void @salus_args_keep_array(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else if (is_counted_text(type)) {
                ctx_.runtime.args_keep_text = true;
                line("call void @salus_args_keep_text(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else if (is_arc_type(ctx_.module, type) && has_owner_param(callee, k)) {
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

void FunctionEmitter::supervise(const Instruction& ins) {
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

void FunctionEmitter::emit_channel_send(const Instruction& ins) {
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

void FunctionEmitter::emit_channel_recv(const Instruction& ins) {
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

void FunctionEmitter::emit_sync_new(const Instruction& ins) {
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

void FunctionEmitter::emit_sync_acquire(const Instruction& ins) {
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

void FunctionEmitter::emit_guard_op(const Instruction& ins) {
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
        const bool owner_param = FunctionEmitter::has_owner_param(target, p);
        const bool borrowed_owned = ctx.module.owns(type) && !owner_param;
        const bool is_owned_arc = type.kind == Type::Struct && type.shape < ctx.module.structures.size() &&
                                  ctx.module.structures[type.shape].is_arc && owner_param;
        if (ctx.module.owns(type) && !borrowed_owned && !is_owned_arc) invalid("move-only spawn parameter");
        const std::string param_ty = borrowed_owned
            ? std::string("ptr")
            : (ctx.unboxed.is_unboxed(type) ? ctx.unboxed.val_type(type) : llvm_type(type));
        ctx.runtime.args_cell = true;
        const std::string index = std::to_string(p);
        out << "  %c" << index << " = call ptr @salus_args_cell(ptr %args, i32 " << index << ")\n";
        if (is_owned_arc) {
            ctx.runtime.arc = true;
            out << "  %raw" << index << " = load ptr, ptr %c" << index << '\n';
            out << "  %v" << index << " = call ptr @salus_arc_clone(ptr %raw" << index << ")\n";
        } else {
            out << "  %v" << index << " = load " << param_ty << ", ptr %c" << index << '\n';
        }
        list += ", " + param_ty + " %v" + index;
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
        const bool owner_param = FunctionEmitter::has_owner_param(target, p);
        const bool borrowed_owned = ctx.module.owns(type) && !owner_param;
        const bool is_owned_arc = type.kind == Type::Struct && type.shape < ctx.module.structures.size() &&
                                  ctx.module.structures[type.shape].is_arc && owner_param;
        if (ctx.module.owns(type) && !borrowed_owned && !is_owned_arc) invalid("move-only spawn parameter");
        const std::string param_ty = borrowed_owned
            ? std::string("ptr")
            : (ctx.unboxed.is_unboxed(type) ? ctx.unboxed.val_type(type) : llvm_type(type));
        ctx.runtime.args_cell = true;
        const std::string index = std::to_string(p);
        out << "  %c" << index << " = call ptr @salus_args_cell(ptr %args, i32 " << index << ")\n";
        if (is_owned_arc) {
            ctx.runtime.arc = true;
            out << "  %raw" << index << " = load ptr, ptr %c" << index << '\n';
            out << "  %v" << index << " = call ptr @salus_arc_clone(ptr %raw" << index << ")\n";
        } else {
            out << "  %v" << index << " = load " << param_ty << ", ptr %c" << index << '\n';
        }
        list += ", " + param_ty + " %v" + index;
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

} // namespace salus::mir::llvm_codegen
