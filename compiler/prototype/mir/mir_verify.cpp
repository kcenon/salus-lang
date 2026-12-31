#include "mir_verify.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::mir {
namespace {

#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#endif
VerificationError make_error(std::string_view rule, Index fn_idx, const std::string& fn_name, Index pc,
                             Position pos, std::string_view msg) {
    return VerificationError{std::string(rule), fn_idx, fn_name, pc, pos, std::string(msg)};
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#endif
std::optional<VerificationError> fail_rule(const char* rule, Index fn_idx, const std::string& fn_name, Index pc,
                                           Position pos, const char* msg) {
    return make_error(rule, fn_idx, fn_name, pc, pos, msg);
}

bool valid_type_shape(const Module& m, Type t) noexcept {
    switch (t.kind) {
    case Type::Array:
        return t.shape < m.arrays.size();
    case Type::Slice:
        return t.shape < m.slices.size();
    case Type::Ref:
        return t.shape < m.refs.size();
    case Type::FnPtr:
        return t.shape < m.fn_ptrs.size();
    case Type::Struct:
        return t.shape < m.structures.size();
    case Type::PointSpace:
        return t.shape < m.point_spaces.size();
    default:
        return true;
    }
}

bool is_signed_int_kind(Type t) noexcept {
    return t == Type::I8 || t == Type::I16 || t == Type::I32 || t == Type::I64;
}

bool is_unsigned_int_kind(Type t) noexcept {
    return t == Type::U8 || t == Type::U16 || t == Type::U32 || t == Type::U64 || t == Type::USize;
}

bool is_int_kind(Type t) noexcept {
    return is_signed_int_kind(t) || is_unsigned_int_kind(t);
}

bool is_float_kind(Type t) noexcept {
    return t == Type::F32 || t == Type::F64;
}

bool is_numeric_kind(Type t) noexcept {
    return is_int_kind(t) || is_float_kind(t);
}

bool is_terminator(Op op) noexcept {
    return op == Op::Return || op == Op::CancelReturn || op == Op::Jump || op == Op::Branch ||
           op == Op::Unreachable;
}

/// Type compatibility (rule V2): exact equality or mutable-to-shared weakening of `&mut [T]`/`&mut T`.
bool type_assignable(const Module& m, Type expected, Type actual) noexcept {
    if (expected == actual) return true;
    if (expected.kind == Type::Slice && actual.kind == Type::Slice) {
        if (expected.shape >= m.slices.size() || actual.shape >= m.slices.size()) return false;
        const SliceShape& es = m.slices[expected.shape];
        const SliceShape& as = m.slices[actual.shape];
        return es.element == as.element && es.element_unit == as.element_unit &&
               es.element_protected == as.element_protected && (!es.is_mut || as.is_mut);
    }
    if (expected.kind == Type::Ref && actual.kind == Type::Ref) {
        if (expected.shape >= m.refs.size() || actual.shape >= m.refs.size()) return false;
        const RefShape& er = m.refs[expected.shape];
        const RefShape& ar = m.refs[actual.shape];
        return type_assignable(m, er.element, ar.element) && (!er.is_mut || ar.is_mut);
    }
    return false;
}

bool fn_ptr_compatible(const Module& m, const FnPtrShape& expected, const Function& callee) noexcept {
    if (expected.params.size() != callee.parameters) return false;
    if (expected.result_borrowed != callee.result_borrowed) return false;
    if (!type_assignable(m, expected.result, callee.result)) return false;
    for (std::size_t i = 0; i < expected.params.size(); ++i) {
        if (!type_assignable(m, expected.params[i], callee.slots[i])) return false;
        const bool want_borrowed = i < expected.param_borrowed.size() && expected.param_borrowed[i];
        const bool callee_owned = is_owner_slot(callee, i);
        if (want_borrowed && callee_owned) return false;
    }
    return true;
}

Type deref_if_ref(const Module& m, Type t) noexcept {
    return (t.kind == Type::Ref && t.shape < m.refs.size()) ? m.refs[t.shape].element : t;
}

std::optional<Type> parsed_scalar_type(std::int64_t scalar_kind) noexcept {
    switch (scalar_kind) {
    case 0: return Type::U8;
    case 1: return Type::U16;
    case 2: return Type::U32;
    case 3: return Type::I32;
    case 4: return Type::I64;
    case 5: return Type::F32;
    case 6: return Type::I8;
    case 7: return Type::I16;
    default: return std::nullopt;
    }
}

std::optional<Type> resolve_struct_field_type(const StructShape& sh, const Instruction& inst) noexcept {
    if (sh.variants.empty()) {
        return inst.target < sh.fields.size() ? std::optional<Type>{sh.fields[inst.target]} : std::nullopt;
    }
    if (inst.integer < 0 || static_cast<std::size_t>(inst.integer) >= sh.variants.size()) return std::nullopt;
    const auto& layout = sh.variants[static_cast<std::size_t>(inst.integer)];
    return inst.target < layout.size() ? std::optional<Type>{layout[inst.target]} : std::nullopt;
}

std::optional<VerificationError> verify_module_shapes(const Module& m) {
    for (std::size_t i = 0; i < m.arrays.size(); ++i) {
        if (m.arrays[i].length < 0 || !valid_type_shape(m, m.arrays[i].element)) {
            return make_error("V1", none, "<module>", i, {}, "invalid array shape");
        }
    }
    for (std::size_t i = 0; i < m.slices.size(); ++i) {
        if (!valid_type_shape(m, m.slices[i].element)) {
            return make_error("V1", none, "<module>", i, {}, "invalid slice shape");
        }
    }
    for (std::size_t i = 0; i < m.refs.size(); ++i) {
        if (!valid_type_shape(m, m.refs[i].element)) {
            return make_error("V1", none, "<module>", i, {}, "invalid reference shape");
        }
    }
    for (std::size_t i = 0; i < m.fn_ptrs.size(); ++i) {
        const auto& fp = m.fn_ptrs[i];
        if (!valid_type_shape(m, fp.result)) {
            return make_error("V1", none, "<module>", i, {}, "invalid fn pointer result shape");
        }
        for (Type pt : fp.params) {
            if (!valid_type_shape(m, pt)) {
                return make_error("V1", none, "<module>", i, {}, "invalid fn pointer parameter shape");
            }
        }
    }
    for (std::size_t i = 0; i < m.structures.size(); ++i) {
        const auto& s = m.structures[i];
        if (s.destructor != none &&
            (s.destructor >= m.functions.size() || m.functions[s.destructor].parameters != 1)) {
            return make_error("V1", none, "<module>", i, {}, "invalid struct destructor index or arity");
        }
        for (Type f : s.fields) {
            if (!valid_type_shape(m, f)) {
                return make_error("V1", none, "<module>", i, {}, "invalid struct field shape");
            }
        }
        for (const auto& v : s.variants) {
            for (Type f : v) {
                if (!valid_type_shape(m, f)) {
                    return make_error("V1", none, "<module>", i, {}, "invalid variant field shape");
                }
            }
        }
        if (s.vector_element && !valid_type_shape(m, *s.vector_element)) {
            return make_error("V1", none, "<module>", i, {}, "invalid vector element shape");
        }
        if (s.sync_payload && !valid_type_shape(m, *s.sync_payload)) {
            return make_error("V1", none, "<module>", i, {}, "invalid sync payload shape");
        }
    }
    for (std::size_t i = 0; i < m.externs.size(); ++i) {
        const auto& ext = m.externs[i];
        if (!valid_type_shape(m, ext.result)) {
            return make_error("V1", none, "<module>", i, {}, "invalid extern result shape");
        }
        for (Type p : ext.params) {
            if (!valid_type_shape(m, p)) {
                return make_error("V1", none, "<module>", i, {}, "invalid extern parameter shape");
            }
        }
    }
    if (m.entry != none && m.entry >= m.functions.size()) {
        return make_error("V1", none, "<module>", none, {}, "module entry function index out of range");
    }
    if (!m.repl_binding_outputs.empty()) {
        if (m.functions.empty()) {
            return make_error("V1", none, "<module>", none, {}, "repl_binding_outputs requires function 0");
        }
        const std::size_t slot_count = m.functions[0].slots.size();
        for (Index out_slot : m.repl_binding_outputs) {
            if (out_slot >= slot_count) {
                return make_error("V1", 0, m.functions[0].name, none, m.functions[0].pos,
                                  "repl_binding_outputs slot out of range");
            }
        }
    }
    return std::nullopt;
}

bool is_result_void_shape(const Module& m, Type t) noexcept {
    if (t.kind != Type::Struct || t.shape >= m.structures.size()) return false;
    const StructShape& sh = m.structures[t.shape];
    return sh.fields.empty() && sh.variants.size() == 2 &&
           sh.variants[0].size() == 1 && sh.variants[0][0] == Type::I32 &&
           sh.variants[1].size() == 2 && sh.variants[1][0] == Type::I32;
}

std::optional<VerificationError> verify_fn_v1_v2_v5(const Module& m, Index fi, const Function& fn,
                                                   std::vector<std::uint8_t>& owner_mask) {
    if (fn.parameters > fn.slots.size()) {
        return make_error("V1", fi, fn.name, none, fn.pos, "parameter count exceeds slot table size");
    }
    if (!valid_type_shape(m, fn.result)) {
        return make_error("V1", fi, fn.name, none, fn.pos, "invalid function return type shape");
    }
    for (Index s = 0; s < fn.slots.size(); ++s) {
        if (!valid_type_shape(m, fn.slots[s])) {
            return make_error("V1", fi, fn.name, none, fn.pos, "invalid slot type shape");
        }
    }
    for (Index owner : fn.owners) {
        if (owner >= fn.slots.size()) {
            return make_error("V1", fi, fn.name, none, fn.pos, "owners entry out of slot range");
        }
    }
    if (fn.protected_result != none && fn.protected_result >= fn.slots.size()) {
        return make_error("V1", fi, fn.name, none, fn.pos, "protected_result slot out of range");
    }
    if (fn.code.empty()) {
        owner_mask.clear();
        if (fi == m.entry) {
            return make_error("V1", fi, fn.name, none, fn.pos, "entry function has empty code");
        }
        return std::nullopt;
    }
    if (fn.owners.empty()) {
        owner_mask.clear();
    } else {
        owner_mask.assign(fn.slots.size(), 0);
        for (Index o : fn.owners) owner_mask[o] = 1;
    }
    if (!is_terminator(fn.code.back().op)) {
        return make_error("V1", fi, fn.name, fn.code.size() - 1, fn.code.back().pos,
                          "function body does not end with a terminator instruction");
    }

    const auto v1 = [&](Index pc, const Instruction& inst, const char* msg) {
        return fail_rule("V1", fi, fn.name, pc, inst.pos, msg);
    };
    const auto v2 = [&](Index pc, const Instruction& inst, const char* msg) {
        return fail_rule("V2", fi, fn.name, pc, inst.pos, msg);
    };
    const auto v5 = [&](Index pc, const Instruction& inst, const char* msg) {
        return fail_rule("V5", fi, fn.name, pc, inst.pos, msg);
    };

    for (Index pc = 0; pc < fn.code.size(); ++pc) {
        const Instruction& inst = fn.code[pc];
        if (inst.dst != none && inst.dst >= fn.slots.size()) {
            return v1(pc, inst, "destination slot index out of range");
        }
        for (Index a : inst.args) {
            if (a >= fn.slots.size()) return v1(pc, inst, "operand slot index out of range");
        }

        const auto slot_t = [&](Index s) -> Type { return fn.slots[s]; };
        const Type dst_t = inst.dst != none ? slot_t(inst.dst) : Type::Unit;

        switch (inst.op) {
        case Op::Jump:
            if (!inst.args.empty() || inst.dst != none) return v1(pc, inst, "Jump takes no operands or dst");
            if (inst.target >= fn.code.size()) return v1(pc, inst, "Jump target out of range");
            break;
        case Op::Branch:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "Branch requires 1 operand and no dst");
            if (inst.target >= fn.code.size() || inst.otherwise >= fn.code.size()) {
                return v1(pc, inst, "Branch target out of range");
            }
            if (slot_t(inst.args[0]) != Type::Bool) return v2(pc, inst, "Branch condition must be Bool");
            break;
        case Op::JumpExpired:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "JumpExpired requires 1 operand and no dst");
            if (inst.target >= fn.code.size()) return v1(pc, inst, "JumpExpired target out of range");
            if (slot_t(inst.args[0]) != Type::TaskScope) return v2(pc, inst, "JumpExpired operand must be TaskScope");
            break;
        case Op::JumpCancelled:
            if (!inst.args.empty() || inst.dst != none) return v1(pc, inst, "JumpCancelled takes no operands or dst");
            if (inst.target >= fn.code.size()) return v1(pc, inst, "JumpCancelled target out of range");
            break;
        case Op::Unreachable:
        case Op::CancelReturn:
            if (!inst.args.empty() || inst.dst != none) return v1(pc, inst, "instruction takes no operands or dst");
            break;
        case Op::Return:
            if (inst.dst != none) return v1(pc, inst, "Return cannot have dst");
            if (fn.result == Type::Unit) {
                if (!inst.args.empty()) return v1(pc, inst, "Return in Unit function cannot take a value");
            } else {
                if (inst.args.size() != 1) return v1(pc, inst, "Return requires 1 value in non-Unit function");
                if (!type_assignable(m, fn.result, slot_t(inst.args[0]))) {
                    return v2(pc, inst, "Return value type mismatch");
                }
            }
            break;
        case Op::Call: {
            if (inst.target >= m.functions.size()) return v1(pc, inst, "Call target function out of range");
            const Function& callee = m.functions[inst.target];
            if (inst.args.size() != callee.parameters) return v1(pc, inst, "Call arity mismatch");
            for (std::size_t i = 0; i < callee.parameters; ++i) {
                if (!type_assignable(m, callee.slots[i], slot_t(inst.args[i]))) {
                    return v2(pc, inst, "Call argument type mismatch");
                }
            }
            if (callee.result == Type::Unit) {
                if (inst.dst != none) return v2(pc, inst, "Call to Unit function must have no dst");
            } else if (inst.dst != none && !type_assignable(m, dst_t, callee.result)) {
                return v2(pc, inst, "Call result type mismatch");
            }
            break;
        }
        case Op::CallIndirect: {
            if (inst.args.empty()) return v1(pc, inst, "CallIndirect lacks callee slot");
            const Type ft = slot_t(inst.args[0]);
            if (ft.kind != Type::FnPtr || ft.shape >= m.fn_ptrs.size()) {
                return v2(pc, inst, "CallIndirect operand 0 must be FnPtr");
            }
            const auto& sig = m.fn_ptrs[ft.shape];
            if (inst.args.size() != 1 + sig.params.size()) return v1(pc, inst, "CallIndirect arity mismatch");
            for (std::size_t i = 0; i < sig.params.size(); ++i) {
                if (!type_assignable(m, sig.params[i], slot_t(inst.args[1 + i]))) {
                    return v2(pc, inst, "CallIndirect argument type mismatch");
                }
            }
            if (sig.result == Type::Unit) {
                if (inst.dst != none) return v2(pc, inst, "CallIndirect Unit result must have no dst");
            } else if (inst.dst != none && !type_assignable(m, dst_t, sig.result)) {
                return v2(pc, inst, "CallIndirect result type mismatch");
            }
            break;
        }
        case Op::FnRef: {
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "FnRef requires no args and a dst");
            if (inst.target >= m.functions.size()) return v1(pc, inst, "FnRef target function out of range");
            if (dst_t.kind != Type::FnPtr || dst_t.shape >= m.fn_ptrs.size()) {
                return v2(pc, inst, "FnRef dst must be FnPtr");
            }
            if (!fn_ptr_compatible(m, m.fn_ptrs[dst_t.shape], m.functions[inst.target])) {
                return v2(pc, inst, "FnRef target signature mismatch");
            }
            break;
        }
        case Op::Spawn:
        case Op::SpawnJob: {
            const bool is_job = inst.op == Op::SpawnJob;
            if (inst.target >= m.functions.size()) return v1(pc, inst, "Spawn target function out of range");
            const Function& callee = m.functions[inst.target];
            if (inst.args.size() != 1 + callee.parameters + (is_job ? 1U : 0U) || inst.dst != none) {
                return v1(pc, inst, "Spawn arity or dst invalid");
            }
            if (slot_t(inst.args[0]) != Type::TaskScope) return v2(pc, inst, "Spawn operand 0 must be TaskScope");
            for (std::size_t i = 0; i < callee.parameters; ++i) {
                if (!type_assignable(m, callee.slots[i], slot_t(inst.args[1 + i]))) {
                    return v2(pc, inst, "Spawn argument type mismatch");
                }
            }
            if (is_job && slot_t(inst.args.back()) != Type::I32) {
                return v2(pc, inst, "SpawnJob priority must be I32");
            }
            break;
        }
        case Op::Supervise: {
            if (inst.target >= m.functions.size() || inst.secondary_target >= m.functions.size()) {
                return v1(pc, inst, "Supervise target out of range");
            }
            const Function& child = m.functions[inst.target];
            if (inst.args.size() != 2 + child.parameters || inst.dst == none) {
                return v1(pc, inst, "Supervise arity or dst invalid");
            }
            if (slot_t(inst.args[0]) != Type::I32 || slot_t(inst.args[1]) != Type::I32) {
                return v2(pc, inst, "Supervise restart window arguments must be I32");
            }
            for (std::size_t i = 0; i < child.parameters; ++i) {
                if (!type_assignable(m, child.slots[i], slot_t(inst.args[2 + i]))) {
                    return v2(pc, inst, "Supervise child argument type mismatch");
                }
            }
            if (dst_t != Type::Bool) return v2(pc, inst, "Supervise dst must be Bool");
            break;
        }
        case Op::ExternCall: {
            if (inst.target >= m.externs.size()) return v1(pc, inst, "ExternCall target out of range");
            const auto& ext = m.externs[inst.target];
            if (inst.args.size() != ext.params.size()) return v1(pc, inst, "ExternCall arity mismatch");
            for (std::size_t i = 0; i < ext.params.size(); ++i) {
                if (!type_assignable(m, ext.params[i], slot_t(inst.args[i]))) {
                    return v2(pc, inst, "ExternCall argument type mismatch");
                }
            }
            if (ext.result == Type::Unit) {
                if (inst.dst != none) return v2(pc, inst, "ExternCall Unit result must have no dst");
            } else if (inst.dst != none && !type_assignable(m, dst_t, ext.result)) {
                return v2(pc, inst, "ExternCall result type mismatch");
            }
            break;
        }
        case Op::Copy:
        case Op::Bind:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Copy/Bind requires 1 arg and dst");
            if (!type_assignable(m, dst_t, slot_t(inst.args[0]))) return v2(pc, inst, "Copy/Bind type mismatch");
            break;
        case Op::Integer:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "Integer requires 0 args and dst");
            if (!is_int_kind(dst_t) && dst_t != Type::Char) return v2(pc, inst, "Integer dst must be integral/char");
            break;
        case Op::Float:
        case Op::ExplicitNonfinite:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "Float constant requires 0 args and dst");
            if (!is_float_kind(dst_t)) return v2(pc, inst, "Float constant dst must be F32 or F64");
            break;
        case Op::FloatMin:
        case Op::FloatMax:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "Float bound requires 2 args and dst");
            if (slot_t(inst.args[0]) != Type::F64 || slot_t(inst.args[1]) != Type::F64 || dst_t != Type::F64) {
                return v2(pc, inst, "Float bound expects (F64, F64) -> F64");
            }
            break;
        case Op::FloatIsNan:
        case Op::FloatIsFinite:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Float predicate requires 1 arg and dst");
            if (!is_float_kind(slot_t(inst.args[0])) || dst_t != Type::Bool) {
                return v2(pc, inst, "Float predicate requires float arg and Bool dst");
            }
            break;
        case Op::Boolean:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "Boolean requires 0 args and dst");
            if (dst_t != Type::Bool) return v2(pc, inst, "Boolean dst must be Bool");
            break;
        case Op::String:
        case Op::ReadLine:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "String/ReadLine requires 0 args and dst");
            if (dst_t != Type::Text) return v2(pc, inst, "String/ReadLine dst must be Text");
            break;
        case Op::Unary:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Unary requires 1 arg and dst");
            if (slot_t(inst.args[0]) != dst_t) return v2(pc, inst, "Unary operand and dst types must match");
            if (inst.text == "!" && dst_t != Type::Bool) return v2(pc, inst, "Unary `!` requires Bool");
            if (inst.text == "-" && !is_numeric_kind(dst_t)) return v2(pc, inst, "Unary `-` requires numeric type");
            if (inst.text == "~" && !is_int_kind(dst_t)) return v2(pc, inst, "Unary `~` requires integer type");
            break;
        case Op::Binary: {
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "Binary requires 2 args and dst");
            const Type l = slot_t(inst.args[0]);
            const Type r = slot_t(inst.args[1]);
            if (l != r) return v2(pc, inst, "Binary operand types must match");
            if (inst.text == "==" || inst.text == "!=" || inst.text == "<" || inst.text == "<=" ||
                inst.text == ">" || inst.text == ">=") {
                if (dst_t != Type::Bool) return v2(pc, inst, "Binary comparison dst must be Bool");
            } else if (dst_t != l) {
                return v2(pc, inst, "Binary arithmetic/bitwise dst type must match operands");
            }
            break;
        }
        case Op::ToFloat:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "ToFloat requires 1 arg and dst");
            if (!is_float_kind(dst_t)) return v2(pc, inst, "ToFloat dst must be float");
            break;
        case Op::Scale:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Scale requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::F64 || dst_t != Type::F64) return v2(pc, inst, "Scale expects F64");
            break;
        case Op::DurationFromSeconds:
            if (inst.args.size() != 1 || inst.dst == none) {
                return v1(pc, inst, "DurationFromSeconds requires 1 arg and dst");
            }
            if (slot_t(inst.args[0]) != Type::F64 || dst_t != Type::I64) {
                return v2(pc, inst, "DurationFromSeconds expects F64 -> I64");
            }
            break;
        case Op::ScaleI32:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "ScaleI32 requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::I32 || dst_t != Type::I32) return v2(pc, inst, "ScaleI32 expects I32");
            break;
        case Op::ScaleI64:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "ScaleI64 requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::I64 || dst_t != Type::I64) return v2(pc, inst, "ScaleI64 expects I64");
            break;
        case Op::Protect:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Protect requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Text || (dst_t != Type::Phi && dst_t != Type::PatientId)) {
                return v2(pc, inst, "Protect expects Text -> Phi/PatientId");
            }
            break;
        case Op::Reveal:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Reveal requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Phi || dst_t != Type::Text) {
                return v2(pc, inst, "Reveal expects Phi -> Text");
            }
            break;
        case Op::MakePoint:
            if (inst.args.size() != 3 || inst.dst == none) return v1(pc, inst, "MakePoint requires 3 args and dst");
            for (Index a : inst.args) {
                if (slot_t(a) != Type::F64) return v2(pc, inst, "MakePoint coordinate must be F64");
            }
            if (!is_point(dst_t)) return v2(pc, inst, "MakePoint dst must be a Point");
            break;
        case Op::AffineFlip:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "AffineFlip requires 0 args and dst");
            if (!is_affine(dst_t)) return v2(pc, inst, "AffineFlip dst must be Affine");
            break;
        case Op::ApplyAffine:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "ApplyAffine requires 2 args and dst");
            if (!is_affine(slot_t(inst.args[0])) || !is_point(slot_t(inst.args[1])) || !is_point(dst_t)) {
                return v2(pc, inst, "ApplyAffine expects Affine and Point");
            }
            break;
        case Op::Distance:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "Distance requires 2 args and dst");
            if (!is_point(slot_t(inst.args[0])) || slot_t(inst.args[0]) != slot_t(inst.args[1]) || dst_t != Type::F64) {
                return v2(pc, inst, "Distance expects matching Points -> F64");
            }
            break;
        case Op::MakeArray: {
            if (inst.dst == none || dst_t.kind != Type::Array) return v1(pc, inst, "MakeArray requires Array dst");
            const auto& ash = m.arrays[dst_t.shape];
            if (inst.args.size() != static_cast<std::size_t>(ash.length)) {
                return v1(pc, inst, "MakeArray operand count != array length");
            }
            for (Index a : inst.args) {
                if (!type_assignable(m, ash.element, slot_t(a))) return v2(pc, inst, "MakeArray element type mismatch");
            }
            break;
        }
        case Op::RepeatArray: {
            if (inst.args.size() != 1 || inst.dst == none || dst_t.kind != Type::Array) {
                return v1(pc, inst, "RepeatArray requires 1 arg and Array dst");
            }
            const auto& ash = m.arrays[dst_t.shape];
            if (m.owns(dst_t) && ash.length > 1) {
                return v1(pc, inst, "RepeatArray cannot repeat move-only element > 1 time");
            }
            if (!type_assignable(m, ash.element, slot_t(inst.args[0]))) {
                return v2(pc, inst, "RepeatArray element type mismatch");
            }
            break;
        }
        case Op::IndexArray:
        case Op::TakeElement: {
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "IndexArray requires 2 args and dst");
            const Type arr_t = deref_if_ref(m, slot_t(inst.args[0]));
            if (arr_t.kind != Type::Array) return v2(pc, inst, "IndexArray base must be Array");
            if (slot_t(inst.args[1]) != Type::I32) return v2(pc, inst, "IndexArray index must be I32");
            if (!type_assignable(m, dst_t, m.arrays[arr_t.shape].element)) {
                return v2(pc, inst, "IndexArray result type mismatch");
            }
            break;
        }
        case Op::ArraySet: {
            if (inst.args.size() != 3) return v1(pc, inst, "ArraySet requires 3 args");
            const Type arr_t = slot_t(inst.args[0]);
            if (arr_t.kind != Type::Array) return v2(pc, inst, "ArraySet base must be Array");
            if (slot_t(inst.args[1]) != Type::I32) return v2(pc, inst, "ArraySet index must be I32");
            if (!type_assignable(m, m.arrays[arr_t.shape].element, slot_t(inst.args[2]))) {
                return v2(pc, inst, "ArraySet value type mismatch");
            }
            if (m.owns(arr_t)) {
                if (inst.dst != none) return v1(pc, inst, "ArraySet on owned array cannot have dst");
            } else if (inst.dst != none && dst_t != arr_t) {
                return v2(pc, inst, "ArraySet dst type mismatch");
            }
            break;
        }
        case Op::ArrayDetach:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "ArrayDetach requires 1 arg and dst");
            if (slot_t(inst.args[0]).kind != Type::Array || dst_t != slot_t(inst.args[0])) {
                return v2(pc, inst, "ArrayDetach requires matching Array types");
            }
            break;
        case Op::MakeSlice: {
            if (inst.args.size() != 3 || inst.dst == none || dst_t.kind != Type::Slice) {
                return v1(pc, inst, "MakeSlice requires 3 args and Slice dst");
            }
            if (slot_t(inst.args[1]) != Type::I32 || slot_t(inst.args[2]) != Type::I32) {
                return v2(pc, inst, "MakeSlice bounds must be I32");
            }
            const Type base_t = deref_if_ref(m, slot_t(inst.args[0]));
            std::optional<Type> elem;
            if (base_t.kind == Type::Slice) elem = m.slices[base_t.shape].element;
            else if (base_t.kind == Type::Array) elem = m.arrays[base_t.shape].element;
            else if (base_t.kind == Type::Struct) elem = m.structures[base_t.shape].vector_element;
            if (!elem || *elem != m.slices[dst_t.shape].element) {
                return v2(pc, inst, "MakeSlice base/element type mismatch");
            }
            break;
        }
        case Op::SliceLen:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "SliceLen requires 1 arg and dst");
            if (slot_t(inst.args[0]).kind != Type::Slice || dst_t != Type::I32) {
                return v2(pc, inst, "SliceLen expects Slice -> I32");
            }
            break;
        case Op::SliceIndex: {
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "SliceIndex requires 2 args and dst");
            const Type sl_t = slot_t(inst.args[0]);
            if (sl_t.kind != Type::Slice || slot_t(inst.args[1]) != Type::I32) {
                return v2(pc, inst, "SliceIndex expects (Slice, I32)");
            }
            if (!type_assignable(m, dst_t, m.slices[sl_t.shape].element)) {
                return v2(pc, inst, "SliceIndex result type mismatch");
            }
            break;
        }
        case Op::SliceSet: {
            if (inst.args.size() != 3 || inst.dst != none) return v1(pc, inst, "SliceSet requires 3 args and no dst");
            const Type sl_t = slot_t(inst.args[0]);
            if (sl_t.kind != Type::Slice || slot_t(inst.args[1]) != Type::I32) {
                return v2(pc, inst, "SliceSet expects (Slice, I32, T)");
            }
            if (!type_assignable(m, m.slices[sl_t.shape].element, slot_t(inst.args[2]))) {
                return v2(pc, inst, "SliceSet value type mismatch");
            }
            break;
        }
        case Op::MakeStruct: {
            if (inst.dst == none || dst_t.kind != Type::Struct) {
                return v1(pc, inst, "MakeStruct requires Struct dst");
            }
            const StructShape& sh = m.structures[dst_t.shape];
            if (!sh.variants.empty() &&
                (inst.integer < 0 || static_cast<std::size_t>(inst.integer) >= sh.variants.size())) {
                return v1(pc, inst, "MakeStruct variant tag out of range");
            }
            const auto& layout = sh.layout(static_cast<std::int32_t>(inst.integer));
            if (inst.args.size() != layout.size()) return v1(pc, inst, "MakeStruct field count mismatch");
            for (std::size_t i = 0; i < layout.size(); ++i) {
                if (!type_assignable(m, layout[i], slot_t(inst.args[i]))) {
                    return v2(pc, inst, "MakeStruct field type mismatch");
                }
            }
            break;
        }
        case Op::Field:
        case Op::TakeField: {
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Field requires 1 arg and dst");
            const Type base_t = slot_t(inst.args[0]);
            if (base_t.kind != Type::Struct) return v2(pc, inst, "Field operand must be Struct");
            const auto ft = resolve_struct_field_type(m.structures[base_t.shape], inst);
            if (!ft) return v1(pc, inst, "Field index or variant tag out of range");
            if (!type_assignable(m, dst_t, *ft)) return v2(pc, inst, "Field result type mismatch");
            break;
        }
        case Op::StoreField: {
            if (inst.args.size() != 2 || inst.dst != none) return v1(pc, inst, "StoreField requires 2 args and no dst");
            const Type base_t = slot_t(inst.args[0]);
            if (base_t.kind != Type::Struct) return v2(pc, inst, "StoreField operand 0 must be Struct");
            const auto ft = resolve_struct_field_type(m.structures[base_t.shape], inst);
            if (!ft) return v1(pc, inst, "StoreField index out of range");
            if (!type_assignable(m, *ft, slot_t(inst.args[1]))) return v2(pc, inst, "StoreField value type mismatch");
            break;
        }
        case Op::Drop:
            if (inst.dst != none) return v1(pc, inst, "Drop cannot have dst");
            for (Index a : inst.args) {
                if (owner_mask.empty() || !owner_mask[a]) {
                    return v5(pc, inst, "Drop targets slot not registered in Function::owners");
                }
            }
            break;
        case Op::ArcWrap:
        case Op::ArcClone:
        case Op::ArcBorrow: {
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Arc op requires 1 arg and dst");
            const Type arg_t = slot_t(inst.args[0]);
            if (arg_t.kind != Type::Struct || !m.structures[arg_t.shape].is_arc || dst_t != arg_t) {
                return v2(pc, inst, "Arc op requires matching Arc Struct types");
            }
            break;
        }
        case Op::ChannelNew:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "ChannelNew requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::I32 || dst_t.kind != Type::Channel) {
                return v2(pc, inst, "ChannelNew expects I32 -> Channel");
            }
            break;
        case Op::Send: {
            if (inst.args.size() != 2 || inst.dst != none) return v1(pc, inst, "Send requires 2 args and no dst");
            const Type ch_t = slot_t(inst.args[0]);
            if (ch_t.kind != Type::Channel) return v2(pc, inst, "Send operand 0 must be Channel");
            break;
        }
        case Op::Receive:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "Receive requires 1 arg and dst");
            if (slot_t(inst.args[0]).kind != Type::Channel) return v2(pc, inst, "Receive operand must be Channel");
            break;
        case Op::ScopeOpen:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "ScopeOpen requires 0 args and dst");
            if (dst_t != Type::TaskScope) return v2(pc, inst, "ScopeOpen dst must be TaskScope");
            break;
        case Op::TimedOpen:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "TimedOpen requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::I32 || dst_t != Type::TaskScope) {
                return v2(pc, inst, "TimedOpen expects I32 -> TaskScope");
            }
            break;
        case Op::ScopeJoin:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "ScopeJoin requires 1 arg and no dst");
            if (slot_t(inst.args[0]) != Type::TaskScope) return v2(pc, inst, "ScopeJoin expects TaskScope");
            break;
        case Op::ScopeClose:
            if (inst.args.size() != 1) return v1(pc, inst, "ScopeClose requires 1 arg");
            if (slot_t(inst.args[0]) != Type::TaskScope) return v2(pc, inst, "ScopeClose expects TaskScope");
            if (inst.dst != none && dst_t != Type::Bool) return v2(pc, inst, "ScopeClose dst must be Bool");
            break;
        case Op::NextJob:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "NextJob requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::TaskScope || dst_t != Type::I32) {
                return v2(pc, inst, "NextJob expects TaskScope -> I32");
            }
            break;
        case Op::ClockNow:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "ClockNow requires 0 args and dst");
            if (dst_t != Type::I32) return v2(pc, inst, "ClockNow dst must be I32");
            break;
        case Op::SleepUntil:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "SleepUntil requires 1 arg and no dst");
            if (slot_t(inst.args[0]) != Type::I32) return v2(pc, inst, "SleepUntil operand must be I32");
            break;
        case Op::AtomicNew:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "AtomicNew requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::I32 || dst_t != Type::Atomic) {
                return v2(pc, inst, "AtomicNew expects I32 -> Atomic");
            }
            break;
        case Op::AtomicLoad:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "AtomicLoad requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Atomic || dst_t != Type::I32) {
                return v2(pc, inst, "AtomicLoad expects Atomic -> I32");
            }
            break;
        case Op::AtomicStore:
            if (inst.args.size() != 2 || inst.dst != none) return v1(pc, inst, "AtomicStore requires 2 args and no dst");
            if (slot_t(inst.args[0]) != Type::Atomic || slot_t(inst.args[1]) != Type::I32) {
                return v2(pc, inst, "AtomicStore expects (Atomic, I32)");
            }
            break;
        case Op::DevBreakpointIf:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "DevBreakpointIf requires 1 arg and no dst");
            if (slot_t(inst.args[0]) != Type::Bool) return v2(pc, inst, "DevBreakpointIf expects Bool");
            break;
        case Op::DevTrace:
        case Op::Audit:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "DevTrace/Audit requires 1 arg and no dst");
            if (slot_t(inst.args[0]) != Type::Text) return v2(pc, inst, "DevTrace/Audit expects Text");
            break;
        case Op::Print:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "Print requires 1 arg and no dst");
            break;
        case Op::Format:
            if (inst.dst == none || inst.format_units.size() != inst.args.size()) {
                return v1(pc, inst, "Format requires dst and matching format_units");
            }
            if (dst_t != Type::Text) return v2(pc, inst, "Format dst must be Text");
            break;
        case Op::Guard:
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "Guard requires 1 arg and no dst");
            if (slot_t(inst.args[0]) != Type::Bool) return v2(pc, inst, "Guard condition must be Bool");
            break;
        case Op::LiveIo:
            break;
        case Op::TextField:
            if (inst.args.size() != 3 || inst.dst == none) return v1(pc, inst, "TextField requires 3 args and dst");
            if (slot_t(inst.args[0]) != Type::Text || slot_t(inst.args[1]) != Type::Text ||
                slot_t(inst.args[2]) != Type::I32 || dst_t != Type::Text) {
                return v2(pc, inst, "TextField expects (Text, Text, I32) -> Text");
            }
            break;
        case Op::TextFieldCount:
        case Op::TextIndexOf:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "Text op requires 2 args and dst");
            if (slot_t(inst.args[0]) != Type::Text || slot_t(inst.args[1]) != Type::Text || dst_t != Type::I32) {
                return v2(pc, inst, "Text op expects (Text, Text) -> I32");
            }
            break;
        case Op::TextByteLen:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "TextByteLen requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Text || dst_t != Type::I32) {
                return v2(pc, inst, "TextByteLen expects Text -> I32");
            }
            break;
        case Op::TextContainsOnly:
        case Op::TextContains:
        case Op::TextStartsWith:
        case Op::TextEndsWith:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "Text pred requires 2 args and dst");
            if (slot_t(inst.args[0]) != Type::Text || slot_t(inst.args[1]) != Type::Text || dst_t != Type::Bool) {
                return v2(pc, inst, "Text pred expects (Text, Text) -> Bool");
            }
            break;
        case Op::TextTrim:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "TextTrim requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Text || dst_t != Type::Text) {
                return v2(pc, inst, "TextTrim expects Text -> Text");
            }
            break;
        case Op::TextReplace:
            if (inst.args.size() != 3 || inst.dst == none) return v1(pc, inst, "TextReplace requires 3 args and dst");
            if (slot_t(inst.args[0]) != Type::Text || slot_t(inst.args[1]) != Type::Text ||
                slot_t(inst.args[2]) != Type::Text || dst_t != Type::Text) {
                return v2(pc, inst, "TextReplace expects (Text, Text, Text) -> Text");
            }
            break;
        case Op::TextByteAt:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "TextByteAt requires 2 args and dst");
            if (slot_t(inst.args[0]) != Type::Text || slot_t(inst.args[1]) != Type::I32 || dst_t != Type::I32) {
                return v2(pc, inst, "TextByteAt expects (Text, I32) -> I32");
            }
            break;
        case Op::TextSlice:
            if (inst.args.size() != 3 || inst.dst == none) return v1(pc, inst, "TextSlice requires 3 args and dst");
            if (slot_t(inst.args[0]) != Type::Text || slot_t(inst.args[1]) != Type::I32 ||
                slot_t(inst.args[2]) != Type::I32 || dst_t != Type::Text) {
                return v2(pc, inst, "TextSlice expects (Text, I32, I32) -> Text");
            }
            break;
        case Op::TextParseIntOk:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "TextParseIntOk requires 1 arg and dst");
            if (!parsed_scalar_type(inst.integer)) return v1(pc, inst, "TextParseIntOk scalar kind out of range");
            if (slot_t(inst.args[0]) != Type::Text || dst_t != Type::Bool) {
                return v2(pc, inst, "TextParseIntOk expects Text -> Bool");
            }
            break;
        case Op::CodeValid:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "CodeValid requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Text || dst_t != Type::Bool) {
                return v2(pc, inst, "CodeValid expects Text -> Bool");
            }
            break;
        case Op::TextParseIntValue: {
            if (inst.args.size() != 1 || inst.dst == none) {
                return v1(pc, inst, "TextParseIntValue requires 1 arg and dst");
            }
            const auto expected_dst = parsed_scalar_type(inst.integer);
            if (!expected_dst) return v1(pc, inst, "TextParseIntValue scalar kind out of range");
            if (slot_t(inst.args[0]) != Type::Text || dst_t != *expected_dst) {
                return v2(pc, inst, "TextParseIntValue dst type mismatches scalar kind");
            }
            break;
        }
        case Op::IntUnitConvertOk:
            if ((inst.args.size() != 1 && inst.args.size() != 2) || inst.dst == none) {
                return v1(pc, inst, "IntUnitConvertOk requires 1 or 2 args and dst");
            }
            if ((slot_t(inst.args[0]) != Type::I32 && slot_t(inst.args[0]) != Type::I64) ||
                (inst.args.size() == 2 && slot_t(inst.args[1]) != Type::I32) || dst_t != Type::Bool) {
                return v2(pc, inst, "IntUnitConvertOk expects (I32/I64[, I32]) -> Bool");
            }
            break;
        case Op::IntUnitConvertValue:
            if ((inst.args.size() != 1 && inst.args.size() != 2) || inst.dst == none) {
                return v1(pc, inst, "IntUnitConvertValue requires 1 or 2 args and dst");
            }
            if ((slot_t(inst.args[0]) != Type::I32 && slot_t(inst.args[0]) != Type::I64) ||
                (inst.args.size() == 2 && slot_t(inst.args[1]) != Type::I32) ||
                dst_t != slot_t(inst.args[0])) {
                return v2(pc, inst, "IntUnitConvertValue expects (T[, I32]) -> T for T in {I32, I64}");
            }
            break;
        case Op::Site:
            if (!inst.args.empty() || inst.dst != none) return v1(pc, inst, "Site requires no args or dst");
            if (inst.target != none && inst.target >= fn.bindings.size()) {
                return v1(pc, inst, "Site binding index out of range");
            }
            break;
        case Op::MakeRange:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "MakeRange requires 2 args and dst");
            if (slot_t(inst.args[0]) != Type::I32 || slot_t(inst.args[1]) != Type::I32 || dst_t != Type::Range) {
                return v2(pc, inst, "MakeRange expects (I32, I32) -> Range");
            }
            break;
        case Op::RangeHasNext:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "RangeHasNext requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Range || dst_t != Type::Bool) {
                return v2(pc, inst, "RangeHasNext expects Range -> Bool");
            }
            break;
        case Op::RangeTake:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "RangeTake requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::Range || dst_t != Type::I32) {
                return v2(pc, inst, "RangeTake expects Range -> I32");
            }
            break;
        case Op::CellAddress:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "CellAddress requires 1 arg and dst");
            if (dst_t != Type::CellRef) return v2(pc, inst, "CellAddress dst must be CellRef");
            if (inst.target != none) {
                const Type st = slot_t(inst.args[0]);
                if (st.kind != Type::Struct || !resolve_struct_field_type(m.structures[st.shape], inst)) {
                    return v1(pc, inst, "CellAddress field index out of range");
                }
            }
            break;
        case Op::CellRead:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "CellRead requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::CellRef) return v2(pc, inst, "CellRead expects CellRef");
            break;
        case Op::CellWrite:
            if (inst.args.size() != 2 || inst.dst != none) return v1(pc, inst, "CellWrite requires 2 args and no dst");
            if (slot_t(inst.args[0]) != Type::CellRef) return v2(pc, inst, "CellWrite expects CellRef");
            break;
        case Op::CellSwap:
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "CellSwap requires 2 args and dst");
            if (slot_t(inst.args[0]) != Type::CellRef || !type_assignable(m, dst_t, slot_t(inst.args[1]))) {
                return v2(pc, inst, "CellSwap type mismatch");
            }
            break;
        case Op::RefAddress:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "RefAddress requires 1 arg and dst");
            if (dst_t.kind != Type::Ref || !type_assignable(m, m.refs[dst_t.shape].element, slot_t(inst.args[0]))) {
                return v2(pc, inst, "RefAddress pointee type mismatch");
            }
            break;
        case Op::RefField: {
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "RefField requires 1 arg and dst");
            const Type base_t = deref_if_ref(m, slot_t(inst.args[0]));
            if (base_t.kind != Type::Struct || dst_t.kind != Type::Ref) {
                return v2(pc, inst, "RefField expects Struct base and Ref dst");
            }
            const auto ft = resolve_struct_field_type(m.structures[base_t.shape], inst);
            if (!ft) return v1(pc, inst, "RefField index out of range");
            if (m.refs[dst_t.shape].element != *ft) return v2(pc, inst, "RefField element type mismatch");
            break;
        }
        case Op::RefIndex: {
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "RefIndex requires 2 args and dst");
            if (slot_t(inst.args[1]) != Type::I32 || dst_t.kind != Type::Ref) {
                return v2(pc, inst, "RefIndex expects (seq, I32) -> Ref");
            }
            const Type base_t = deref_if_ref(m, slot_t(inst.args[0]));
            std::optional<Type> elem;
            if (base_t.kind == Type::Slice) elem = m.slices[base_t.shape].element;
            else if (base_t.kind == Type::Array) elem = m.arrays[base_t.shape].element;
            else if (base_t.kind == Type::Struct) elem = m.structures[base_t.shape].vector_element;
            if (!elem || *elem != m.refs[dst_t.shape].element) {
                return v2(pc, inst, "RefIndex element type mismatch");
            }
            break;
        }
        case Op::RefRead: {
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "RefRead requires 1 arg and dst");
            const Type src_t = slot_t(inst.args[0]);
            if (src_t.kind == Type::Struct) {
                if (!type_assignable(m, dst_t, src_t)) return v2(pc, inst, "RefRead struct type mismatch");
            } else if (src_t.kind == Type::Ref) {
                if (!type_assignable(m, dst_t, m.refs[src_t.shape].element)) {
                    return v2(pc, inst, "RefRead pointee type mismatch");
                }
            } else {
                return v2(pc, inst, "RefRead requires Ref or Struct");
            }
            break;
        }
        case Op::RefWrite: {
            if (inst.args.size() != 2 || inst.dst != none) return v1(pc, inst, "RefWrite requires 2 args and no dst");
            const Type target_t = slot_t(inst.args[0]);
            if (target_t.kind == Type::Struct) {
                if (!type_assignable(m, target_t, slot_t(inst.args[1]))) {
                    return v2(pc, inst, "RefWrite struct type mismatch");
                }
            } else if (target_t.kind == Type::Ref) {
                if (!type_assignable(m, m.refs[target_t.shape].element, slot_t(inst.args[1]))) {
                    return v2(pc, inst, "RefWrite pointee type mismatch");
                }
            } else {
                return v2(pc, inst, "RefWrite requires Ref or Struct");
            }
            break;
        }
        case Op::RawPtrFromRef: {
            if (inst.args.size() != 1 || inst.dst == none) {
                return v1(pc, inst, "RawPtrFromRef requires 1 arg and dst");
            }
            const Type src_t = slot_t(inst.args[0]);
            if ((src_t.kind != Type::Ref && src_t.kind != Type::Struct) || dst_t != Type::RawPtr) {
                return v2(pc, inst, "RawPtrFromRef expects (Ref|Struct) -> RawPtr");
            }
            break;
        }
        case Op::RawPtrNull:
            if (!inst.args.empty() || inst.dst == none) return v1(pc, inst, "RawPtrNull requires 0 args and dst");
            if (dst_t != Type::RawPtr) return v2(pc, inst, "RawPtrNull dst must be RawPtr");
            break;
        case Op::RawPtrIsNull:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "RawPtrIsNull requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::RawPtr || dst_t != Type::Bool) {
                return v2(pc, inst, "RawPtrIsNull expects RawPtr -> Bool");
            }
            break;
        case Op::RawPtrRead:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "RawPtrRead requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::RawPtr || dst_t == Type::Unit) {
                return v2(pc, inst, "RawPtrRead expects RawPtr -> non-Unit");
            }
            break;
        case Op::RawPtrWrite:
            if (inst.args.size() != 2 || inst.dst != none) {
                return v1(pc, inst, "RawPtrWrite requires 2 args and no dst");
            }
            if (slot_t(inst.args[0]) != Type::RawPtr || slot_t(inst.args[1]) == Type::Unit) {
                return v2(pc, inst, "RawPtrWrite expects (RawPtr, non-Unit)");
            }
            break;
        case Op::SliceFromRawParts:
            if (inst.args.size() != 2 || inst.dst == none) {
                return v1(pc, inst, "SliceFromRawParts requires 2 args and dst");
            }
            if (slot_t(inst.args[0]) != Type::RawPtr || slot_t(inst.args[1]) != Type::USize ||
                dst_t.kind != Type::Slice) {
                return v2(pc, inst, "SliceFromRawParts expects (RawPtr, USize) -> Slice");
            }
            break;
        case Op::WidenUnsigned: {
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "WidenUnsigned requires 1 arg and dst");
            const Type src = slot_t(inst.args[0]);
            const bool valid =
                (src == Type::U8 &&
                 (dst_t == Type::U16 || dst_t == Type::U32 || dst_t == Type::U64 || dst_t == Type::USize ||
                  dst_t == Type::I16 || dst_t == Type::I32 || dst_t == Type::I64 || dst_t == Type::Char)) ||
                (src == Type::U16 &&
                 (dst_t == Type::U32 || dst_t == Type::U64 || dst_t == Type::USize ||
                  dst_t == Type::I32 || dst_t == Type::I64)) ||
                (src == Type::U32 && (dst_t == Type::U64 || dst_t == Type::USize || dst_t == Type::I64)) ||
                (src == Type::USize && dst_t == Type::U64) ||
                (src == Type::Char && (dst_t == Type::U32 || dst_t == Type::U64 || dst_t == Type::USize));
            if (!valid) return v2(pc, inst, "invalid unsigned widening cast");
            break;
        }
        case Op::WidenSigned: {
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "WidenSigned requires 1 arg and dst");
            const Type src = slot_t(inst.args[0]);
            const bool valid =
                (src == Type::I8 && (dst_t == Type::I16 || dst_t == Type::I32 || dst_t == Type::I64)) ||
                (src == Type::I16 && (dst_t == Type::I32 || dst_t == Type::I64)) ||
                (src == Type::I32 && dst_t == Type::I64);
            if (!valid) return v2(pc, inst, "invalid signed widening cast");
            break;
        }
        case Op::NarrowI32U8:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "NarrowI32U8 requires 1 arg and dst");
            if (slot_t(inst.args[0]) != Type::I32 || dst_t != Type::U8) {
                return v2(pc, inst, "NarrowI32U8 expects I32 -> U8");
            }
            break;
        case Op::VecLen:
            if (inst.args.size() != 1 || inst.dst == none) return v1(pc, inst, "VecLen requires 1 arg and dst");
            if (slot_t(inst.args[0]).kind != Type::Struct || !m.structures[slot_t(inst.args[0]).shape].vector_element ||
                dst_t != Type::I32) {
                return v2(pc, inst, "VecLen expects Vec<T> -> I32");
            }
            break;
        case Op::VecPush: {
            if (inst.args.size() != 2 || inst.dst != none) return v1(pc, inst, "VecPush requires 2 args and no dst");
            const Type vt = slot_t(inst.args[0]);
            if (vt.kind != Type::Struct || !m.structures[vt.shape].vector_element) {
                return v2(pc, inst, "VecPush operand 0 must be Vec<T>");
            }
            if (!type_assignable(m, *m.structures[vt.shape].vector_element, slot_t(inst.args[1]))) {
                return v2(pc, inst, "VecPush element type mismatch");
            }
            break;
        }
        case Op::VecSet: {
            if (inst.args.size() != 3 || inst.dst != none) return v1(pc, inst, "VecSet requires 3 args and no dst");
            const Type vt = slot_t(inst.args[0]);
            if (vt.kind != Type::Struct || !m.structures[vt.shape].vector_element || slot_t(inst.args[1]) != Type::I32) {
                return v2(pc, inst, "VecSet expects (Vec<T>, I32, T)");
            }
            if (!type_assignable(m, *m.structures[vt.shape].vector_element, slot_t(inst.args[2]))) {
                return v2(pc, inst, "VecSet element type mismatch");
            }
            break;
        }
        case Op::VecElement:
        case Op::VecIndex:
        case Op::VecRemove:
        case Op::VecSwapRemove: {
            if (inst.args.size() != 2 || inst.dst == none) return v1(pc, inst, "Vec element op requires 2 args and dst");
            const Type vt = slot_t(inst.args[0]);
            if (vt.kind != Type::Struct || !m.structures[vt.shape].vector_element || slot_t(inst.args[1]) != Type::I32) {
                return v2(pc, inst, "Vec element op expects (Vec<T>, I32)");
            }
            if (!type_assignable(m, dst_t, *m.structures[vt.shape].vector_element)) {
                return v2(pc, inst, "Vec element type mismatch");
            }
            break;
        }
        case Op::VecRetainKeep:
        case Op::VecRetainReject: {
            if (inst.args.size() != 2) return v1(pc, inst, "VecRetain step requires 2 args");
            const Type vt = slot_t(inst.args[0]);
            if (vt.kind != Type::Struct || !m.structures[vt.shape].vector_element || slot_t(inst.args[1]) != Type::I32) {
                return v2(pc, inst, "VecRetain expects (Vec<T>, I32)");
            }
            if (inst.op == Op::VecRetainKeep && inst.dst != none) {
                return v1(pc, inst, "VecRetainKeep cannot have dst");
            }
            if (inst.op == Op::VecRetainReject && inst.dst != none &&
                !type_assignable(m, dst_t, *m.structures[vt.shape].vector_element)) {
                return v2(pc, inst, "VecRetainReject dst type mismatch");
            }
            break;
        }
        case Op::VecRetainFinish: {
            if (inst.args.size() != 1 || inst.dst != none) return v1(pc, inst, "VecRetainFinish requires 1 arg and no dst");
            const Type vt = slot_t(inst.args[0]);
            if (vt.kind != Type::Struct || !m.structures[vt.shape].vector_element) {
                return v2(pc, inst, "VecRetainFinish expects Vec<T>");
            }
            break;
        }
        case Op::MutexNew:
        case Op::RwLockNew: {
            if (inst.args.size() != 1 || inst.dst == none || dst_t.kind != Type::Struct) {
                return v1(pc, inst, "Sync constructor requires 1 arg and Struct dst");
            }
            const auto& sh = m.structures[dst_t.shape];
            const auto want_kind =
                inst.op == Op::MutexNew ? StructShape::SyncKind::Mutex : StructShape::SyncKind::RwLock;
            if (sh.sync_kind != want_kind || !sh.sync_payload || !type_assignable(m, *sh.sync_payload, slot_t(inst.args[0]))) {
                return v2(pc, inst, "Sync constructor payload mismatch");
            }
            break;
        }
        case Op::MutexIsPoisoned:
        case Op::MutexClearPoison:
        case Op::RwLockIsPoisoned:
        case Op::RwLockClearPoison: {
            if (inst.args.size() != 1) return v1(pc, inst, "Sync poison op requires 1 arg");
            const Type st = slot_t(inst.args[0]);
            const bool is_mtx = inst.op == Op::MutexIsPoisoned || inst.op == Op::MutexClearPoison;
            const auto want_kind = is_mtx ? StructShape::SyncKind::Mutex : StructShape::SyncKind::RwLock;
            if (st.kind != Type::Struct || m.structures[st.shape].sync_kind != want_kind) {
                return v2(pc, inst, "Sync poison op expects Mutex/RwLock");
            }
            const bool returns_bool = inst.op == Op::MutexIsPoisoned || inst.op == Op::RwLockIsPoisoned;
            if (returns_bool ? (inst.dst == none || dst_t != Type::Bool) : (inst.dst != none)) {
                return v2(pc, inst, "Sync poison op dst mismatch");
            }
            break;
        }
        case Op::MutexLock:
        case Op::MutexTryLock:
        case Op::MutexIntoInner:
        case Op::RwLockRead:
        case Op::RwLockTryRead:
        case Op::RwLockWrite:
        case Op::RwLockTryWrite:
        case Op::RwLockIntoInner:
            if (inst.args.size() != 1 || inst.dst == none || dst_t.kind != Type::Struct) {
                return v1(pc, inst, "Sync guard/into_inner requires 1 arg and Result dst");
            }
            break;
        case Op::GuardGet:
        case Op::GuardSet:
        case Op::GuardReplace: {
            const std::size_t want_args = inst.op == Op::GuardGet ? 1U : 2U;
            if (inst.args.size() != want_args) return v1(pc, inst, "Guard op arity mismatch");
            const Type gt = slot_t(inst.args[0]);
            if (gt.kind != Type::Struct || !m.structures[gt.shape].sync_payload) {
                return v2(pc, inst, "Guard op expects sync guard operand");
            }
            const Type pay = *m.structures[gt.shape].sync_payload;
            if (inst.op == Op::GuardGet) {
                if (inst.dst == none || !type_assignable(m, dst_t, pay)) return v2(pc, inst, "GuardGet type mismatch");
            } else if (inst.op == Op::GuardSet) {
                if (inst.dst != none || !type_assignable(m, pay, slot_t(inst.args[1]))) {
                    return v2(pc, inst, "GuardSet type mismatch");
                }
            } else {
                if (inst.dst == none || !type_assignable(m, pay, slot_t(inst.args[1])) ||
                    !type_assignable(m, dst_t, pay)) {
                    return v2(pc, inst, "GuardReplace type mismatch");
                }
            }
            break;
        }
        case Op::SecretNew: {
            if (inst.args.size() != 1 || inst.dst == none || dst_t.kind != Type::Struct ||
                !m.structures[dst_t.shape].is_secret) {
                return v1(pc, inst, "SecretNew requires 1 arg and Secret Struct dst");
            }
            const Type src_t = slot_t(inst.args[0]);
            const bool valid_src =
                src_t == Type::Text || is_int_kind(src_t) ||
                (src_t.kind == Type::Array && m.arrays[src_t.shape].element == Type::U8) ||
                (src_t.kind == Type::Struct && m.structures[src_t.shape].opaque_resource &&
                 !m.structures[src_t.shape].is_secret);
            if (!valid_src) return v2(pc, inst, "SecretNew payload must be Text, Bytes, integer, or [u8; N]");
            break;
        }
        case Op::SecretCtEq: {
            if (inst.args.size() != 2 || inst.dst == none) {
                return v1(pc, inst, "SecretCtEq requires 2 args and Bool dst");
            }
            const Type lhs_t = deref_if_ref(m, slot_t(inst.args[0]));
            const Type rhs_t = deref_if_ref(m, slot_t(inst.args[1]));
            if (lhs_t.kind != Type::Struct || !m.structures[lhs_t.shape].is_secret ||
                rhs_t.kind != Type::Struct || !m.structures[rhs_t.shape].is_secret || dst_t != Type::Bool) {
                return v2(pc, inst, "SecretCtEq expects two Secret operands -> Bool");
            }
            break;
        }
        case Op::SecretByteLen:
        case Op::SecretTryMlock: {
            if (inst.args.size() != 1 || inst.dst == none) {
                return v1(pc, inst, "Secret query op requires 1 arg and dst");
            }
            const Type st = deref_if_ref(m, slot_t(inst.args[0]));
            const Type want_dst = inst.op == Op::SecretByteLen ? Type::I32 : Type::Bool;
            if (st.kind != Type::Struct || !m.structures[st.shape].is_secret || dst_t != want_dst) {
                return v2(pc, inst, "Secret query op operand or result mismatch");
            }
            break;
        }
        case Op::PatientIdNew: {
            if (inst.args.size() != 1 || inst.dst == none) {
                return v1(pc, inst, "PatientIdNew requires 1 arg and PatientId dst");
            }
            const Type st = deref_if_ref(m, slot_t(inst.args[0]));
            if ((st != Type::Text && st != Type::Phi) || dst_t != Type::PatientId) {
                return v2(pc, inst, "PatientIdNew expects Text/Phi -> PatientId");
            }
            break;
        }
        case Op::PatientIdEq: {
            if (inst.args.size() != 2 || inst.dst == none) {
                return v1(pc, inst, "PatientIdEq requires 2 args and Bool dst");
            }
            if (deref_if_ref(m, slot_t(inst.args[0])) != Type::PatientId ||
                deref_if_ref(m, slot_t(inst.args[1])) != Type::PatientId || dst_t != Type::Bool) {
                return v2(pc, inst, "PatientIdEq expects two PatientId operands -> Bool");
            }
            break;
        }
        case Op::PatientIdIsEmpty: {
            if (inst.args.size() != 1 || inst.dst == none) {
                return v1(pc, inst, "PatientIdIsEmpty requires 1 arg and Bool dst");
            }
            if (deref_if_ref(m, slot_t(inst.args[0])) != Type::PatientId || dst_t != Type::Bool) {
                return v2(pc, inst, "PatientIdIsEmpty expects PatientId -> Bool");
            }
            break;
        }
        }
    }
    return std::nullopt;
}

