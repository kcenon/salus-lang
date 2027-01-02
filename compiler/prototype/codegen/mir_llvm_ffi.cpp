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


void FunctionEmitter::marshal_boxed_struct_to_c(const std::string& obj_ptr, Type struct_ty, const std::string& c_ptr) {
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

void FunctionEmitter::marshal_boxed_array_to_c(const std::string& arr_handle, Type arr_ty, const std::string& c_ptr) {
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

void FunctionEmitter::marshal_c_to_boxed_struct(const std::string& c_ptr, Type struct_ty, const std::string& obj_ptr) {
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

void FunctionEmitter::marshal_c_to_boxed_array(const std::string& c_ptr, Type arr_ty, const std::string& slot_cell) {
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

void FunctionEmitter::ref_address(const Instruction& ins) {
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

// 소유자 안에 있는 필드 칸의 주소. 대여한 unboxed 슬롯은 소유자를 가리키므로 사본의 주소가 되지 않는다.
std::string FunctionEmitter::field_address(Index base, std::int64_t variant, Index field) {
    const Type raw_base_t = slot_type(base);
    const bool from_ref = raw_base_t.kind == Type::Ref;
    const Type base_t = from_ref ? ctx_.module.refs.at(raw_base_t.shape).element : raw_base_t;
    std::string cell;
    if (ctx_.unboxed.is_unboxed_struct(base_t)) {
        const auto& st = ctx_.unboxed.structs[base_t.shape];
        const std::string& gep_ty =
            st.is_enum ? st.variant_types.at(static_cast<std::size_t>(variant)) : st.llvm_type;
        const std::string struct_ptr = from_ref ? load(base) : unboxed_ptr(base);
        cell = temp();
        line(cell + " = getelementptr inbounds " + gep_ty + ", ptr " + struct_ptr +
             ", i32 0, i32 " + std::to_string(field));
    } else {
        std::string obj_handle;
        if (from_ref) {
            const std::string ref_ptr = load(base);
            obj_handle = temp();
            line(obj_handle + " = load ptr, ptr " + ref_ptr);
        } else {
            obj_handle = load(base);
        }
        cell = owned_cell(obj_handle, std::to_string(field));
    }
    return cell;
}

void FunctionEmitter::ref_field(const Instruction& ins) {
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
    if (ctx_.module.refs[dst_t.shape].element != sh.layout(ins.integer).at(ins.target))
        invalid("RefField element type mismatch");
    store(ins.dst, dst_t, field_address(base, ins.integer, ins.target));
}

void FunctionEmitter::ref_index(const Instruction& ins) {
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

void FunctionEmitter::ref_read(const Instruction& ins) {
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

void FunctionEmitter::ref_write(const Instruction& ins) {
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

void FunctionEmitter::raw_ptr_from_ref(const Instruction& ins) {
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

void FunctionEmitter::raw_ptr_read(const Instruction& ins) {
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

void FunctionEmitter::raw_ptr_write(const Instruction& ins) {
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

void FunctionEmitter::slice_from_raw_parts(const Instruction& ins) {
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

void FunctionEmitter::fn_ref(const Instruction& ins) {
    if (ctx_.repl) throw std::runtime_error("native REPL module requires unsupported function pointer operation");
    if (ins.target >= ctx_.module.functions.size()) invalid("FnRef target out of range");
    const Type dst_t = slot_type(ins.dst);
    if (dst_t.kind != Type::FnPtr) invalid("FnRef destination must be FnPtr");
    store(ins.dst, dst_t, function_symbol(ins.target));
}

void FunctionEmitter::call_indirect(const Instruction& ins) {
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

void FunctionEmitter::call(const Instruction& ins) {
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

void FunctionEmitter::repl_call(const Instruction& ins, const Function& callee, const std::vector<std::string>& values,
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

void FunctionEmitter::print_call(const char* symbol, const std::string& args) {
    if (ctx_.repl) throwing_call("void", symbol, args);
    else line("call void " + std::string(symbol) + '(' + args + ')');
}

void FunctionEmitter::print(const Instruction& ins) {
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

void FunctionEmitter::format(const Instruction& ins) {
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

void FunctionEmitter::live_call(const Instruction& ins) {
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

void FunctionEmitter::text_call(const Instruction& ins, const char* callee, bool& used, Type result,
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

void FunctionEmitter::emit_extern_call(const Instruction& ins) {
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
    const bool is_https_bounded_secret = (ext.name == "salus_rt_https_request_bounded_secret");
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
    std::string https_secret_token_cstr;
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
                if (is_https_bounded_secret && i == 6) https_secret_token_cstr = cptr;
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
    if (is_https_bounded_secret) {
        const std::string has_nul = temp();
        const std::string bad_nul = temp();
        const std::string bad_lbl = fresh_label();
        const std::string ok_lbl = fresh_label();
        const std::string done_lbl = fresh_label();
        line(has_nul + " = call i32 @salus_secret_cstr_has_nul(ptr " + https_secret_token_cstr + ")");
        line(bad_nul + " = icmp ne i32 " + has_nul + ", 0");
        line("br i1 " + bad_nul + ", label %" + bad_lbl + ", label %" + ok_lbl);
        start_block(bad_lbl);
        line("br label %" + done_lbl);
        start_block(ok_lbl);
        const std::string call_res = temp();
        save_fenv();
        line(call_res + " = call i32 @" + ext.name + "(" + args + ")");
        restore_fenv();
        line("br label %" + done_lbl);
        start_block(done_lbl);
        const std::string res = temp();
        line(res + " = phi i32 [ -10, %" + bad_lbl + " ], [ " + call_res + ", %" + ok_lbl + " ]");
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

void FunctionEmitter::emit_audit(const Instruction& ins) {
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

} // namespace salus::mir::llvm_codegen
