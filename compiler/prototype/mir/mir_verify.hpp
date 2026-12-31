#pragma once

#include "mir.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace salus::mir {

/// Classifies which instruction operands transfer ownership when their slot type is move-only.
enum class ArgTransfer : std::uint8_t {
    None,
    Arg0,
    Arg1,
    Arg2,
    AllArgs,
    CopyToOwner,
    RepeatArrayLen1,
    CallCalleeOwners,
    CallIndirectArgs,
    ReturnValue,
    SpawnArgs,
    SpawnJobArgs,
    SuperviseArgs,
};

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
#endif

/// Total ownership-transfer table over every `mir::Op`; missing enumerators fail compilation.
inline constexpr ArgTransfer op_arg_transfer(Op op) noexcept {
    switch (op) {
    case Op::Copy:
    case Op::Bind:
        return ArgTransfer::CopyToOwner;
    case Op::MakeArray:
    case Op::MakeStruct:
    case Op::Drop:
        return ArgTransfer::AllArgs;
    case Op::RepeatArray:
        return ArgTransfer::RepeatArrayLen1;
    case Op::ArcWrap:
    case Op::MutexNew:
    case Op::RwLockNew:
    case Op::MutexIntoInner:
    case Op::RwLockIntoInner:
    case Op::SecretNew:
        return ArgTransfer::Arg0;
    case Op::StoreField:
    case Op::VecPush:
    case Op::CellWrite:
    case Op::CellSwap:
    case Op::RefWrite:
    case Op::RawPtrWrite:
    case Op::GuardSet:
    case Op::GuardReplace:
    case Op::Send:
        return ArgTransfer::Arg1;
    case Op::ArraySet:
    case Op::SliceSet:
    case Op::VecSet:
        return ArgTransfer::Arg2;
    case Op::Call:
        return ArgTransfer::CallCalleeOwners;
    case Op::CallIndirect:
        return ArgTransfer::CallIndirectArgs;
    case Op::Return:
    case Op::CancelReturn:
        return ArgTransfer::ReturnValue;
    case Op::Spawn:
        return ArgTransfer::SpawnArgs;
    case Op::SpawnJob:
        return ArgTransfer::SpawnJobArgs;
    case Op::Supervise:
        return ArgTransfer::SuperviseArgs;
    case Op::Integer:
    case Op::Float:
    case Op::ExplicitNonfinite:
    case Op::FloatMin:
    case Op::FloatMax:
    case Op::FloatIsNan:
    case Op::FloatIsFinite:
    case Op::Boolean:
    case Op::String:
    case Op::Unary:
    case Op::Binary:
    case Op::ToFloat:
    case Op::Scale:
    case Op::ScaleI32:
    case Op::ScaleI64:
    case Op::DurationFromSeconds:
    case Op::Protect:
    case Op::Reveal:
    case Op::MakePoint:
    case Op::AffineFlip:
    case Op::ApplyAffine:
    case Op::Distance:
    case Op::IndexArray:
    case Op::TakeElement:
    case Op::ArrayDetach:
    case Op::MakeSlice:
    case Op::SliceLen:
    case Op::SliceIndex:
    case Op::Field:
    case Op::TakeField:
    case Op::ArcClone:
    case Op::ArcBorrow:
    case Op::ChannelNew:
    case Op::Receive:
    case Op::ScopeOpen:
    case Op::TimedOpen:
    case Op::ScopeJoin:
    case Op::ScopeClose:
    case Op::NextJob:
    case Op::ClockNow:
    case Op::SleepUntil:
    case Op::AtomicNew:
    case Op::AtomicLoad:
    case Op::AtomicStore:
    case Op::JumpExpired:
    case Op::JumpCancelled:
    case Op::DevBreakpointIf:
    case Op::DevTrace:
    case Op::ExternCall:
    case Op::Print:
    case Op::Format:
    case Op::Audit:
    case Op::Guard:
    case Op::Branch:
    case Op::Jump:
    case Op::LiveIo:
    case Op::ReadLine:
    case Op::TextField:
    case Op::TextFieldCount:
    case Op::TextByteLen:
    case Op::TextContainsOnly:
    case Op::TextTrim:
    case Op::TextContains:
    case Op::TextStartsWith:
    case Op::TextEndsWith:
    case Op::TextReplace:
    case Op::TextByteAt:
    case Op::TextSlice:
    case Op::TextIndexOf:
    case Op::TextParseIntOk:
    case Op::TextParseIntValue:
    case Op::CodeValid:
    case Op::IntUnitConvertOk:
    case Op::IntUnitConvertValue:
    case Op::Site:
    case Op::Unreachable:
    case Op::MakeRange:
    case Op::RangeHasNext:
    case Op::RangeTake:
    case Op::CellAddress:
    case Op::CellRead:
    case Op::RefAddress:
    case Op::RefField:
    case Op::RefIndex:
    case Op::RefRead:
    case Op::RawPtrFromRef:
    case Op::RawPtrNull:
    case Op::RawPtrIsNull:
    case Op::RawPtrRead:
    case Op::SliceFromRawParts:
    case Op::FnRef:
    case Op::WidenUnsigned:
    case Op::WidenSigned:
    case Op::NarrowI32U8:
    case Op::VecLen:
    case Op::VecElement:
    case Op::VecIndex:
    case Op::VecRemove:
    case Op::VecSwapRemove:
    case Op::VecRetainKeep:
    case Op::VecRetainReject:
    case Op::VecRetainFinish:
    case Op::MutexLock:
    case Op::MutexTryLock:
    case Op::MutexIsPoisoned:
    case Op::MutexClearPoison:
    case Op::RwLockRead:
    case Op::RwLockTryRead:
    case Op::RwLockWrite:
    case Op::RwLockTryWrite:
    case Op::RwLockIsPoisoned:
    case Op::RwLockClearPoison:
    case Op::GuardGet:
    case Op::SecretCtEq:
    case Op::SecretByteLen:
    case Op::SecretTryMlock:
    case Op::PatientIdNew:
    case Op::PatientIdEq:
    case Op::PatientIdIsEmpty:
        return ArgTransfer::None;
    }
    return ArgTransfer::None;
}

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/// Returns true when `slot` is listed in `fn.owners` (holds an owned value to be released).
inline bool is_owner_slot(const Function& fn, Index slot) noexcept {
    return std::find(fn.owners.begin(), fn.owners.end(), slot) != fn.owners.end();
}