struct BasicBlock {
    Index begin = 0;
    Index end = 0; // exclusive
    std::vector<Index> succs;
};

std::vector<BasicBlock> build_cfg(const Function& fn) {
    const Index n = fn.code.size();
    std::vector<std::uint8_t> is_leader(n, 0);
    is_leader[0] = 1;
    std::size_t leader_count = 1;
    const auto mark = [&](Index idx) {
        if (!is_leader[idx]) {
            is_leader[idx] = 1;
            ++leader_count;
        }
    };
    for (Index pc = 0; pc < n; ++pc) {
        const Instruction& inst = fn.code[pc];
        if (inst.op == Op::Jump || inst.op == Op::JumpExpired || inst.op == Op::JumpCancelled) {
            mark(inst.target);
            if (pc + 1 < n) mark(pc + 1);
        } else if (inst.op == Op::Branch) {
            mark(inst.target);
            mark(inst.otherwise);
            if (pc + 1 < n) mark(pc + 1);
        } else if (is_terminator(inst.op) && pc + 1 < n) {
            mark(pc + 1);
        }
    }
    std::vector<Index> starts;
    starts.reserve(leader_count);
    std::vector<Index> block_of(n, none);
    for (Index pc = 0; pc < n; ++pc) {
        if (is_leader[pc]) starts.push_back(pc);
        block_of[pc] = starts.size() - 1;
    }
    std::vector<BasicBlock> blocks(starts.size());
    for (Index b = 0; b < starts.size(); ++b) {
        blocks[b].begin = starts[b];
        blocks[b].end = (b + 1 < starts.size()) ? starts[b + 1] : n;
    }
    for (Index b = 0; b < blocks.size(); ++b) {
        const Instruction& last = fn.code[blocks[b].end - 1];
        if (last.op == Op::Jump) {
            blocks[b].succs.push_back(block_of[last.target]);
        } else if (last.op == Op::Branch) {
            const Index t = block_of[last.target];
            const Index f = block_of[last.otherwise];
            blocks[b].succs.push_back(t);
            if (f != t) blocks[b].succs.push_back(f);
        } else if (last.op == Op::JumpExpired || last.op == Op::JumpCancelled) {
            const Index t = block_of[last.target];
            blocks[b].succs.push_back(t);
            if (blocks[b].end < n) {
                const Index fall = block_of[blocks[b].end];
                if (fall != t) blocks[b].succs.push_back(fall);
            }
        } else if (!is_terminator(last.op) && blocks[b].end < n) {
            blocks[b].succs.push_back(block_of[blocks[b].end]);
        }
    }
    return blocks;
}

