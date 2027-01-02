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
            // Cell 캡처의 주소를 잡는 클로저 환경은 힙 객체로 둔다. 패턴이 묶은 Cell 칸은 소유자 안에서
            // 주소를 계산하므로 소유자를 옮기지 않는다. 튜플, Option, Result의 shape은 구조가 같으면 공유된다.
            if (ins.op == Op::CellAddress && ins.target != none && !ins.args.empty()) {
                const Index s = ins.args.at(0);
                if (s < fn.slots.size() && fn.slots[s].kind == Type::Struct && fn.slots[s].shape < ns &&
                    module.structures[fn.slots[s].shape].is_closure) {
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
                        if (ins.op == Op::Spawn && module.owns(callee.slots[p]) &&
                            !FunctionEmitter::has_owner_param(callee, p)) {
                            continue;
                        }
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


void FunctionEmitter::forbid_class_c_alloc(Position pos, std::string_view what) const {
    if (!fn_.class_c_no_alloc) return;
    const Position where = pos.line > 0 ? pos : fn_.pos;
    throw Diagnostic{
        where, "E_PROFILE",
        "implicit dynamic allocation (" + std::string(what) +
            ") is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
}

void FunctionEmitter::line(std::string_view text) {
    out_ << "  " << text;
    if (current_dbg_loc_ != 0) out_ << ", !dbg !" << current_dbg_loc_;
    out_ << '\n';
}

salus::native::OwnedChild FunctionEmitter::child_kind_of(Type type) const {
    using salus::native::OwnedChild;
    if (owns_type(type) && !ctx_.unboxed.is_unboxed(type)) return OwnedChild::Owned;
    if (is_boxed_copy_array(type)) return OwnedChild::SharedArray;
    if (is_counted_text(type)) return OwnedChild::SharedText;
    return OwnedChild::Scalar;
}

bool FunctionEmitter::is_arc_type(const Module& module, Type type) {
    return type.kind == Type::Struct && type.shape < module.structures.size() &&
           module.structures[type.shape].is_arc;
}

std::string FunctionEmitter::temp() { return "%t" + std::to_string(next_temp_++); }

std::string FunctionEmitter::fresh_label() { return "b" + std::to_string(next_label_++); }

void FunctionEmitter::start_block(std::string_view label) {
    out_ << label << ":\n";
    open_ = true;
}

bool FunctionEmitter::owns_type(Type type) const { return ctx_.module.owns(type); }

bool FunctionEmitter::is_copy_array(Type type) const { return is_array(type) && !owns_type(type); }

bool FunctionEmitter::is_boxed_copy_array(Type type) const { return is_copy_array(type) && !ctx_.unboxed.is_unboxed(type); }

bool FunctionEmitter::is_counted_text(Type type) const { return ctx_.dynamic_text && is_text_like(type); }

bool FunctionEmitter::is_counted(Type type) const { return is_boxed_copy_array(type) || is_counted_text(type); }

bool FunctionEmitter::is_unboxed_borrowed_slot(Index s) const {
    return s < fn_.slots.size() && ctx_.unboxed.is_unboxed(fn_.slots[s]) &&
           ((owns_type(fn_.slots[s]) && !owner_slot_[s]) || place_ref_slot_[s]);
}

std::string FunctionEmitter::val_llvm_type(Type t) const { return ctx_.unboxed.val_type(t); }

std::string FunctionEmitter::slot_llvm_type(Index s) const {
    if (is_unboxed_borrowed_slot(s)) return "ptr";
    return val_llvm_type(fn_.slots[s]);
}

bool FunctionEmitter::has_owner_param(const Function& fn, Index p) {
    return std::find(fn.owners.begin(), fn.owners.end(), p) != fn.owners.end();
}

bool FunctionEmitter::is_unboxed_param_borrowed(const Function& fn, Index p) const {
    return p < fn.slots.size() && owns_type(fn.slots[p]) && ctx_.unboxed.is_unboxed(fn.slots[p]) && !has_owner_param(fn, p);
}

bool FunctionEmitter::is_unboxed_indirect(Type t) const {
    return ctx_.unboxed.is_unboxed(t) && ctx_.unboxed.size_of(t) > kIndirectUnboxedThreshold;
}

bool FunctionEmitter::is_unboxed_indirect_param(const Function& fn, Index p) const {
    return p < fn.slots.size() && !is_unboxed_param_borrowed(fn, p) && is_unboxed_indirect(fn.slots[p]);
}

bool FunctionEmitter::is_unboxed_indirect_ret(const Function& fn) const {
    return fn.result != Type::Unit && !fn.result_borrowed && is_unboxed_indirect(fn.result);
}

std::string FunctionEmitter::param_llvm_type(const Function& fn, Index p) const {
    if (is_unboxed_param_borrowed(fn, p) || is_unboxed_indirect_param(fn, p)) return "ptr";
    return val_llvm_type(fn.slots[p]);
}

std::string FunctionEmitter::ret_llvm_type(const Function& fn) const {
    if (is_unboxed_indirect_ret(fn)) return "void";
    if (fn.result != Type::Unit && owns_type(fn.result) && ctx_.unboxed.is_unboxed(fn.result) && fn.result_borrowed)
        return "ptr";
    return val_llvm_type(fn.result);
}

std::string FunctionEmitter::coro_result_storage_type(const Function& fn) const {
    if (fn.result == Type::Unit) return "i8";
    if (owns_type(fn.result) && ctx_.unboxed.is_unboxed(fn.result) && fn.result_borrowed)
        return "ptr";
    return val_llvm_type(fn.result);
}

void FunctionEmitter::emit_unbox_temp_allocas() {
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

void FunctionEmitter::emit_unboxed_copy(std::string_view dst_ptr, std::string_view src_ptr, Type t) {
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

void FunctionEmitter::emit_clear_unboxed_at(std::string_view ptr_val, Type t) {
    if (!ctx_.unboxed.type_needs_drop(t)) return;
    const std::string sym = ctx_.unboxed_uses.record_clear(ctx_.unboxed, t);
    line("call void " + sym + "(ptr " + std::string(ptr_val) + ")");
}

void FunctionEmitter::emit_drop_unboxed_at(std::string_view ptr_val, Type t, bool in_lpad) {
    if (!ctx_.unboxed.type_needs_drop(t)) return;
    const std::string sym = ctx_.unboxed_uses.record_drop(ctx_.unboxed, t);
    const std::string args = "ptr " + std::string(ptr_val) + ", i32 %depth";
    if (in_lpad) line("call void " + sym + "(" + args + ")");
    else throwing_call("void", sym, args);
}

std::string FunctionEmitter::unboxed_ptr(Index s) {
    if (is_unboxed_borrowed_slot(s)) {
        const std::string p = temp();
        line(p + " = load ptr, ptr " + slot_name(s));
        return p;
    }
    return slot_name(s);
}

std::string FunctionEmitter::load_unboxed_val(Index s) {
    const Type t = slot_type(s);
    const std::string p = unboxed_ptr(s);
    const std::string val = temp();
    line(val + " = load " + val_llvm_type(t) + ", ptr " + p);
    return val;
}

std::string FunctionEmitter::load_value(Index s) {
    if (ctx_.unboxed.is_unboxed(slot_type(s))) return load_unboxed_val(s);
    return load(s);
}

void FunctionEmitter::store_borrowed_ptr(Index dst, std::string_view ptr_val) {
    if (!is_unboxed_borrowed_slot(dst)) invalid("expected borrowed unboxed destination slot");
    line("store ptr " + std::string(ptr_val) + ", ptr " + slot_name(dst));
}

void FunctionEmitter::store_unboxed_owned(Index dst, Type type, std::string_view val) {
    if (dst == none) return;
    if (slot_type(dst) != type) invalid("unboxed store type mismatch");
    if (is_unboxed_borrowed_slot(dst)) invalid("cannot store value directly into borrowed slot");
    line("store " + val_llvm_type(type) + ' ' + std::string(val) + ", ptr " + slot_name(dst));
}

void FunctionEmitter::find_leaders() {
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

bool FunctionEmitter::types_match(Type a, Type b) const {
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

Type FunctionEmitter::slot_type(Index slot) const {
    if (slot >= fn_.slots.size()) {
        invalid("slot index out of range");
    }
    return fn_.slots[slot];
}

Index FunctionEmitter::arg(const Instruction& ins, std::size_t k) const {
    if (k >= ins.args.size()) {
        invalid("missing instruction operand");
    }
    const Index slot = ins.args[k];
    if (slot == none || slot_type(slot) == Type::Unit) {
        invalid("operand has no value slot");
    }
    return slot;
}

std::string FunctionEmitter::load(Index slot) {
    const std::string value = temp();
    out_ << "  " << value << " = load " << llvm_type(slot_type(slot)) << ", ptr %s" << slot;
    if (current_dbg_loc_ != 0) out_ << ", !dbg !" << current_dbg_loc_;
    out_ << '\n';
    return value;
}

void FunctionEmitter::store(Index dst, Type type, std::string_view value) {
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

void FunctionEmitter::clear(Index slot) {
    line("store ptr null, ptr " + slot_name(slot));
}

void FunctionEmitter::retain(const std::string& handle, Type type) {
    if (is_counted_text(type)) {
        ctx_.runtime.text_retain = true;
        line("call void @salus_text_retain(ptr " + handle + ")");
        return;
    }
    if (!is_boxed_copy_array(type)) invalid("retain of an uncounted value");
    ctx_.runtime.array_retain = true;
    line("call void @salus_array_retain(ptr " + handle + ")");
}

void FunctionEmitter::release(const std::string& handle, Type type) {
    if (is_counted_text(type)) {
        ctx_.runtime.text_release = true;
        line("call void @salus_text_release(ptr " + handle + ")");
        return;
    }
    if (!is_boxed_copy_array(type)) invalid("release of an uncounted value");
    ctx_.runtime.array_release = true;
    line("call void @salus_array_release(ptr " + handle + ")");
}

std::string FunctionEmitter::throwing_call(const std::string& result_type, std::string_view callee,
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

void FunctionEmitter::drop_owned(const std::string& handle) {
    ctx_.runtime.owned_drop = true;
    const auto args = "ptr " + handle + ", i32 %depth";
    if (ctx_.repl) throwing_call("void", "@salus_repl_owned_drop", args + ", i32 0");
    else throwing_call("void", "@salus_owned_drop", args);
}

void FunctionEmitter::assign(Index dst, Type type, const std::string& value, bool owned) {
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

void FunctionEmitter::place_owned(Index dst, Type type, const std::string& handle) {
    if (dst == none) {
        drop_owned(handle);
        return;
    }
    store(dst, type, handle);
}

std::pair<std::string, std::string> FunctionEmitter::text_parts(const std::string& text) {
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

void FunctionEmitter::hit(std::string_view point, Position pos) {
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

void FunctionEmitter::fail_ptr(Position pos, const std::string& text) {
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

void FunctionEmitter::fail(Position pos, std::string_view message) {
    fail_ptr(pos, ctx_.pool.c_string(message));
}

void FunctionEmitter::check(const std::string& ok, Position pos, std::string_view panic, std::string_view message) {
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

std::string FunctionEmitter::finite_f64(const std::string& value) {
    ctx_.runtime.fabs = true;
    const std::string magnitude = temp();
    const std::string finite = temp();
    line(magnitude + " = call double @llvm.fabs.f64(double " + value + ")");
    line(finite + " = fcmp olt double " + magnitude + ", " +
         double_bits(std::numeric_limits<double>::infinity()));
    return finite;
}

void FunctionEmitter::require_finite(const std::string& value, Position pos, std::string_view message) {
    check(finite_f64(value), pos, "", message);
}

void FunctionEmitter::require_finite32(const std::string& value, Position pos, std::string_view message) {
    const std::string bits = temp();
    const std::string exponent = temp();
    const std::string finite = temp();
    line(bits + " = bitcast float " + value + " to i32");
    line(exponent + " = and i32 " + bits + ", 2139095040"); // IEEE binary32 exponent bits
    line(finite + " = icmp ne i32 " + exponent + ", 2139095040");
    check(finite, pos, "", message);
}

std::string FunctionEmitter::extend_unsigned(Index src, Type target) {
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


} // namespace salus::mir::llvm_codegen