/// Returns true if executing `inst` transfers ownership out of `inst.args[arg_index]`.
/// Shared between `mir::verify` (V4) and `mir_vm.cpp` so runtime moves and static verification cannot drift.
inline bool arg_transfers_ownership(const Module& module, const Function& fn, const Instruction& inst,
                                      std::size_t arg_index, const Function* indirect_callee = nullptr) {
    if (arg_index >= inst.args.size()) return false;
    const Index src = inst.args[arg_index];
    if (src >= fn.slots.size() || !module.owns(fn.slots[src])) return false;

    switch (op_arg_transfer(inst.op)) {
    case ArgTransfer::None:
        return false;
    case ArgTransfer::Arg0:
        return arg_index == 0;
    case ArgTransfer::Arg1:
        return arg_index == 1;
    case ArgTransfer::Arg2:
        return arg_index == 2;
    case ArgTransfer::AllArgs:
        return true;
    case ArgTransfer::CopyToOwner:
        return arg_index == 0 && is_owner_slot(fn, inst.dst);
    case ArgTransfer::RepeatArrayLen1:
        if (arg_index != 0 || inst.dst == none || inst.dst >= fn.slots.size()) return false;
        if (fn.slots[inst.dst].kind != Type::Array || fn.slots[inst.dst].shape >= module.arrays.size()) return false;
        return module.arrays[fn.slots[inst.dst].shape].length == 1;
    case ArgTransfer::CallCalleeOwners:
        return inst.target < module.functions.size() &&
               is_owner_slot(module.functions[inst.target], arg_index);
    case ArgTransfer::CallIndirectArgs: {
        if (arg_index < 1) return false;
        const std::size_t param_idx = arg_index - 1;
        if (indirect_callee) return is_owner_slot(*indirect_callee, param_idx);
        const Index fn_slot = inst.args[0];
        if (fn_slot >= fn.slots.size()) return false;
        const Type ft = fn.slots[fn_slot];
        if (ft.kind != Type::FnPtr || ft.shape >= module.fn_ptrs.size()) return false;
        const auto& shape = module.fn_ptrs[ft.shape];
        return param_idx < shape.param_borrowed.size() ? !shape.param_borrowed[param_idx] : false;
    }
    case ArgTransfer::ReturnValue:
        return arg_index == 0 && !fn.result_borrowed;
    case ArgTransfer::SpawnArgs:
        return arg_index >= 1 && inst.target < module.functions.size() &&
               is_owner_slot(module.functions[inst.target], static_cast<Index>(arg_index - 1));
    case ArgTransfer::SpawnJobArgs:
        return arg_index >= 1 && arg_index + 1 < inst.args.size();
    case ArgTransfer::SuperviseArgs:
        return arg_index >= 2;
    }
    return false;
}

/// First structural, type, initialization, ownership, or registration defect detected by `mir::verify`.
struct VerificationError {
    std::string rule;
    Index function = none;
    std::string function_name;
    Index pc = none;
    Position pos{};
    std::string message;
};

/// Dedicated internal compiler error raised when MIR verification rejects a lowered or entry module.
/// Intentionally does not inherit from `std::exception` so generic catch handlers cannot swallow it.
struct VerificationFailure {
    VerificationError error;
    std::vector<std::string> sources;
};

/// Formats `failure` as a single-line internal compiler error naming rule, function, and source location.
std::string format_verification_failure(const VerificationFailure& failure, std::string_view resolved_file = {});

/// Verifies `module` against rules V1..V5 and returns the first violation, or `std::nullopt` if valid.
std::optional<VerificationError> verify(const Module& module);

/// Re-verifies execution/codegen entry invariants (`entry`, 0 params, and `result_main` agreement).
std::optional<VerificationError> verify_entry(const Module& module);

/// Re-verifies debugger breakpoint condition entry invariants.
std::optional<VerificationError> verify_condition_entry(const Module& module, std::size_t expected_args);

/// Re-verifies native REPL LLVM emission entry invariants.
std::optional<VerificationError> verify_repl_entry(const Module& module, bool cell);

/// Enforces `verify(module)` and throws `VerificationFailure` on the first violation.
void verify_or_throw(const Module& module, bool is_repl_cell = false);

/// Enforces `verify_entry(module)` and throws `VerificationFailure` on violation.
void verify_entry_or_throw(const Module& module);

/// Enforces `verify_condition_entry(module, expected_args)` and throws `VerificationFailure` on violation.
void verify_condition_entry_or_throw(const Module& module, std::size_t expected_args);

/// Enforces `verify_repl_entry(module, cell)` and throws `VerificationFailure` on violation.
void verify_repl_entry_or_throw(const Module& module, bool cell);

} // namespace salus::mir