inline bool test_bit(const std::uint64_t* bits, Index s) noexcept {
    return ((bits[s >> 6] >> (s & 63)) & 1u) != 0;
}

inline void set_bit(std::uint64_t* bits, Index s) noexcept {
    bits[s >> 6] |= (std::uint64_t{1} << (s & 63));
}

inline void clear_bit(std::uint64_t* bits, Index s) noexcept {
    bits[s >> 6] &= ~(std::uint64_t{1} << (s & 63));
}

/// Checks rule V3 (no read of uninitialized slots on reachable paths) and rule V4 (no live owner at return).
std::optional<VerificationError> verify_fn_dataflow_v3_v4(const Module& m, Index fi, const Function& fn,
                                                         const std::vector<std::uint8_t>& owner_mask) {
    if (fn.code.empty() || fn.slots.empty()) return std::nullopt;
    const std::size_t num_slots = fn.slots.size();
    const std::size_t words = (num_slots + 63) / 64;
    const std::vector<BasicBlock> blocks = build_cfg(fn);
    const std::size_t num_blocks = blocks.size();

    // Fast linear path for acyclic single-block functions.
    if (num_blocks == 1 && blocks[0].succs.empty()) {
        std::vector<std::uint64_t> state(words, 0);
        for (Index s = 0; s < fn.parameters; ++s) set_bit(state.data(), s);
        for (Index pc = 0; pc < fn.code.size(); ++pc) {
            const Instruction& inst = fn.code[pc];
            if (inst.op != Op::Drop) {
                for (Index a : inst.args) {
                    if (!test_bit(state.data(), a)) {
                        return make_error("V3", fi, fn.name, pc, inst.pos,
                                          "read of potentially uninitialized slot %" + std::to_string(a));
                    }
                }
            }
            if (inst.dst != none) set_bit(state.data(), inst.dst);
        }
        if (fn.owners.empty()) return std::nullopt;
        std::vector<std::uint8_t> repl_escape_mask;
        if (fi == 0 && !m.repl_binding_outputs.empty()) {
            repl_escape_mask.assign(num_slots, 0);
            for (Index out_slot : m.repl_binding_outputs) repl_escape_mask[out_slot] = 1;
        }
        std::fill(state.begin(), state.end(), std::uint64_t{0});
        for (Index s = 0; s < fn.parameters; ++s) {
            if (owner_mask[s]) set_bit(state.data(), s);
        }
        for (Index pc = 0; pc < fn.code.size(); ++pc) {
            const Instruction& inst = fn.code[pc];
            for (std::size_t k = 0; k < inst.args.size(); ++k) {
                if (arg_transfers_ownership(m, fn, inst, k)) clear_bit(state.data(), inst.args[k]);
            }
            if (inst.op == Op::Return || inst.op == Op::CancelReturn) {
                for (Index owner : fn.owners) {
                    if (inst.op == Op::Return && !repl_escape_mask.empty() && repl_escape_mask[owner]) continue;
                    if (test_bit(state.data(), owner)) {
                        return make_error("V4", fi, fn.name, pc, inst.pos,
                                          "owning slot %" + std::to_string(owner) + " still holds a value at return");
                    }
                }
            }
            if (inst.dst != none && owner_mask[inst.dst]) set_bit(state.data(), inst.dst);
        }
        return std::nullopt;
    }

    // Rule V3: forward must-init (intersection on merge) over packed uint64_t bitsets.
    std::vector<std::uint64_t> in_init(num_blocks * words, ~std::uint64_t{0});
    std::fill_n(in_init.data(), words, std::uint64_t{0});
    for (Index s = 0; s < fn.parameters; ++s) set_bit(in_init.data(), s);

    std::vector<std::uint8_t> visited(num_blocks, 0);
    std::vector<std::uint8_t> in_work(num_blocks, 0);
    std::vector<Index> ring(num_blocks + 1);
    std::size_t head = 0, tail = 0;
    const auto push_work = [&](Index b) {
        if (!in_work[b]) {
            in_work[b] = 1;
            ring[tail] = b;
            if (++tail == ring.size()) tail = 0;
        }
    };
    std::vector<std::uint64_t> state(words, 0);

    visited[0] = 1;
    push_work(0);
    while (head != tail) {
        const Index b = ring[head];
        if (++head == ring.size()) head = 0;
        in_work[b] = 0;
        std::memcpy(state.data(), &in_init[b * words], words * sizeof(std::uint64_t));
        for (Index pc = blocks[b].begin; pc < blocks[b].end; ++pc) {
            const Instruction& inst = fn.code[pc];
            if (inst.dst != none) set_bit(state.data(), inst.dst);
        }
        for (Index succ : blocks[b].succs) {
            std::uint64_t* succ_in = &in_init[succ * words];
            if (!visited[succ]) {
                visited[succ] = 1;
                std::memcpy(succ_in, state.data(), words * sizeof(std::uint64_t));
                push_work(succ);
            } else {
                bool changed = false;
                for (std::size_t w = 0; w < words; ++w) {
                    const std::uint64_t next = succ_in[w] & state[w];
                    if (next != succ_in[w]) {
                        succ_in[w] = next;
                        changed = true;
                    }
                }
                if (changed) push_work(succ);
            }
        }
    }

    for (Index b = 0; b < num_blocks; ++b) {
        if (!visited[b]) continue;
        std::memcpy(state.data(), &in_init[b * words], words * sizeof(std::uint64_t));
        for (Index pc = blocks[b].begin; pc < blocks[b].end; ++pc) {
            const Instruction& inst = fn.code[pc];
            if (inst.op != Op::Drop) {
                for (Index a : inst.args) {
                    if (!test_bit(state.data(), a)) {
                        return make_error("V3", fi, fn.name, pc, inst.pos,
                                          "read of potentially uninitialized slot %" + std::to_string(a));
                    }
                }
            }
            if (inst.dst != none) set_bit(state.data(), inst.dst);
        }
    }

    if (fn.owners.empty()) return std::nullopt;

    // Rule V4: forward may-hold-value (union on merge) using the shared ownership-transfer table.
    std::vector<std::uint64_t> in_live(num_blocks * words, 0);
    for (Index s = 0; s < fn.parameters; ++s) {
        if (owner_mask[s]) set_bit(in_live.data(), s);
    }

    std::fill(visited.begin(), visited.end(), 0);
    std::fill(in_work.begin(), in_work.end(), 0);
    head = tail = 0;
    visited[0] = 1;
    push_work(0);
    while (head != tail) {
        const Index b = ring[head];
        if (++head == ring.size()) head = 0;
        in_work[b] = 0;
        std::memcpy(state.data(), &in_live[b * words], words * sizeof(std::uint64_t));
        for (Index pc = blocks[b].begin; pc < blocks[b].end; ++pc) {
            const Instruction& inst = fn.code[pc];
            for (std::size_t k = 0; k < inst.args.size(); ++k) {
                if (arg_transfers_ownership(m, fn, inst, k)) {
                    clear_bit(state.data(), inst.args[k]);
                }
            }
            if (inst.dst != none && owner_mask[inst.dst]) {
                set_bit(state.data(), inst.dst);
            }
        }
        for (Index succ : blocks[b].succs) {
            std::uint64_t* succ_in = &in_live[succ * words];
            if (!visited[succ]) {
                visited[succ] = 1;
                std::memcpy(succ_in, state.data(), words * sizeof(std::uint64_t));
                push_work(succ);
            } else {
                bool changed = false;
                for (std::size_t w = 0; w < words; ++w) {
                    const std::uint64_t next = succ_in[w] | state[w];
                    if (next != succ_in[w]) {
                        succ_in[w] = next;
                        changed = true;
                    }
                }
                if (changed) push_work(succ);
            }
        }
    }

    std::vector<std::uint8_t> repl_escape_mask;
    if (fi == 0 && !m.repl_binding_outputs.empty()) {
        repl_escape_mask.assign(num_slots, 0);
        for (Index out_slot : m.repl_binding_outputs) repl_escape_mask[out_slot] = 1;
    }
    for (Index b = 0; b < num_blocks; ++b) {
        if (!visited[b]) continue;
        std::memcpy(state.data(), &in_live[b * words], words * sizeof(std::uint64_t));
        for (Index pc = blocks[b].begin; pc < blocks[b].end; ++pc) {
            const Instruction& inst = fn.code[pc];
            for (std::size_t k = 0; k < inst.args.size(); ++k) {
                if (arg_transfers_ownership(m, fn, inst, k)) {
                    clear_bit(state.data(), inst.args[k]);
                }
            }
            if (inst.op == Op::Return || inst.op == Op::CancelReturn) {
                for (Index owner : fn.owners) {
                    if (inst.op == Op::Return && !repl_escape_mask.empty() && repl_escape_mask[owner]) continue;
                    if (test_bit(state.data(), owner)) {
                        return make_error("V4", fi, fn.name, pc, inst.pos,
                                          "owning slot %" + std::to_string(owner) + " still holds a value at return");
                    }
                }
            }
            if (inst.dst != none && owner_mask[inst.dst]) {
                set_bit(state.data(), inst.dst);
            }
        }
    }

    return std::nullopt;
}

#ifdef SALUS_MIR_VERIFY_TEST_INJECT
[[noreturn]] void throw_injected_module_violation(const Module& module, Index target_fi) {
    Module mutated = module;
    if (target_fi < mutated.functions.size()) {
        Function& tf = mutated.functions[target_fi];
        const Position p = tf.code.empty() ? tf.pos : tf.code.front().pos;
        Instruction bad{};
        bad.op = Op::Jump;
        bad.pos = p;
        bad.target = tf.code.size() + 1;
        if (tf.code.empty()) tf.code.push_back(bad);
        else tf.code[0] = bad;
        if (const auto err = verify(mutated)) {
            throw VerificationFailure{*err, mutated.sources};
        }
    }
    throw VerificationFailure{make_error("V1", none, "<module>", none, {}, "injected MIR verification failure"),
                              module.sources};
}

void maybe_inject_lowering_violation(const Module& module, bool is_repl_cell) {
    const char* raw = std::getenv("SALUS_TEST_INJECT_MIR_VIOLATION");
    if (!raw || !*raw) return;
    const std::string_view spec(raw);
    if (spec == "entry_run") return;
    static std::atomic<std::size_t> call_count{0};
    const std::size_t call_id = call_count.fetch_add(1, std::memory_order_relaxed) + 1;
    const Index default_fn = module.entry < module.functions.size() ? module.entry : 0;

    if (spec == "always") {
        throw_injected_module_violation(module, default_fn);
    }
    if (spec == "repl_cell") {
        if (is_repl_cell && !module.functions.empty()) {
            throw_injected_module_violation(module, 0);
        }
        return;
    }
    if (spec.starts_with("nth:")) {
        const std::string_view num = spec.substr(4);
        std::size_t target = 0;
        for (char c : num) {
            if (c < '0' || c > '9') return;
            target = target * 10 + static_cast<std::size_t>(c - '0');
        }
        if (target > 0 && call_id == target) {
            throw_injected_module_violation(module, default_fn);
        }
        return;
    }
    if (spec.starts_with("fn:")) {
        const std::string_view target_name = spec.substr(3);
        for (Index fi = 0; fi < module.functions.size(); ++fi) {
            if (module.functions[fi].name == target_name) {
                throw_injected_module_violation(module, fi);
            }
        }
    }
}

void maybe_inject_entry_violation(const Module& module) {
    const char* raw = std::getenv("SALUS_TEST_INJECT_MIR_VIOLATION");
    if (!raw || std::string_view(raw) != "entry_run") return;
    const Index fi = module.entry;
    const std::string fn_name = fi < module.functions.size() ? module.functions[fi].name : "<module>";
    const Position pos = fi < module.functions.size() ? module.functions[fi].pos : Position{};
    throw VerificationFailure{make_error("V_ENTRY", fi, fn_name, none, pos, "injected entry verification failure"),
                              module.sources};
}
#endif

} // namespace

std::string format_verification_failure(const VerificationFailure& failure, std::string_view resolved_file) {
    const VerificationError& err = failure.error;
    std::string file;
    if (!resolved_file.empty()) {
        file = std::string(resolved_file);
    } else if (err.pos.file < failure.sources.size() && !failure.sources[err.pos.file].empty()) {
        file = failure.sources[err.pos.file];
    } else {
        file = "<mir>";
    }
    std::string out = "salus: internal compiler error: MIR verification failed [";
    out += err.rule.empty() ? "V?" : err.rule;
    out += "] in fn '";
    out += err.function_name.empty() ? "<module>" : err.function_name;
    out += '\'';
    if (err.pc != none) {
        out += " (pc ";
        out += std::to_string(err.pc);
        out += ')';
    }
    out += " at ";
    out += file;
    out += ':';
    out += std::to_string(err.pos.line);
    out += ':';
    out += std::to_string(err.pos.column);
    out += ": ";
    out += err.message;
    return out;
}

std::optional<VerificationError> verify(const Module& module) {
    if (const auto err = verify_module_shapes(module)) return err;
    std::vector<std::uint8_t> owner_mask;
    for (Index fi = 0; fi < module.functions.size(); ++fi) {
        const Function& fn = module.functions[fi];
        if (const auto err = verify_fn_v1_v2_v5(module, fi, fn, owner_mask)) return err;
        if (const auto err = verify_fn_dataflow_v3_v4(module, fi, fn, owner_mask)) return err;
    }
    return std::nullopt;
}

std::optional<VerificationError> verify_entry(const Module& module) {
    if (module.entry >= module.functions.size()) {
        return make_error("V_ENTRY", module.entry, "<module>", none, {},
                          "module entry function index out of range");
    }
    const Function& entry = module.functions[module.entry];
    if (entry.parameters != 0) {
        return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                          "entry function must not take parameters");
    }
    if (entry.parameters > entry.slots.size()) {
        return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                          "entry function parameter count exceeds slot table size");
    }
    if (module.result_main) {
        if (!is_result_void_shape(module, entry.result)) {
            return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                              "result_main=true requires entry function returning Result<void>");
        }
    } else if (entry.result != Type::Unit && entry.result != Type::I32) {
        return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                          "entry function result type disagrees with result_main=false");
    }
    return std::nullopt;
}

std::optional<VerificationError> verify_condition_entry(const Module& module, std::size_t expected_args) {
    if (module.entry >= module.functions.size()) {
        return make_error("V_ENTRY", module.entry, "<predicate>", none, {},
                          "breakpoint condition entry index out of range");
    }
    const Function& entry = module.functions[module.entry];
    if (module.result_main) {
        return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                          "breakpoint condition cannot use result_main");
    }
    if (entry.parameters != expected_args) {
        return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                          "breakpoint condition parameter count disagrees with captured inputs");
    }
    if (entry.parameters > entry.slots.size()) {
        return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                          "breakpoint condition parameter count exceeds slot table size");
    }
    if (entry.result != Type::Bool) {
        return make_error("V_ENTRY", module.entry, entry.name, none, entry.pos,
                          "breakpoint condition must return Bool");
    }
    return std::nullopt;
}

std::optional<VerificationError> verify_repl_entry(const Module& module, bool cell) {
    if (cell) {
        if (module.functions.empty()) {
            return make_error("V_ENTRY", none, "<cell>", none, {},
                              "native REPL cell module has no entry function");
        }
        if (module.result_main) {
            return make_error("V_ENTRY", 0, module.functions[0].name, none, module.functions[0].pos,
                              "native REPL cell cannot use result_main");
        }
        if (module.entry != none && module.entry != 0) {
            return make_error("V_ENTRY", module.entry, "<cell>", none, {},
                              "native REPL cell module has unexpected entry index");
        }
        if (module.functions[0].parameters > module.functions[0].slots.size()) {
            return make_error("V_ENTRY", 0, module.functions[0].name, none, module.functions[0].pos,
                              "native REPL cell parameter count exceeds slot table size");
        }
        return std::nullopt;
    }
    if (module.entry != none) {
        if (const auto err = verify_entry(module)) return err;
    } else if (module.result_main) {
        return make_error("V_ENTRY", none, "<module>", none, {},
                          "result_main=true requires a valid entry function");
    }
    for (Index fi = 0; fi < module.functions.size(); ++fi) {
        const Function& fn = module.functions[fi];
        if (fn.parameters > fn.slots.size()) {
            return make_error("V_ENTRY", fi, fn.name, none, fn.pos,
                              "native REPL function parameter count exceeds slot table size");
        }
    }
    return std::nullopt;
}

void verify_or_throw(const Module& module, bool is_repl_cell) {
#ifdef SALUS_MIR_VERIFY_TEST_INJECT
    maybe_inject_lowering_violation(module, is_repl_cell);
#else
    (void)is_repl_cell;
#endif
    if (const auto err = verify(module)) {
        throw VerificationFailure{*err, module.sources};
    }
}

void verify_entry_or_throw(const Module& module) {
#ifdef SALUS_MIR_VERIFY_TEST_INJECT
    maybe_inject_entry_violation(module);
#endif
    if (const auto err = verify_entry(module)) {
        throw VerificationFailure{*err, module.sources};
    }
}

void verify_condition_entry_or_throw(const Module& module, std::size_t expected_args) {
    if (const auto err = verify_condition_entry(module, expected_args)) {
        throw VerificationFailure{*err, module.sources};
    }
}

void verify_repl_entry_or_throw(const Module& module, bool cell) {
    if (const auto err = verify_repl_entry(module, cell)) {
        throw VerificationFailure{*err, module.sources};
    }
}

} // namespace salus::mir
