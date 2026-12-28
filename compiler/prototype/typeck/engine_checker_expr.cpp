#include "engine_checker.hpp"

namespace salus::engine_detail {

namespace {

bool is_int_kind(Kind kind) noexcept {
    return is_signed_integer(kind) || is_unsigned_integer(kind);
}

bool is_float_kind(Kind kind) noexcept {
    return kind == Kind::Number || kind == Kind::Float32;
}

bool contains_infer_var_impl(const Type& type, std::unordered_set<const StructInfo*>* seen = nullptr) {
    if (type.is_numeric_var()) return true;
    if (type.type_id.valid()) return false;
    if (type.element && contains_infer_var_impl(*type.element, seen)) return true;
    if (type.kind == Kind::FnPtr && type.fn_sig) {
        if (contains_infer_var_impl(type.fn_sig->result, seen)) return true;
        for (const Type& p : type.fn_sig->params) {
            if (contains_infer_var_impl(p, seen)) return true;
        }
        return false;
    }
    if (type.kind != Kind::Struct && type.kind != Kind::Closure && type.kind != Kind::RangeValue)
        return false;
    if (!type.structure) return false;
    std::unordered_set<const StructInfo*> local_seen;
    if (!seen) seen = &local_seen;
    if (!seen->insert(type.structure).second) return false;
    const StructInfo& info = *type.structure;
    for (const Type& f : info.fields) {
        if (contains_infer_var_impl(f, seen)) return true;
    }
    if (const Type* vec_elem = info.vector_element()) {
        if (contains_infer_var_impl(*vec_elem, seen)) return true;
    }
    if (const Type* sync = info.sync_payload()) {
        if (contains_infer_var_impl(*sync, seen)) return true;
    }
    if (const ClosureInfo* future = info.owned_future()) {
        if (contains_infer_var_impl(future->future_result, seen)) return true;
    }
    if (info.type_argument) {
        for (const Type& a : info.all_type_arguments()) {
            if (contains_infer_var_impl(a, seen)) return true;
        }
    }
    for (const auto& v : info.variants) {
        for (const Type& f : v.fields) {
            if (contains_infer_var_impl(f, seen)) return true;
        }
    }
    return false;
}

void cleanup_ephemeral_infer_wrappers(Analysis& analysis) {
    auto erase_if_infer = [&](auto& table) {
        std::erase_if(table, [&](const auto& entry) {
            return contains_infer_var_impl(struct_type(entry.second.info));
        });
    };
    erase_if_infer(analysis.explicit_results);
    erase_if_infer(analysis.options);
    erase_if_infer(analysis.arcs);
    erase_if_infer(analysis.boxes);
    erase_if_infer(analysis.mutexes);
    erase_if_infer(analysis.mutex_guards);
    erase_if_infer(analysis.rwlocks);
    erase_if_infer(analysis.rwlock_read_guards);
    erase_if_infer(analysis.rwlock_write_guards);
    erase_if_infer(analysis.tuples);
    erase_if_infer(analysis.vectors);
    for (auto& [_, instances] : analysis.structure_instances) {
        std::erase_if(instances, [&](const auto& entry) {
            return contains_infer_var_impl(struct_type(entry.second));
        });
    }
}

} // namespace

bool Checker::allows_infer_kind(const InferVar& var, Kind kind) noexcept {
    if (var.float_var) return is_float_kind(kind);
    if (var.unit_int) return kind == Kind::Number || kind == Kind::Float32 || kind == Kind::Int32 || kind == Kind::Int64;
    if (var.int_only) return is_int_kind(kind);
    return is_int_kind(kind) || is_float_kind(kind);
}

std::string Checker::format_display_type(const Type& raw, std::unordered_set<const StructInfo*>& seen) const {
    if (raw.type_id.valid()) return type_text(raw);
    if (raw.is_numeric_var()) {
        const Type resolved = resolve_type_vars(raw);
        if (resolved.is_numeric_var()) return type_text(default_type_of_var(resolved.infer_var));
        return type_text(resolved);
    }
    const Type& t = raw;
    if (t.kind == Kind::Array && t.element) {
        return "[" + format_display_type(*t.element, seen) + "; " + std::to_string(t.length) + "]";
    }
    if (t.kind == Kind::Slice && t.element) {
        return std::string(t.is_mutable_slice() ? "&mut [" : "&[") +
               format_display_type(*t.element, seen) + "]";
    }
    if (t.kind == Kind::RawPtr && t.element) {
        return std::string(t.is_mutable_ptr() ? "*mut " : "*const ") +
               format_display_type(*t.element, seen);
    }
    if (t.kind == Kind::Ref && t.element && !t.is_str_ref()) {
        return std::string(t.is_mut() ? "&mut " : "&") + format_display_type(*t.element, seen);
    }
    if (t.kind == Kind::FnPtr && t.fn_sig) {
        std::string out = "fn(";
        for (std::size_t i = 0; i < t.fn_sig->params.size(); ++i) {
            if (i) out += ", ";
            out += format_display_type(t.fn_sig->params[i], seen);
        }
        out += ")";
        if (t.fn_sig->result.kind != Kind::Void) {
            out += " -> " + format_display_type(t.fn_sig->result, seen);
        }
        return out;
    }
    if (t.kind == Kind::Phi) {
        return "Phi<" + format_display_type(phi_inner(t), seen) + ">";
    }
    if (t.kind == Kind::Secret) {
        return "Secret<" + format_display_type(secret_inner(t), seen) + ">";
    }
    if (t.kind == Kind::Channel) {
        return "Channel<" + format_display_type(channel_element(t), seen) + ">";
    }
    if (t.kind == Kind::Cell) {
        return "Cell<" + format_display_type(cell_element(t), seen) + ">";
    }
    if (t.kind == Kind::Struct && t.structure) {
        const StructInfo& info = *t.structure;
        if (!seen.insert(&info).second) return type_text(t);
        if (info.is_tuple()) {
            std::string out = "(";
            for (std::size_t i = 0; i < info.fields.size(); ++i) {
                if (i) out += ", ";
                out += format_display_type(info.fields[i], seen);
            }
            return out + ")";
        }
        if (is_option(t)) {
            return "Option<" + format_display_type(option_payload(info), seen) + ">";
        }
        if (is_checked_result(t)) {
            const std::string ok = format_display_type(result_success_type(info), seen);
            const Type& err = result_error_type(info);
            if (err.structure == checked_error_type().structure) return "Result<" + ok + ">";
            return "Result<" + ok + ", " + format_display_type(err, seen) + ">";
        }
        if (const Type* vec_elem = info.vector_element()) {
            return "Vec<" + format_display_type(*vec_elem, seen) + ">";
        }
        if (info.is_arc() && !info.fields.empty()) {
            return "Arc<" + format_display_type(info.fields.front(), seen) + ">";
        }
        if (info.is_box() && !info.fields.empty()) {
            return "Box<" + format_display_type(info.fields.front(), seen) + ">";
        }
        if (info.sync_kind() != SyncKind::None && info.sync_payload()) {
            const char* prefix = "Mutex<";
            switch (info.sync_kind()) {
            case SyncKind::Mutex: prefix = "Mutex<"; break;
            case SyncKind::MutexGuard: prefix = "MutexGuard<"; break;
            case SyncKind::RwLock: prefix = "RwLock<"; break;
            case SyncKind::RwLockReadGuard: prefix = "RwLockReadGuard<"; break;
            case SyncKind::RwLockWriteGuard: prefix = "RwLockWriteGuard<"; break;
            case SyncKind::None: break;
            }
            return std::string(prefix) + format_display_type(*info.sync_payload(), seen) + ">";
        }
    }
    return type_text(t);
}

std::uint32_t Checker::find_var(std::uint32_t id) const {
    if (!infer_ctx_ || id == 0 || id >= infer_ctx_->vars.size()) return 0;
    std::uint32_t root = id;
    while (infer_ctx_->vars[root].parent != 0) root = infer_ctx_->vars[root].parent;
    while (infer_ctx_->vars[id].parent != 0) {
        const std::uint32_t next = infer_ctx_->vars[id].parent;
        infer_ctx_->vars[id].parent = root;
        id = next;
    }
    return root;
}

Type Checker::fresh_int_var(InferFlavor flavor, Unit unit, bool quantity, Position pos) const {
    if (!infer_ctx_) {
        if (flavor == InferFlavor::Int) return simple_type(Kind::Int32);
        return number_type(std::move(unit), quantity);
    }
    const auto id = static_cast<std::uint32_t>(infer_ctx_->vars.size());
    InferVar var;
    var.float_var = flavor == InferFlavor::Float;
    var.unit_int = flavor == InferFlavor::UnitInt;
    var.quantity = quantity;
    var.unit = unit;
    var.default_kind = flavor == InferFlavor::Int ? Kind::Int32 : Kind::Number;
    var.origin = pos;
    infer_ctx_->vars.push_back(std::move(var));
    Type type = number_type(std::move(unit), quantity);
    type.kind = flavor == InferFlavor::Float ? Kind::FloatVar : Kind::IntVar;
    type.infer_var = id;
    return type;
}

Type Checker::fresh_float_var(Unit unit, bool quantity, Position pos) const {
    return fresh_int_var(InferFlavor::Float, std::move(unit), quantity, pos);
}

void Checker::mark_bound_to_local(const Type& type) const {
    if (!infer_ctx_) return;
    std::unordered_set<const StructInfo*> seen;
    auto walk = [&](auto& self, const Type& cur) -> void {
        if (cur.type_id.valid()) return;
        if (cur.is_numeric_var()) {
            const std::uint32_t root = find_var(cur.infer_var);
            if (root != 0 && !infer_ctx_->vars[root].concrete) {
                infer_ctx_->vars[root].bound_to_local = true;
            }
            return;
        }
        if (cur.element) self(self, *cur.element);
        if (cur.kind == Kind::FnPtr && cur.fn_sig) {
            self(self, cur.fn_sig->result);
            for (const Type& p : cur.fn_sig->params) self(self, p);
        }
        if ((cur.kind == Kind::Struct || cur.kind == Kind::Closure ||
             cur.kind == Kind::RangeValue) && cur.structure) {
            if (!seen.insert(cur.structure).second) return;
            const StructInfo& info = *cur.structure;
            for (const Type& f : info.fields) self(self, f);
            if (const Type* vec_elem = info.vector_element()) self(self, *vec_elem);
            if (const Type* sync = info.sync_payload()) self(self, *sync);
            if (const ClosureInfo* future = info.owned_future()) self(self, future->future_result);
            if (info.type_argument) {
                for (const Type& a : info.all_type_arguments()) self(self, a);
            }
            for (const auto& v : info.variants) {
                for (const Type& f : v.fields) self(self, f);
            }
        }
    };
    walk(walk, type);
}

bool Checker::contains_infer_var(const Type& type) const {
    return contains_infer_var_impl(type);
}

Type Checker::resolve_type_vars(const Type& type) const {
    if (!infer_ctx_ || type.type_id.valid()) return type;
    auto walk = [&](auto& self, const Type& cur, bool& changed) -> Type {
        if (cur.type_id.valid()) return cur;
        if (cur.is_numeric_var()) {
            const std::uint32_t root = find_var(cur.infer_var);
            if (root == 0) return cur;
            const InferVar& var = infer_ctx_->vars[root];
            if (var.concrete) {
                changed = true;
                Type out = *var.concrete;
                out.quantity = out.quantity || cur.quantity;
                out.text_loans = cur.text_loans;
                if (out.quantity != var.concrete->quantity) out.type_id = {};
                return out;
            }
            const Kind want_kind = var.float_var ? Kind::FloatVar : Kind::IntVar;
            const bool want_qty = var.quantity || cur.quantity;
            if (cur.kind == want_kind && cur.infer_var == root && cur.quantity == want_qty && cur.unit == var.unit) {
                return cur;
            }
            changed = true;
            Type out = cur;
            out.kind = want_kind;
            out.infer_var = root;
            out.quantity = want_qty;
            out.unit = var.unit;
            out.type_id = {};
            return out;
        }
        if (cur.element) {
            bool elem_changed = false;
            Type elem = self(self, *cur.element, elem_changed);
            if (!elem_changed) return cur;
            changed = true;
            Type out = cur;
            out.element = std::make_shared<const Type>(std::move(elem));
            out.type_id = {};
            return out;
        }
        if (cur.kind == Kind::FnPtr && cur.fn_sig) {
            bool fn_changed = false;
            std::vector<Type> params;
            params.reserve(cur.fn_sig->params.size());
            for (const Type& p : cur.fn_sig->params) {
                bool p_changed = false;
                params.push_back(self(self, p, p_changed));
                fn_changed = fn_changed || p_changed;
            }
            bool res_changed = false;
            Type res = self(self, cur.fn_sig->result, res_changed);
            fn_changed = fn_changed || res_changed;
            if (!fn_changed) return cur;
            changed = true;
            return fn_ptr_type(std::move(params), std::move(res));
        }
        return cur;
    };
    bool changed = false;
    return walk(walk, type, changed);
}

Type Checker::default_type_of_var(std::uint32_t root) const {
    const std::uint32_t r = find_var(root);
    if (r == 0) return simple_type(Kind::Int32);
    const InferVar& var = infer_ctx_->vars[r];
    if (var.concrete) return *var.concrete;
    if (var.float_var || var.unit_int) return number_type(var.unit, var.quantity);
    Type t = simple_type(Kind::Int32);
    t.quantity = var.quantity;
    t.unit = var.unit;
    return t;
}

Type Checker::materialize_type(const Type& type, Position pos, bool apply_default) const {
    const Position effective_pos = pos.file != 0 || pos.line != 0 ? pos : Position{};
    auto walk = [&](auto& self, const Type& raw, bool& changed) -> Type {
        if (raw.type_id.valid()) return raw;
        if (raw.is_numeric_var()) {
            const Type cur = resolve_type_vars(raw);
            if (!cur.is_numeric_var()) {
                changed = true;
                Type out = cur;
                if (!out.type_id.valid()) out.type_id = analysis_.types.intern_type(out);
                return out;
            }
            if (!apply_default) {
                if (cur.kind != raw.kind || cur.infer_var != raw.infer_var ||
                    cur.quantity != raw.quantity || !(cur.unit == raw.unit)) {
                    changed = true;
                }
                return cur;
            }
            const std::uint32_t root = find_var(cur.infer_var);
            Type concrete = default_type_of_var(root);
            if (root != 0 && !infer_ctx_->vars[root].concrete) {
                infer_ctx_->vars[root].concrete = concrete;
                materialize_var_literals(root, concrete);
            }
            concrete.quantity = concrete.quantity || cur.quantity;
            concrete.text_loans = raw.text_loans;
            concrete.type_id = analysis_.types.intern_type(concrete);
            changed = true;
            return concrete;
        }
        const Type& cur = raw;
        Type out = cur;
        bool rebuilt = false;
        if (cur.kind == Kind::Ref && cur.element && !cur.is_str_ref()) {
            bool c = false;
            Type elem = self(self, *cur.element, c);
            if (c) {
                out = ref_type(std::move(elem), cur.mutability);
                rebuilt = true;
            }
        } else if (cur.kind == Kind::FnPtr && cur.fn_sig) {
            bool c = false;
            std::vector<Type> params;
            params.reserve(cur.fn_sig->params.size());
            for (const Type& p : cur.fn_sig->params) {
                bool pc = false;
                params.push_back(self(self, p, pc));
                c = c || pc;
            }
            bool rc = false;
            Type res = self(self, cur.fn_sig->result, rc);
            c = c || rc;
            if (c) {
                out = fn_ptr_type(std::move(params), std::move(res));
                rebuilt = true;
            }
        } else if (cur.kind == Kind::Slice && cur.element) {
            bool c = false;
            Type elem = self(self, *cur.element, c);
            if (c) {
                out = slice_type(std::move(elem), cur.is_mutable_slice());
                rebuilt = true;
            }
        } else if (cur.kind == Kind::RawPtr && cur.element) {
            bool c = false;
            Type elem = self(self, *cur.element, c);
            if (c) {
                out = raw_ptr_type(std::move(elem), cur.is_mutable_ptr());
                rebuilt = true;
            }
        } else if (cur.kind == Kind::Array && cur.element) {
            bool c = false;
            Type elem = self(self, *cur.element, c);
            if (c) {
                out = array_type(std::move(elem), cur.length, effective_pos);
                rebuilt = true;
            }
        } else if (cur.kind == Kind::Phi) {
            bool c = false;
            Type inner = self(self, phi_inner(cur), c);
            if (c) {
                out = phi_type(std::move(inner));
                rebuilt = true;
            }
        } else if (cur.kind == Kind::Secret) {
            bool c = false;
            Type inner = self(self, secret_inner(cur), c);
            if (c) {
                out = secret_type(std::move(inner));
                rebuilt = true;
            }
        } else if (cur.kind == Kind::Channel) {
            bool c = false;
            Type inner = self(self, channel_element(cur), c);
            if (c) {
                out = channel_type(std::move(inner));
                rebuilt = true;
            }
        } else if (cur.kind == Kind::Cell) {
            bool c = false;
            Type inner = self(self, cell_element(cur), c);
            if (c) {
                out = cell_type(std::move(inner));
                rebuilt = true;
            }
        } else if (cur.kind == Kind::Struct && cur.structure) {
            const StructInfo& info = *cur.structure;
            if (info.is_tuple()) {
                bool c = false;
                std::vector<Type> fields;
                fields.reserve(info.fields.size());
                for (const Type& f : info.fields) {
                    bool fc = false;
                    fields.push_back(self(self, f, fc));
                    c = c || fc;
                }
                if (c) {
                    out = struct_type(tuple_type(std::move(fields), effective_pos));
                    rebuilt = true;
                }
            } else if (is_option(cur)) {
                bool c = false;
                Type inner = self(self, option_payload(info), c);
                if (c) {
                    out = struct_type(option_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (is_checked_result(cur)) {
                bool okc = false;
                bool errc = false;
                Type ok = self(self, result_success_type(info), okc);
                Type err = self(self, result_error_type(info), errc);
                if (okc || errc) {
                    out = struct_type(*explicit_result(std::move(ok), std::move(err), effective_pos));
                    rebuilt = true;
                }
            } else if (const Type* vec_elem = info.vector_element()) {
                bool c = false;
                Type inner = self(self, *vec_elem, c);
                if (c) {
                    const StructInfo* vec_info = vector_type_of(std::move(inner), effective_pos);
                    if (vec_info) {
                        out = struct_type(*vec_info);
                        rebuilt = true;
                    }
                }
            } else if (info.is_arc() && !info.fields.empty()) {
                bool c = false;
                Type inner = self(self, info.fields.front(), c);
                if (c) {
                    out = struct_type(arc_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (info.is_box() && !info.fields.empty()) {
                bool c = false;
                Type inner = self(self, info.fields.front(), c);
                if (c) {
                    out = struct_type(box_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (info.sync_kind() == SyncKind::Mutex && info.sync_payload()) {
                bool c = false;
                Type inner = self(self, *info.sync_payload(), c);
                if (c) {
                    out = struct_type(mutex_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (info.sync_kind() == SyncKind::MutexGuard && info.sync_payload()) {
                bool c = false;
                Type inner = self(self, *info.sync_payload(), c);
                if (c) {
                    out = struct_type(mutex_guard_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (info.sync_kind() == SyncKind::RwLock && info.sync_payload()) {
                bool c = false;
                Type inner = self(self, *info.sync_payload(), c);
                if (c) {
                    out = struct_type(rwlock_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (info.sync_kind() == SyncKind::RwLockReadGuard && info.sync_payload()) {
                bool c = false;
                Type inner = self(self, *info.sync_payload(), c);
                if (c) {
                    out = struct_type(rwlock_read_guard_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (info.sync_kind() == SyncKind::RwLockWriteGuard && info.sync_payload()) {
                bool c = false;
                Type inner = self(self, *info.sync_payload(), c);
                if (c) {
                    out = struct_type(rwlock_write_guard_type(std::move(inner), effective_pos));
                    rebuilt = true;
                }
            } else if (info.type_argument) {
                bool c = false;
                std::vector<Type> args;
                for (const Type& a : info.all_type_arguments()) {
                    bool ac = false;
                    args.push_back(self(self, a, ac));
                    c = c || ac;
                }
                if (c) {
                    out = struct_type(structure_instance(info, std::move(args), effective_pos));
                    rebuilt = true;
                }
            }
        }
        if (rebuilt) {
            changed = true;
            out.text_loans = cur.text_loans;
            out.type_id = analysis_.types.intern_type(out);
            return out;
        }
        return cur;
    };
    bool changed = false;
    Type out = walk(walk, type, changed);
    out.text_loans = type.text_loans;
    if (!out.type_id.valid()) out.type_id = analysis_.types.intern_type(out);
    return out;
}

Type Checker::materialize_default(const Type& type, Position pos) const {
    if (type.type_id.valid()) return type;
    return materialize_type(type, pos, true);
}

std::string Checker::display_type(const Type& type) const {
    std::unordered_set<const StructInfo*> seen;
    return format_display_type(type, seen);
}

void Checker::set_var_int_only(std::uint32_t id, Position pos) const {
    if (!infer_ctx_) return;
    const std::uint32_t root = find_var(id);
    if (root == 0) return;
    InferVar& var = infer_ctx_->vars[root];
    if (var.float_var) {
        fail(pos, "E_TYPE", "cannot use a floating-point value in an integer-only operation");
    }
    var.int_only = true;
}

void Checker::set_var_float_only(std::uint32_t id) const {
    if (!infer_ctx_) return;
    const std::uint32_t root = find_var(id);
    if (root == 0) return;
    InferVar& var = infer_ctx_->vars[root];
    var.float_var = true;
    var.default_kind = Kind::Number;
}

void Checker::propagate_float_width(const Type& type, Kind float_kind, Position pos) const {
    if (!infer_ctx_) return;
    const Type resolved = resolve_type_vars(type);
    if (!resolved.is_numeric_var()) return;
    const std::uint32_t root = find_var(resolved.infer_var);
    if (root == 0) return;
    InferVar& var = infer_ctx_->vars[root];
    if (var.int_only) return;
    if (float_kind == Kind::Float32 && var.quantity && is_affine_unit(var.unit)) {
        fail(pos, "E_UNIT", "arithmetic on f32 temperature points is not supported");
    }
    Type concrete = number_type(var.unit, var.quantity);
    concrete.kind = float_kind;
    var.concrete = concrete;
    materialize_var_literals(root, concrete);
}

bool Checker::try_unify(const Type& expected, const Type& actual, Position pos, bool* unit_mismatch) const {
    const Type exp = resolve_type_vars(expected);
    const Type act = resolve_type_vars(actual);
    if (exp.kind == Kind::Never || act.kind == Kind::Never || same_type(exp, act)) return true;

    const auto bind_var = [&](std::uint32_t var_id, const Type& concrete_target) -> bool {
        const std::uint32_t root = find_var(var_id);
        if (root == 0) return false;
        InferVar& var = infer_ctx_->vars[root];
        if (!allows_infer_kind(var, concrete_target.kind)) return false;
        if (concrete_target.kind == Kind::Float32) {
            if (var.quantity != concrete_target.quantity || !(var.unit == concrete_target.unit)) {
                if (unit_mismatch) *unit_mismatch = true;
                return false;
            }
        } else if (concrete_target.kind == Kind::Int32 || concrete_target.kind == Kind::Int64) {
            if (var.quantity != concrete_target.quantity || !(var.unit == concrete_target.unit)) {
                if (unit_mismatch) *unit_mismatch = true;
                return false;
            }
        } else if (concrete_target.kind == Kind::Number) {
            if ((var.quantity && !concrete_target.unit.symbols.empty() && !concrete_target.quantity) ||
                (!var.quantity && concrete_target.quantity && !concrete_target.unit.symbols.empty()) ||
                !(var.unit == concrete_target.unit)) {
                if (unit_mismatch) *unit_mismatch = true;
                return false;
            }
        } else {
            if (var.quantity) {
                if (unit_mismatch) *unit_mismatch = true;
                return false;
            }
        }
        Type bound = concrete_target;
        if (concrete_target.kind == Kind::Number) {
            bound.quantity = concrete_target.quantity || var.quantity;
        }
        var.concrete = bound;
        materialize_var_literals(root, bound);
        return true;
    };

    if (exp.is_numeric_var() && act.is_numeric_var()) {
        const std::uint32_t r1 = find_var(exp.infer_var);
        const std::uint32_t r2 = find_var(act.infer_var);
        if (r1 == r2) return true;
        if (r1 == 0 || r2 == 0) return false;
        InferVar& v1 = infer_ctx_->vars[r1];
        InferVar& v2 = infer_ctx_->vars[r2];
        if ((v1.float_var && v2.int_only) || (v2.float_var && v1.int_only)) return false;
        if (!(v1.unit == v2.unit)) {
            if (unit_mismatch) *unit_mismatch = true;
            return false;
        }
        if ((v1.quantity && !v1.unit.symbols.empty() && !v2.quantity) ||
            (v2.quantity && !v2.unit.symbols.empty() && !v1.quantity)) {
            if (unit_mismatch) *unit_mismatch = true;
            return false;
        }
        std::uint32_t parent = r1;
        std::uint32_t child = r2;
        if (v1.rank < v2.rank) std::swap(parent, child);
        InferVar& p = infer_ctx_->vars[parent];
        InferVar& c = infer_ctx_->vars[child];
        if (p.rank == c.rank) ++p.rank;
        c.parent = parent;
        p.float_var = p.float_var || c.float_var;
        p.unit_int = p.unit_int || c.unit_int;
        p.int_only = p.int_only || c.int_only;
        p.bound_to_local = p.bound_to_local || c.bound_to_local;
        p.quantity = p.quantity || c.quantity;
        if (p.unit.symbols.empty()) p.unit = std::move(c.unit);
        p.default_kind = (p.float_var || p.unit_int) ? Kind::Number : Kind::Int32;
        p.sites.insert(p.sites.end(), c.sites.begin(), c.sites.end());
        c.sites.clear();
        return true;
    }
    if (act.is_numeric_var()) return bind_var(act.infer_var, exp);
    if (exp.is_numeric_var()) return bind_var(exp.infer_var, act);

    if (exp.kind != act.kind) return false;
    switch (exp.kind) {
    case Kind::Array:
        return exp.length == act.length && exp.element && act.element &&
               try_unify(*exp.element, *act.element, pos, unit_mismatch);
    case Kind::Slice:
        if (!exp.element || !act.element) return false;
        if (exp.is_mutable_slice() && !act.is_mutable_slice()) return false;
        if (leaf_type(*exp.element).quantity != leaf_type(*act.element).quantity) {
            if (unit_mismatch) *unit_mismatch = true;
            return false;
        }
        return try_unify(*exp.element, *act.element, pos, unit_mismatch);
    case Kind::RawPtr:
        return exp.mutability == act.mutability && exp.element && act.element &&
               try_unify(*exp.element, *act.element, pos, unit_mismatch);
    case Kind::Ref:
        if (exp.is_str_ref() && act.is_str_ref()) return true;
        if (!exp.element || !act.element) return false;
        if (exp.is_mut() != act.is_mut()) return false;
        if (leaf_type(*exp.element).quantity != leaf_type(*act.element).quantity ||
            leaf_type(*exp.element).owned_text != leaf_type(*act.element).owned_text) {
            if (unit_mismatch && leaf_type(*exp.element).quantity != leaf_type(*act.element).quantity) {
                *unit_mismatch = true;
            }
            return false;
        }
        return try_unify(*exp.element, *act.element, pos, unit_mismatch);
    case Kind::FnPtr: {
        if (!exp.fn_sig || !act.fn_sig || exp.fn_sig->params.size() != act.fn_sig->params.size()) return false;
        if (!try_unify(exp.fn_sig->result, act.fn_sig->result, pos, unit_mismatch)) return false;
        for (std::size_t i = 0; i < exp.fn_sig->params.size(); ++i) {
            if (!try_unify(exp.fn_sig->params[i], act.fn_sig->params[i], pos, unit_mismatch)) return false;
        }
        return true;
    }
    case Kind::Phi:
        return try_unify(phi_inner(exp), phi_inner(act), pos, unit_mismatch);
    case Kind::Secret:
        return try_unify(secret_inner(exp), secret_inner(act), pos, unit_mismatch);
    case Kind::Channel:
        return try_unify(channel_element(exp), channel_element(act), pos, unit_mismatch);
    case Kind::Cell:
        return try_unify(cell_element(exp), cell_element(act), pos, unit_mismatch);
    case Kind::Struct: {
        if (!exp.structure || !act.structure) return false;
        const StructInfo& ei = *exp.structure;
        const StructInfo& ai = *act.structure;
        if (ei.is_tuple() && ai.is_tuple() && ei.fields.size() == ai.fields.size()) {
            for (std::size_t i = 0; i < ei.fields.size(); ++i) {
                if (!try_unify(ei.fields[i], ai.fields[i], pos, unit_mismatch)) return false;
            }
            return true;
        }
        if (is_option(exp) && is_option(act)) {
            return try_unify(option_payload(ei), option_payload(ai), pos, unit_mismatch);
        }
        if (is_checked_result(exp) && is_checked_result(act)) {
            return try_unify(result_success_type(ei), result_success_type(ai), pos, unit_mismatch) &&
                   try_unify(result_error_type(ei), result_error_type(ai), pos, unit_mismatch);
        }
        if (const Type* ev = ei.vector_element()) {
            const Type* av = ai.vector_element();
            return av && try_unify(*ev, *av, pos, unit_mismatch);
        }
        if (ei.is_arc() && ai.is_arc() && !ei.fields.empty() && !ai.fields.empty()) {
            return try_unify(ei.fields.front(), ai.fields.front(), pos, unit_mismatch);
        }
        if (ei.is_box() && ai.is_box() && !ei.fields.empty() && !ai.fields.empty()) {
            return try_unify(ei.fields.front(), ai.fields.front(), pos, unit_mismatch);
        }
        if (ei.sync_kind() != SyncKind::None && ei.sync_kind() == ai.sync_kind() &&
            ei.sync_payload() && ai.sync_payload()) {
            return try_unify(*ei.sync_payload(), *ai.sync_payload(), pos, unit_mismatch);
        }
        if (ei.decl == ai.decl && ei.type_argument && ai.type_argument) {
            const auto ea = ei.all_type_arguments();
            const auto aa = ai.all_type_arguments();
            if (ea.size() != aa.size()) return false;
            for (std::size_t i = 0; i < ea.size(); ++i) {
                if (!try_unify(ea[i], aa[i], pos, unit_mismatch)) return false;
            }
            return true;
        }
        return false;
    }
    default:
        return false;
    }
}

void Checker::populate_literal_site(const LiteralSite& site, const Type& concrete) const {
    ExprInfo& expr_info = analysis_.exprs.at(site.expr);
    ExprInfo& num_info = analysis_.exprs.at(site.num_expr);
    Type resolved = concrete;
    resolved.quantity = resolved.quantity || site.quantity;
    if (resolved.unit.symbols.empty() && site.quantity) resolved.unit = site.unit;

    expr_info.i8_literal.reset();
    expr_info.i16_literal.reset();
    expr_info.i32_literal.reset();
    expr_info.i64_literal.reset();
    expr_info.unsigned_literal.reset();
    expr_info.f32_literal.reset();
    expr_info.number32 = 0.0f;
    if (site.negative) expr_info.number = 0.0;

    if (resolved.kind == Kind::Int32) {
        const std::int32_t value = parse_i32_literal(site.num_expr->text, site.negative, site.expr->pos);
        expr_info.i32_literal = value;
        if (!site.negative) num_info.i32_literal = value;
    } else if (resolved.kind == Kind::Int8 || resolved.kind == Kind::Int16) {
        const std::int64_t min_v = resolved.kind == Kind::Int8 ? std::numeric_limits<std::int8_t>::min()
                                                               : std::numeric_limits<std::int16_t>::min();
        const std::int64_t max_v = resolved.kind == Kind::Int8 ? std::numeric_limits<std::int8_t>::max()
                                                               : std::numeric_limits<std::int16_t>::max();
        const auto magnitude = parse_integer_magnitude(site.num_expr->text);
        if (!magnitude || *magnitude > static_cast<std::uint64_t>(max_v) + site.negative) {
            fail(site.expr->pos, "E_TYPE", type_text(resolved) + " literal is out of range [" +
                 std::to_string(min_v) + ", " + std::to_string(max_v) + "]");
        }
        const std::int64_t signed_val = site.negative ? -static_cast<std::int64_t>(*magnitude)
                                                      : static_cast<std::int64_t>(*magnitude);
        if (resolved.kind == Kind::Int8) expr_info.i8_literal = static_cast<std::int8_t>(signed_val);
        else expr_info.i16_literal = static_cast<std::int16_t>(signed_val);
    } else if (resolved.kind == Kind::Int64) {
        constexpr auto max = std::numeric_limits<std::int64_t>::max();
        constexpr auto min = std::numeric_limits<std::int64_t>::min();
        const auto magnitude = parse_integer_magnitude(site.num_expr->text);
        if (!magnitude || *magnitude > static_cast<std::uint64_t>(max) + site.negative) {
            fail(site.expr->pos, "E_TYPE", "i64 literal is out of range [" + std::to_string(min) + ", " +
                 std::to_string(max) + "]");
        }
        if (*magnitude > static_cast<std::uint64_t>(max)) expr_info.i64_literal = min;
        else {
            const auto value = static_cast<std::int64_t>(*magnitude);
            expr_info.i64_literal = site.negative ? -value : value;
        }
    } else if (is_unsigned_integer(resolved.kind)) {
        const auto max = unsigned_max(resolved.kind);
        const auto value = parse_integer_magnitude(site.num_expr->text);
        if (!value || *value > max || (site.negative && *value != 0)) {
            fail(site.expr->pos, "E_TYPE", type_text(resolved) + " literal is out of range [0, " +
                 std::to_string(max) + "]");
        }
        expr_info.unsigned_literal = *value;
    } else if (resolved.kind == Kind::Float32) {
        const auto value = parse_number<float>(site.num_expr->text);
        if (!value) fail(site.num_expr->pos, "E_TYPE", "malformed numeric literal; use a decimal such as 1.5 or 2e3");
        num_info.number32 = *value;
        if (!site.negative) expr_info.number32 = *value;
    } else {
        const auto value = parse_number(site.num_expr->text);
        if (!value) fail(site.num_expr->pos, "E_TYPE", "malformed numeric literal; use a decimal such as 1.5 or 2e3");
        num_info.number = *value;
        if (!site.negative) expr_info.number = *value;
    }

    resolved.type_id = analysis_.types.intern_type(resolved);
    num_info.type = resolved;
    expr_info.type = resolved;
}

void Checker::materialize_var_literals(std::uint32_t root, const Type& concrete) const {
    if (!infer_ctx_) return;
    const std::uint32_t r = find_var(root);
    if (r == 0) return;
    const auto site_indices = infer_ctx_->vars[r].sites;
    for (const std::uint32_t idx : site_indices) {
        populate_literal_site(infer_ctx_->literal_sites[idx], concrete);
    }
}

void Checker::finalize_inference(Scope* persist_scope) {
    if (!infer_ctx_ || infer_ctx_->finalizing) return;
    InferCtx& ctx = *infer_ctx_;
    ctx.finalizing = true;
    try {
        const auto run_width_links = [&] {
            bool changed = true;
            while (changed) {
                changed = false;
                for (const FloatWidthLink& link : ctx.float_width_links) {
                    const Type l = resolve_type_vars(link.lhs);
                    const Type r = resolve_type_vars(link.rhs);
                    const Type o = resolve_type_vars(link.result);
                    std::optional<Kind> float_kind;
                    for (const Type* t : {&l, &r, &o}) {
                        if (t->kind == Kind::Float32 || t->kind == Kind::Number) {
                            if (float_kind && *float_kind != t->kind) {
                                fail(link.pos, "E_TYPE", "f32 arithmetic requires two f32 operands");
                            }
                            float_kind = t->kind;
                        }
                    }
                    if (!float_kind) continue;
                    for (const Type* t : {&l, &r, &o}) {
                        if (t->is_numeric_var()) {
                            propagate_float_width(*t, *float_kind, link.pos);
                            changed = true;
                        }
                    }
                }
            }
        };

        run_width_links();

        for (std::size_t i = 1; i < ctx.vars.size(); ++i) {
            if (ctx.vars[i].parent == 0 && !ctx.vars[i].concrete) {
                ctx.vars[i].concrete = default_type_of_var(static_cast<std::uint32_t>(i));
                materialize_var_literals(static_cast<std::uint32_t>(i), *ctx.vars[i].concrete);
            }
        }

        run_width_links();

        for (const DeferredUnary& u : ctx.deferred_unaries) {
            const Type op_ty = resolve_type_vars(u.operand);
            validate_unary_types(*u.expr, u.op, op_ty, u.pos);
        }
        for (const DeferredBinary& b : ctx.deferred_binaries) {
            const Type l = materialize_default(b.lhs, b.pos);
            const Type r = materialize_default(b.rhs, b.pos);
            const Type res = validate_binary_types(*b.expr, b.op, l, r, b.pos, false);
            if (b.expr->kind == Expr::Kind::Binary) {
                auto& info = analysis_.exprs.at(b.expr);
                info.type = res;
                info.type.type_id = analysis_.types.intern_type(info.type);
            }
        }
        for (const DeferredCast& c : ctx.deferred_casts) {
            const Type src = materialize_default(c.source, c.operand->pos);
            validate_cast_types(*c.expr, *c.operand, src, c.target, c.special, false);
        }

        ctx.float_width_links.clear();
        ctx.deferred_unaries.clear();
        ctx.deferred_binaries.clear();
        ctx.deferred_casts.clear();

        const auto rebind_variant = [&](const VariantInfo*& vp, Position pos) {
            if (!vp) return;
            const auto owner_it = ctx.variant_owners.find(vp);
            if (owner_it == ctx.variant_owners.end() || !owner_it->second) return;
            const StructInfo* old_owner = owner_it->second;
            if (!contains_infer_var_impl(struct_type(*old_owner))) return;
            const std::size_t idx = static_cast<std::size_t>(vp - old_owner->variants.data());
            const StructInfo* mat_owner = materialize_type(struct_type(*old_owner), pos, true).structure;
            if (mat_owner && idx < mat_owner->variants.size()) {
                vp = &mat_owner->variants[idx];
            }
        };
        const auto rebind_tuple = [&](const StructInfo*& tp, Position pos) {
            if (!tp || !tp->is_tuple() || !contains_infer_var_impl(struct_type(*tp))) return;
            tp = materialize_type(struct_type(*tp), pos, true).structure;
        };

        for (const Expr* ep : ctx.recorded_exprs) {
            const auto it = analysis_.exprs.find(ep);
            if (it == analysis_.exprs.end()) continue;
            rebind_variant(it->second.variant, ep->pos);
            if (contains_infer_var_impl(it->second.type)) {
                it->second.type = materialize_type(it->second.type, ep->pos, true);
            } else if (!it->second.type.type_id.valid()) {
                it->second.type.type_id = analysis_.types.intern_type(it->second.type);
            }
        }
        for (const Statement* sp : ctx.recorded_locals) {
            const auto it = analysis_.locals.find(sp);
            if (it == analysis_.locals.end()) continue;
            it->second = materialize_type(it->second, sp->pos, true);
        }
        for (const Pattern* pp : ctx.recorded_patterns) {
            const auto it = analysis_.patterns.find(pp);
            if (it == analysis_.patterns.end()) continue;
            rebind_variant(it->second.variant, pp->pos);
            rebind_tuple(it->second.tuple, pp->pos);
            for (PatternBinding& b : it->second.bindings) {
                b.type = materialize_type(b.type, pp->pos, true);
                for (PatternStep& step : b.path) {
                    rebind_variant(step.variant, pp->pos);
                    rebind_tuple(step.tuple, pp->pos);
                }
            }
        }
        for (ClosureInfo* closure : ctx.recorded_closures) {
            if (!closure) continue;
            closure->future_result = materialize_type(closure->future_result, closure->body.pos, true);
            if (const auto sig_it = analysis_.signatures.find(&closure->body);
                sig_it != analysis_.signatures.end()) {
                for (Type& p : sig_it->second.params) {
                    p = materialize_type(p, closure->body.pos, true);
                }
                sig_it->second.result = materialize_type(sig_it->second.result, closure->body.pos, true);
            }
            for (Type& f : closure->environment.info.fields) {
                f = materialize_type(f, closure->body.pos, true);
            }
        }
        for (StructInfo* fstruct : ctx.recorded_future_structs) {
            if (!fstruct) continue;
            for (Type& f : fstruct->fields) {
                f = materialize_type(f, fstruct->decl ? fstruct->decl->pos : Position{}, true);
            }
        }
        if (persist_scope) {
            for (auto& [_, binding] : persist_scope->locals) {
                static_cast<Type&>(binding) = materialize_type(binding, binding.position, true);
            }
        }
        if (ctx.is_top_level) {
            cleanup_ephemeral_infer_wrappers(analysis_);
            ctx.variant_owners.clear();
        }
        ctx.finalizing = false;
    } catch (...) {
        ctx.finalizing = false;
        throw;
    }
}

Type Checker::check_expr(const Expr& e, const Scope& scope, const Type* expect) {
    const Type result = resolve_expr(e, scope, expect);
    const Type resolved = resolve_type_vars(result);
    const auto known = analysis_.exprs.find(&e);
    if (known == analysis_.exprs.end()) {
        fail(e.pos, "E_TYPE", "expression type was not recorded");
    }
    ExprInfo& info = known->second;
    if (current_function_ && current_function_->is_constexpr) {
        if (resolved.kind != Kind::Never && resolved.kind != Kind::Void &&
            !resolved.is_numeric_var() && !constexpr_scalar(resolved))
            fail(e.pos, "E_TYPE", "constexpr fn requires a scalar value");
        if (info.constant && !info.constant->initializer)
            fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
    }
    return resolved;
}

std::optional<Type> Checker::check_unsigned_literal(const Expr& e, const Type& expected) {
    const bool negative = e.kind == Expr::Kind::Unary && e.text == "-";
    const Expr& literal = negative ? e.args.front() : e;
    if (!is_bare_integer(literal)) return std::nullopt;
    const auto max = unsigned_max(expected.kind);
    const auto value = parse_integer_magnitude(literal.text);
    if (!value || *value > max || (negative && *value != 0))
        fail(e.pos, "E_TYPE", type_text(expected) + " literal is out of range [0, " + std::to_string(max) + "]");
    ExprInfo info;
    info.type = expected;
    info.unsigned_literal = *value;
    return record(e, std::move(info));
}

std::uint64_t Checker::check_const_unsigned(const Expr& e, const Type& expected,
                                       const Scope* locals) {
    if (e.kind == Expr::Kind::Call || (e.kind == Expr::Kind::Cast && constexpr_cast(e))) {
        require_constant_expression(e, locals);
        const auto actual = check_constant_value(e, locals ? *locals : Scope{}, expected);
        require_signature_type(expected, actual, e.pos, "const initializer");
        auto folded = fold_constant(e);
        const auto value = *folded.unsigned_literal;
        analysis_.exprs.at(&e) = std::move(folded);
        return value;
    }
    if (check_unsigned_literal(e, expected)) return *analysis_.exprs.at(&e).unsigned_literal;
    if (e.kind == Expr::Kind::Name) {
        if (const auto* local = locals ? locals->find(e.text) : nullptr) {
            if (!local->constant_unsigned)
                fail(e.pos, "E_TYPE", "const initializer requires a compile-time unsigned integer expression");
            require_signature_type(expected, *local, e.pos, "const initializer");
            check_expected(e, *locals, expected);
            return *local->constant_unsigned;
        }
        const auto* constant = named_constant(e);
        if (!constant)
            fail(e.pos, "E_NAME", "unknown constant `" + e.text + "`");
        const auto value = evaluate_constant(*constant, e.pos);
        require_signature_type(expected, value.type, e.pos, "const initializer");
        if (!value.unsigned_literal)
            fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
        record(e, value);
        return *value.unsigned_literal;
    }
    if (is_unsigned_integer(expected.kind)) {
        if (e.kind == Expr::Kind::Unary && e.text == "~") {
            const auto operand = check_const_unsigned(e.args[0], expected, locals);
            std::uint64_t result = 0;
            if (expected.kind == Kind::UInt8) result = static_cast<std::uint8_t>(~operand);
            else if (expected.kind == Kind::UInt16) result = static_cast<std::uint16_t>(~operand);
            else if (expected.kind == Kind::UInt32) result = static_cast<std::uint32_t>(~operand);
            else result = ~operand;
            ExprInfo info;
            info.type = expected;
            info.unsigned_literal = result;
            record(e, std::move(info));
            return result;
        }
        const bool div_mod = (e.text == "/" || e.text == "%") &&
                             (expected.kind == Kind::UInt32 || expected.kind == Kind::UInt64 ||
                              expected.kind == Kind::USize);
        if (e.kind == Expr::Kind::Binary && (div_mod || is_bitwise_op(e.text))) {
            const auto lhs = check_const_unsigned(e.args[0], expected, locals);
            const auto rhs = check_const_unsigned(e.args[1], expected, locals);
            std::uint64_t result = 0;
            try {
                if (expected.kind == Kind::UInt8) {
                    result = eval_u8_bit(e.text, static_cast<std::uint8_t>(lhs), static_cast<std::uint8_t>(rhs), e.pos);
                } else if (expected.kind == Kind::UInt16) {
                    result = eval_u16_bit(e.text, static_cast<std::uint16_t>(lhs), static_cast<std::uint16_t>(rhs), e.pos);
                } else if (expected.kind == Kind::UInt32) {
                    const auto l32 = static_cast<std::uint32_t>(lhs);
                    const auto r32 = static_cast<std::uint32_t>(rhs);
                    result = is_bitwise_op(e.text) ? eval_u32_bit(e.text, l32, r32, e.pos)
                                                   : eval_u32(e.text.front(), l32, r32, e.pos);
                } else if (expected.kind == Kind::USize) {
                    result = is_bitwise_op(e.text) ? eval_usize_bit(e.text, lhs, rhs, e.pos)
                                                   : eval_usize(e.text.front(), lhs, rhs, e.pos);
                } else {
                    result = is_bitwise_op(e.text) ? eval_u64_bit(e.text, lhs, rhs, e.pos)
                                                   : eval_u64(e.text.front(), lhs, rhs, e.pos);
                }
            } catch (const Diagnostic& d) {
                if (d.code != "E_RUNTIME") throw;
                fail(d.pos, "E_TYPE", d.message + " in const initializer");
            }
            ExprInfo info;
            info.type = expected;
            info.unsigned_literal = result;
            record(e, std::move(info));
            return result;
        }
    }
    if (e.kind != Expr::Kind::Binary || (e.text != "+" && e.text != "-" && e.text != "*"))
        fail(e.pos, "E_TYPE", "const initializer requires a compile-time unsigned integer expression");
    const std::uint64_t lhs = check_const_unsigned(e.args[0], expected, locals);
    const std::uint64_t rhs = check_const_unsigned(e.args[1], expected, locals);
    const auto max = unsigned_max(expected.kind);
    std::uint64_t result = 0;
    if (expected.kind == Kind::UInt64 || expected.kind == Kind::USize) {
        try {
            result = expected.kind == Kind::USize ? eval_usize(e.text.front(), lhs, rhs, e.pos)
                                                  : eval_u64(e.text.front(), lhs, rhs, e.pos);
        } catch (const Diagnostic& d) {
            if (d.code != "E_RUNTIME") throw;
            fail(e.pos, "E_TYPE", type_text(expected) + " const expression is out of range [0, " +
                                 std::to_string(max) + "]");
        }
    } else {
        if ((e.text == "-" && lhs < rhs) ||
            (e.text == "+" && lhs + rhs > max) ||
            (e.text == "*" && lhs * rhs > max))
            fail(e.pos, "E_TYPE", type_text(expected) + " const expression is out of range [0, " +
                                 std::to_string(max) + "]");
        result = e.text == "+" ? lhs + rhs : e.text == "-" ? lhs - rhs : lhs * rhs;
    }
    ExprInfo info;
    info.type = expected;
    info.unsigned_literal = result;
    record(e, std::move(info));
    return result;
}

std::optional<Type> Checker::check_i64_literal(const Expr& e, const Type& expected, bool contextual_duration) {
    const bool negative = e.kind == Expr::Kind::Unary && e.text == "-";
    const Expr& literal = negative ? e.args.front() : e;
    const Expr* quantity = expected.quantity ? integer_quantity_literal(e) : nullptr;
    if (!quantity && !is_bare_integer(literal)) return std::nullopt;

    constexpr auto max = std::numeric_limits<std::int64_t>::max();
    constexpr auto min = std::numeric_limits<std::int64_t>::min();
    const auto magnitude = parse_integer_magnitude(quantity ? quantity->text : literal.text);
    if (!magnitude || *magnitude > static_cast<std::uint64_t>(max) + negative)
        fail(e.pos, "E_TYPE", "i64 literal is out of range [" + std::to_string(min) + ", " +
                             std::to_string(max) + "]");
    ExprInfo info;
    info.type = simple_type(Kind::Int64);
    if (quantity) {
        info.type.unit = parse_unit(quantity->unit, quantity->pos);
        info.type.quantity = true;
    }
    if (*magnitude > static_cast<std::uint64_t>(max)) info.i64_literal = min;
    else {
        const auto value = static_cast<std::int64_t>(*magnitude);
        info.i64_literal = negative ? -value : value;
    }
    // 나노초 별칭 문맥에서는 끝까지 정수인 단위 리터럴만 환산한다. 이름이나
    // 계산으로 얻은 다른 척도의 값은 check_i64_literal에 들어오지 않는다.
    if (quantity && contextual_duration && same_type(expected, duration_type()) && info.type.unit != expected.unit) {
        const auto factor = i64_unit_scale(info.type.unit, expected.unit, e.pos, IntegerUnitContext::DurationLiteral);
        try { info.i64_literal = eval_i64_scale(*info.i64_literal, factor, e.pos); }
        catch (const Diagnostic& error) { fail(error.pos, "E_TYPE", error.message + " in duration literal"); }
        info.type = expected;
    }
    return record(e, std::move(info));
}

std::optional<Type> Checker::check_narrow_signed_literal(const Expr& e, const Type& expected) {
    const bool negative = e.kind == Expr::Kind::Unary && e.text == "-";
    const Expr& literal = negative ? e.args.front() : e;
    if (!is_bare_integer(literal)) return std::nullopt;
    const std::int64_t min_v = expected.kind == Kind::Int8 ? std::numeric_limits<std::int8_t>::min()
                                                           : std::numeric_limits<std::int16_t>::min();
    const std::int64_t max_v = expected.kind == Kind::Int8 ? std::numeric_limits<std::int8_t>::max()
                                                           : std::numeric_limits<std::int16_t>::max();
    const auto magnitude = parse_integer_magnitude(literal.text);
    if (!magnitude || *magnitude > static_cast<std::uint64_t>(max_v) + negative)
        fail(e.pos, "E_TYPE", type_text(expected) + " literal is out of range [" +
             std::to_string(min_v) + ", " + std::to_string(max_v) + "]");
    const std::int64_t signed_val = negative ? -static_cast<std::int64_t>(*magnitude)
                                             : static_cast<std::int64_t>(*magnitude);
    ExprInfo info;
    info.type = expected;
    if (expected.kind == Kind::Int8) info.i8_literal = static_cast<std::int8_t>(signed_val);
    else info.i16_literal = static_cast<std::int16_t>(signed_val);
    return record(e, std::move(info));
}

Type Checker::resolve_expr(const Expr& e, const Scope& scope, const Type* expect) {
    if (expect && same_type(*expect, duration_type()) && integer_quantity_literal(e)) {
        if (auto literal = check_i64_literal(e, *expect)) return *literal;
    }
    switch (e.kind) {
    case Expr::Kind::Number:
        return check_number(e, expect);
    case Expr::Kind::Char: {
        ExprInfo info;
        info.type = simple_type(Kind::Char);
        info.char_literal = e.char_value;
        return record(e, std::move(info));
    }
    case Expr::Kind::Unit:
        return record(e, void_type());
    case Expr::Kind::Boolean:
        return record(e, simple_type(Kind::Bool));
    case Expr::Kind::If:
        return check_if(e, scope, expect);
    case Expr::Kind::While: case Expr::Kind::WhileLet:
        return check_while(e, scope);
    case Expr::Kind::For:
        return check_for(e, scope);
    case Expr::Kind::Loop:
        return check_loop(e, scope, expect);
    case Expr::Kind::Break: case Expr::Kind::Continue: {
        const bool stop = e.kind == Expr::Kind::Break;
        if (!loop_break_) fail(e.pos, "E_TYPE", std::string(stop ? "`break`" : "`continue`") +
                               " requires an enclosing loop in the same function, task body or predicate");
        if (stop) check_break(e, scope, *loop_break_);
        return record(e, simple_type(Kind::Never));
    }
    case Expr::Kind::Return:
        check_return(e.pos, e.args, scope);
        return record(e, simple_type(Kind::Never));
    case Expr::Kind::Match: case Expr::Kind::IfLet:
        return check_match(e, scope, expect);
    case Expr::Kind::Block: {
        if (e.omitted_block && !doc_omissions_)
            fail(*e.omitted_block, "E_SYNTAX", "an omitted block is only allowed during documentation checks");
        if (e.is_unsafe && in_phi_map_)
            fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot contain an unsafe block [CL-72]");
        if (e.is_unsafe && in_contract_)
            fail(e.pos, "E_TYPE", "a contract predicate cannot contain an unsafe block");
        if (e.is_unsafe && e.safety_rationale.find_first_not_of(" \t\r\n") == std::string::npos)
            fail(e.pos, "E_TYPE", "unsafe block requires a non-empty #[safety(\"...\")] rationale");
        if (e.is_unsafe && current_function_) unsafe_block_effects_.insert(current_function_);
        Scope local{&scope, {}};
        if (e.is_unsafe) ++unsafe_depth_;
        Type type;
        try {
            type = check_statements(e.body, local, false, expect);
        } catch (...) {
            if (e.is_unsafe) --unsafe_depth_;
            throw;
        }
        if (e.is_unsafe) --unsafe_depth_;
        if (!type.text_loans.empty()) {
            const Position tail = e.body.empty() ? e.pos : single_value(e.body.back()).pos;
            reject_local_text_escape(type, scope_level(local), tail);
        }
        ExprInfo info;
        info.type = std::move(type);
        if (!e.body.empty() && e.body.back().kind == Statement::Kind::Tail && !e.body.back().values.empty()) {
            const auto tail_it = analysis_.exprs.find(&e.body.back().values.front());
            if (tail_it != analysis_.exprs.end()) info.param_borrow = tail_it->second.param_borrow;
        }
        return record(e, std::move(info));
    }
    case Expr::Kind::Array:
    case Expr::Kind::Repeat:
        return check_array(e, scope, expect);
    case Expr::Kind::Range: {
        const Type i32 = simple_type(Kind::Int32);
        const Type first = check_expected(e.args[0], scope, i32);
        require_assignable(i32, first, e.args[0].pos, "range start");
        const Type end = check_expected(e.args[1], scope, i32);
        require_assignable(i32, end, e.args[1].pos, "range end");
        return record(e, simple_type(first.kind == Kind::Never || end.kind == Kind::Never ? Kind::Never : Kind::Range));
    }
    case Expr::Kind::Index:
        return check_index(e, scope);
    case Expr::Kind::Construct:
        return check_construct(e, scope);
    case Expr::Kind::Tuple:
        return check_tuple(e, scope, expect);
    case Expr::Kind::Field:
        return check_field(e, scope);
    case Expr::Kind::String:
        return record(e, simple_type(Kind::Text));
    case Expr::Kind::CodeLiteral: {
        const Expr& literal = e.args.front();
        if (e.text == "loinc") {
            validate_loinc(literal.text, literal.pos);
            return record(e, simple_type(Kind::LoincCode));
        }
        if (e.text == "snomed") {
            validate_snomed(literal.text, literal.pos);
            return record(e, simple_type(Kind::SnomedCode));
        }
        const Expr& edition = e.args.at(1);
        const auto kind = kcd_edition(edition.text);
        if (!kind) fail(edition.pos, "E_TYPE", "a KCD literal requires edition 8 or 9");
        validate_kcd(literal.text, literal.pos);
        return record(e, simple_type(*kind));
    }
    case Expr::Kind::Closure:
        if (expect && expect->kind == Kind::FnPtr && expect->fn_sig) {
            return check_fn_ptr_closure(e, scope, *expect);
        }
        reject_omitted_closure(e);
        if (e.closure_async) check_async_captures(e, scope);
        fail(e.pos, "E_TYPE", "call a closure directly or bind it to a local let before calling it");
    case Expr::Kind::MoveClosure:
        if (expect && expect->kind == Kind::FnPtr && expect->fn_sig) {
            return check_fn_ptr_closure(e, scope, *expect);
        }
        fail(e.pos, "E_TYPE", "bind a move closure to a local let or var before calling it");
    case Expr::Kind::AsyncMove:
        return check_async_move(e, scope);
    case Expr::Kind::Name:
        capture_contextual_none(e, scope);
        if (const auto* bound = scope.find(e.text); bound && bound->captured_cell)
            fail(e.pos, "E_MOVE", "cannot move captured Cell `" + e.text + "` out of a reusable closure");
        if (cell_alias(e, scope)) fail(e.pos, "E_TYPE", "a shared Cell reference cannot escape its local binding");
        return check_name(e, scope, false, expect);
    case Expr::Kind::Format:
        return check_format(e, scope);
    case Expr::Kind::Call:
        return check_call(e, scope, expect);
    case Expr::Kind::Propagate:
        return check_propagation(e, scope);
    case Expr::Kind::OptionalChain:
        return check_optional_chain(e, scope, expect, false);
    case Expr::Kind::ChainValue:
        return record(e, *scope.find(e.text));
    case Expr::Kind::Coalesce:
        return check_coalesce(e, scope, expect);
    case Expr::Kind::Method:
        return check_method(e, scope, expect);
    case Expr::Kind::Unary:
        return check_unary(e, scope, expect);
    case Expr::Kind::Binary:
        return check_binary(e, scope, e.text, expect);
    case Expr::Kind::Assign:
        return check_assign(e, scope);
    case Expr::Kind::Cast:
        return check_cast(e, scope);
    case Expr::Kind::Await:
        return check_await(e, scope);
    case Expr::Kind::Scope:
        return check_scope(e, scope);
    case Expr::Kind::Timeout:
        return check_timeout(e, scope);
    }
    fail(e.pos, "E_TYPE", "unsupported expression");
}

Type Checker::check_propagation(const Expr& e, const Scope& scope) {
    const bool future = current_function_->owned_future_body;
    const Type* expected = future ? nullptr : &propagation_target(e);
    const Type target = check_expr(e.args.front(), scope);
    if (future && is_checked_result(target)) start_future_result(result_error_type(*target.structure), e.pos);
    const Type& returned = expected ? *expected : propagation_target(e);
    if (target.kind == Kind::Never) return record(e, target);
    if (!is_checked_result(target))
        fail(e.pos, "E_TYPE", "`?` expects a Result operand");
    require_signature_type(result_error_type(*returned.structure), result_error_type(*target.structure), e.pos,
                           "`?` error type");
    ExprInfo info;
    info.type = result_success_type(*target.structure);
    info.propagation_result = returned.structure;
    return record(e, std::move(info));
}

Type Checker::check_optional_chain(const Expr& e, const Scope& scope, const Type* expect, bool outer_option) {
    const Expr& receiver = e.args.front();
    const Type input = check_expr(receiver, scope);
    if (input.kind == Kind::Never) return record(e, input);
    const bool optional = is_option(input);
    ExprInfo info;
    if (!optional) {
        if (!is_checked_result(input))
            fail(e.pos, "E_TYPE", "`?.` expects an Option or Result receiver, got " + display_type(input));
        start_future_result(result_error_type(*input.structure), e.pos);
        const Type& returned = propagation_target(e);
        require_signature_type(result_error_type(*returned.structure), result_error_type(*input.structure), e.pos,
                               "`?.` error type");
        info.propagation_result = returned.structure;
    }
    const Type payload = resolve_type_vars(optional ? option_payload(*input.structure)
                                                    : result_success_type(*input.structure));
    const Expr& continuation = e.args.back();
    Scope active{&scope, {}};
    active.locals.emplace(std::string(), BindingType(payload, false, e.pos));
    const bool nested = continuation.kind == Expr::Kind::OptionalChain;
    const bool lifted = outer_option || optional;
    const Type resolved_expected = expect ? resolve_type_vars(*expect) : Type{};
    const Type expected_payload_val = (expect && lifted && is_option(resolved_expected))
        ? resolve_type_vars(option_payload(*resolved_expected.structure))
        : resolved_expected;
    const Type* expected_payload = expect ? &expected_payload_val : nullptr;
    Type value = nested ? check_optional_chain(continuation, active, expect, lifted) :
        check_expr(continuation, active, expected_payload);
    const bool inner_lifted = nested && analysis_.exprs.at(&continuation).chain_lifted;
    info.chain_lifted = optional || inner_lifted;
    info.chain_wraps = optional && !inner_lifted;
    if (info.chain_wraps) {
        if (value.kind == Kind::Never && expect && is_option(resolved_expected))
            value = option_payload(*resolved_expected.structure);
        require_storable_text(value, continuation.pos);
        if (!storable_option_payload(value))
            fail(continuation.pos, "E_TYPE", "an Option chain must produce a storable value");
        info.type = struct_type(option_type(value, e.pos));
    } else {
        info.type = std::move(value);
    }
    return record(e, std::move(info));
}

Type Checker::check_coalesce(const Expr& e, const Scope& scope, const Type* expect) {
    const Expr& left = e.args.front();
    const Expr& right = e.args.back();
    const Type* context = expect;
    std::optional<Type> fallback;
    if ((!context || !storable_option_payload(*context)) && is_builtin_none(left, scope)) {
        fallback = check_expr(right, scope, expect);
        require_storable_text(*fallback, right.pos);
        if (!storable_option_payload(*fallback))
            fail(left.pos, "E_TYPE", "cannot infer an Option payload for `None ?? …`; give the expression a value type");
        context = &*fallback;
    }
    std::optional<Type> expected_option;
    if (context && storable_option_payload(*context))
        expected_option = struct_type(option_type(*context, left.pos));
    const Type optional = check_expr(left, scope, expected_option ? &*expected_option : nullptr);
    if (optional.kind == Kind::Never) {
        if (!fallback) {
            const Type dead_fb = check_expr(right, scope, expect);
            if (expect && contains_infer_var_impl(dead_fb)) {
                (void)try_unify(*expect, dead_fb, right.pos);
            }
        }
        return record(e, optional);
    }
    if (!is_option(optional))
        fail(left.pos, "E_TYPE", "the left operand of `??` must be an Option, got " + display_type(optional));
    const Type payload = resolve_type_vars(option_payload(*optional.structure));
    if (!fallback) fallback = check_expected(right, scope, payload);
    require_signature_type(payload, *fallback, right.pos, "the fallback of `??`");
    return record(e, resolve_type_vars(join_types(resolve_type_vars(payload), resolve_type_vars(*fallback))));
}

Type Checker::check_number(const Expr& e, const Type* expect) {
    const bool int_spelled = is_integer_literal(e.text);
    const bool bare_int = int_spelled && e.unit.empty();
    Unit unit{};
    bool quantity = false;
    if (!e.unit.empty()) {
        if (is_blank(e.unit)) fail_empty_unit(e.pos);
        // `1[m L]`이 mL로 읽히지 않고 거부되도록 그대로 전달한다.
        unit = parse_unit(e.unit, e.pos);
        quantity = true;
    }
    const auto malformed = [&] {
        fail(e.pos, "E_TYPE", "malformed numeric literal; use a decimal such as 1.5 or 2e3");
    };
    if (!infer_ctx_) {
        const bool want_f32 = expect && expect->kind == Kind::Float32;
        if (expect && expect->kind == Kind::Int32 && bare_int && !quantity) {
            return record_i32_literal(e, e.text, false);
        }
        ExprInfo info;
        if (want_f32) {
            const auto value = parse_number<float>(e.text);
            if (!value) malformed();
            info.number32 = *value;
        } else {
            const auto value = parse_number(e.text);
            if (!value) malformed();
            info.number = *value;
        }
        info.type = number_type(std::move(unit), quantity);
        if (want_f32) info.type.kind = Kind::Float32;
        return record(e, std::move(info));
    }
    const auto value_ok = parse_number(e.text);
    if (!value_ok) malformed();
    const InferFlavor flavor = !int_spelled ? InferFlavor::Float
                                            : (quantity ? InferFlavor::UnitInt : InferFlavor::Int);
    const Type var_ty = fresh_int_var(flavor, unit, quantity, e.pos);
    ExprInfo info;
    info.type = var_ty;
    if (flavor == InferFlavor::Float) info.number = *value_ok;
    const Type recorded = record(e, std::move(info));
    const auto site_idx = static_cast<std::uint32_t>(infer_ctx_->literal_sites.size());
    infer_ctx_->literal_sites.push_back(LiteralSite{&e, &e, false, flavor, unit, quantity, var_ty.infer_var});
    infer_ctx_->vars[var_ty.infer_var].sites.push_back(site_idx);
    return recorded;
}

const StructInfo* Checker::enum_owner(const std::string& path, Position pos, const PathGeneric* pg) const {
    if (pg && !pg->rest.empty() && pg->rest.rfind("::") == 0) {
        const StructInfo* origin = nominal(pg->base, pos, TypeLookup::Ordinary);
        if (!origin || !origin->decl->variants) return nullptr;
        const StructInfo* info = nominal_generic(pg->base, pg->args, pos, TypeLookup::Ordinary);
        return info && info->decl->variants ? check_test_only_type(info, pos) : nullptr;
    }
    const auto sep = path.find("::");
    if (sep == std::string::npos) return nullptr;
    const auto last = path.rfind("::");
    if (sep == last) {
        const std::string name = path.substr(0, sep);
        const StructInfo* orig = nullptr;
        if (local_types_) {
            if (const auto* local = local_types_->find(name)) orig = *local;
        }
        if (!orig && !(local_types_ && local_types_->find(name))) {
            const auto it = analysis_.structures.find(scoped_name(pos.file, name));
            if (it != analysis_.structures.end()) orig = &it->second;
            else orig = selected_type(name, pos);
        }
        if (orig) {
            check_test_only_type(orig, pos);
            const StructInfo* unwrapped = unwrap_alias_struct(orig, pos);
            return unwrapped && unwrapped->decl->variants ? unwrapped : nullptr;
        }
        if (name == "Error" && !imported_module(name, path, pos)) return checked_error_type().structure;
        if (name == "ParseError" && !imported_module(name, path, pos)) return parse_error_type().structure;
        if (name == "LockError" && !imported_module(name, path, pos)) return lock_error_type().structure;
        return nullptr;
    }
    if (path.find("::", sep + 2) != last) return nullptr;
    const std::string qualifier = path.substr(0, sep), name = path.substr(sep + 2, last - sep - 2);
    // `Point3::<Lps>::new` 같은 내장 경로는 식별자 셋으로 이루어지지 않는다.
    if (!is_identifier(qualifier) || !is_identifier(name) || !is_identifier(path.substr(last + 2))) return nullptr;
    const StructInfo* orig = foreign_type(qualifier, name, path, pos);
    if (!orig) return nullptr;
    check_test_only_type(orig, pos);
    const StructInfo* owner = unwrap_alias_struct(orig, pos);
    if (!owner) return nullptr;
    if (!owner->decl->variants) {
        fail(pos, "E_TYPE",
             "`" + qualifier + "::" + name + "` is a struct; only an enum variant is written `module::Type::Variant`");
    }
    return owner;
}

const Function* Checker::associated_callee(const std::string& path, Position pos) const {
    const auto first = path.find("::"), last = path.rfind("::");
    if (first == path.npos) return nullptr;
    const std::string member = path.substr(last + 2);
    if (!is_identifier(member)) return nullptr;
    const StructInfo* owner = nullptr;
    if (first == last) {
        const std::string name = path.substr(0, first);
        if (!is_identifier(name)) return nullptr;
        if (local_types_) {
            if (const auto* local = local_types_->find(name)) owner = *local;
        }
        if (!owner && !(local_types_ && local_types_->find(name))) {
            const auto local = analysis_.structures.find(scoped_name(pos.file, name));
            owner = local == analysis_.structures.end() ? selected_type(name, pos) : &local->second;
        }
    } else {
        const std::string qualifier = path.substr(0, first), name = path.substr(first + 2, last - first - 2);
        if (!is_identifier(qualifier) || !is_identifier(name)) return nullptr;
        owner = foreign_type(qualifier, name, path, pos);
    }
    if (!owner) return nullptr;
    check_test_only_type(owner, pos);
    owner = unwrap_alias_struct(owner, pos);
    if (!owner || owner->decl->variants) return nullptr;
    const auto& decl = *owner->decl;
    const auto found = analysis_.functions.find(scoped_name(decl.pos.file, decl.name + "::" + member));
    if (found == analysis_.functions.end()) {
        if (first != last) fail(pos, "E_NAME", "unknown associated function `" + path + "`");
        return nullptr;
    }
    const Function& fn = *found->second;
    if (decl.pos.file != pos.file) {
        if (!fn.exported)
            fail(pos, "E_MODULE_PRIVATE", "associated function `" + path + "` is private to its defining module");
        if (!fn.type_parameter) require_imported_signature(fn, pos, path);
    }
    if (fn.has_receiver())
        fail(pos, "E_TYPE", "`" + path + "` needs a receiver; write value." + member + "(...)");
    return &fn;
}

std::string Checker::enum_path_hint(const std::string& path, Position pos) const {
    const auto sep = path.find("::");
    if (sep == std::string::npos) return {};
    const auto last = path.rfind("::");
    if (last != sep) {
        const std::string qualifier = path.substr(0, sep);
        if (path.find("::", sep + 2) != last || !is_identifier(qualifier) || is_builtin_namespace(qualifier) ||
            !is_identifier(path.substr(sep + 2, last - sep - 2)) || !is_identifier(path.substr(last + 2)))
            return {};
        return "; `" + qualifier + "` is not the qualifier of a module imported by this file; a variant of another "
               "module's enum needs " + direct_import_hint(qualifier, pos);
    }
    const std::string head = path.substr(0, sep);
    if (!is_identifier(head) || analysis_.structures.contains(scoped_name(pos.file, head))) return {};
    // `한정자::이름`은 그 모듈의 구조체·함수를 가리킨다. 다른 모듈이 한정자와 같은 이름의 열거형을 공개해도
    // 힌트로 실제 해석을 가리지 않는다.
    if (!program_.modules.empty() && program_.modules.at(pos.file).imports.contains(head)) return {};
    const std::string hint = imported_type_hint(pos.file, head);
    return hint.empty() ? hint : "; `" + head + "` is not a type of this file" + hint;
}

bool Checker::needs_variant_context(const Expr& e, const Scope& scope) {
    if (is_builtin_none(e, scope)) return true;
    if (e.kind != Expr::Kind::Call || e.closure_invocation) return false;
    if (e.text == "Ok" || e.text == "Err") return !scope.find(e.text) && !function_name(e);
    if (e.text == "Result::Ok" || e.text == "Result::Err") {
        return !associated_callee(e.text, e.pos) && !enum_owner(e.text, e.pos) &&
               !imported_module("Result", e.text, e.pos);
    }
    if (e.args.size() != 1) return false;
    if (e.text == "Some") {
        return !scope.find(e.text) && !function_name(e) && needs_variant_context(e.args.front(), scope);
    }
    if (e.text == "Option::Some") {
        return !associated_callee(e.text, e.pos) && !enum_owner(e.text, e.pos) &&
               !imported_module("Option", e.text, e.pos) && needs_variant_context(e.args.front(), scope);
    }
    return false;
}

Type Checker::check_name(const Expr& e, const Scope& scope, bool shared_observation,
                    const Type* expect, bool read) {
    capture_contextual_none(e, scope);
    constexpr std::string_view prefix = "task::Priority::";
    if (e.text.starts_with(prefix)) {
        const auto level = job_priority_named(std::string_view(e.text).substr(prefix.size()));
        if (!level) fail(e.pos, "E_NAME", "unknown job priority; use task::Priority::Low, Normal or High");
        ExprInfo info;
        info.type = simple_type(Kind::JobPriority);
        info.i32_literal = static_cast<std::int32_t>(*level);
        return record(e, std::move(info));
    }
    constexpr std::string_view rounding_prefix = "RoundingMode::";
    if (e.text.starts_with(rounding_prefix)) {
        const auto mode = rounding_mode_named(std::string_view(e.text).substr(rounding_prefix.size()));
        if (!mode) {
            fail(e.pos, "E_NAME",
                 "unknown rounding mode; use RoundingMode::Trunc, Floor, Ceil, HalfUp or HalfEven");
        }
        ExprInfo info;
        info.type = simple_type(Kind::RoundingMode);
        info.i32_literal = static_cast<std::int32_t>(*mode);
        return record(e, std::move(info));
    }
    if (const auto* owner = enum_owner(e.text, e.pos, e.path_generic.get()))
        return check_variant(e, scope, *owner, VariantForm::Unit);
    if (!scope.find(e.text))
        if (const auto* constant = named_constant(e)) {
            const auto value = evaluate_constant(*constant, e.pos);
            if (constant->pos.file != e.pos.file) require_visible(value.type, e.pos, "constant `" + e.text + "`");
            return record(e, value);
        }
    if (const auto kind = builtin_nonfinite(e)) {
        ExprInfo info;
        info.type = simple_type(*kind);
        info.explicit_nonfinite = true;
        if (*kind == Kind::Float32) info.constant_scalar = quiet_nan32;
        else info.constant_scalar = *explicit_f64_nonfinite(e);
        return record(e, std::move(info));
    }
    if (e.text == "Option::None" && !imported_module("Option", e.text, e.pos) && !associated_callee(e.text, e.pos))
        return check_none(e, scope, expect);
    if (const std::string hint = enum_path_hint(e.text, e.pos); !hint.empty())
        fail(e.pos, "E_NAME", "unknown enum variant `" + e.text + "`" + hint);
    if (e.text.find("::") != std::string::npos) {
        const auto sep = e.text.find("::");
        const std::string qualifier = e.text.substr(0, sep);
        const Function* qfn = nullptr;
        if (const auto target = imported_module(qualifier, e.text, e.pos)) {
            const std::string member = e.text.substr(sep + 2);
            if (member.find(':') == std::string::npos &&
                analysis_.functions.contains(member_key(*target, member, LinkedExport::Kind::Function))) {
                qfn = module_callee(e, e.text, nullptr);
            }
        } else {
            qfn = associated_callee(e.text, e.pos);
        }
        if (qfn) {
            if (qfn->is_async || qfn->type_parameter) {
                if (expect && expect->kind == Kind::FnPtr) {
                    fail(e.pos, "E_TYPE",
                         qfn->is_async
                             ? "async function `" + e.text + "` cannot be used as a `fn` pointer value"
                             : "generic function `" + e.text + "` cannot be used as a `fn` pointer value");
                }
                fail(e.pos, "E_NAME",
                     "`" + e.text + "` is a function, not a value; call it with `" + e.text + "(...)`");
            }
            if (qfn->is_test && (!current_function_ || !current_function_->is_test))
                fail(e.pos, "E_PROFILE", "cannot reference #[test] function `" + qfn->name + "` from non-test code");
            if (qfn->is_test_only && !in_test_context(e.pos.file))
                fail(e.pos, "E_PROFILE", "cannot reference #[test_only] function `" + qfn->name + "` from product code [CL-20]");
            const Signature& sig = analysis_.signatures.at(qfn);
            ExprInfo info;
            info.callee = qfn;
            info.type = fn_ptr_type(sig.params, sig.result);
            return record(e, std::move(info));
        }
        fail(e.pos, "E_SYNTAX", "qualified function path `" + e.text + "` requires an argument list");
    }
    if (const auto* type = scope.find(e.text)) {
        if (read) read_binding(*type);
        if (type->is_ref() && type->referent().kind == Kind::Closure)
            fail(e.pos, "E_BORROW", "a Fn callback can only be called or passed to a scoped Fn parameter");
        if (type->is_borrowed_value() && type->kind != Kind::Slice && !shared_observation &&
            !(expect && expect->is_borrowed_value())) {
            if (type->referent().kind == Kind::PatientId)
                fail(e.pos, "E_BORROW", "a shared PatientId parameter can only be passed to a shared PatientId parameter");
            if (type->referent().kind == Kind::Secret)
                fail(e.pos, "E_BORROW", "a shared Secret parameter can only be inspected via constant-time methods or passed to a shared Secret parameter");
            fail(e.pos, "E_BORROW", "a shared structure parameter can only be read through its fields or passed to a shared parameter");
        }
        if (type->kind == Kind::Closure)
            fail(e.pos, "E_TYPE", type->closure->body.local
                ? "a local closure can only be called by name"
                : "a local move closure can only be called by name");
        if (type->kind == Kind::TaskScope) {
            fail(e.pos, "E_TYPE",
                 "task scope `" + e.text + "` can only be used as the receiver of a scope method; "
                 "it cannot be copied, stored, passed, returned or used as a value");
        }
        ExprInfo info;
        info.type = resolve_type_vars(*type);
        if (in_contract_ && predicate_outer_ && info.type.is_exclusive_borrow() &&
            predicate_outer_->find(e.text) == type) {
            info.type.mutability = Mutability::Shared;
            info.type.type_id = {};
        }
        info.param_borrow = type->param_borrow;
        info.mutable_binding = type->is_mutable;
        info.i8_literal = type->constant_i8;
        info.i16_literal = type->constant_i16;
        info.i32_literal = type->constant_i32;
        info.unsigned_literal = type->constant_unsigned;
        info.i64_literal = type->constant_i64;
        info.char_literal = type->constant_char;
        info.f32_literal = type->constant_f32;
        return record(e, std::move(info));
    }
    if (function_name(e)) {
        if (local_functions_ && local_functions_->find(e.text)) {
            fail(e.pos, "E_NAME",
                 "`" + e.text + "` is a function, not a value; call it with `" + e.text + "(...)`");
        }
        const Function* fn = module_callee(e, e.text, nullptr);
        if (!fn) {
            if (const auto fit = analysis_.functions.find(scoped_name(e.pos.file, e.text));
                fit != analysis_.functions.end()) {
                fn = fit->second;
            }
        }
        if (fn && fn->associated_type.empty()) {
            if (fn->is_async || fn->type_parameter) {
                if (expect && expect->kind == Kind::FnPtr) {
                    fail(e.pos, "E_TYPE",
                         fn->is_async
                             ? "async function `" + e.text + "` cannot be used as a `fn` pointer value"
                             : "generic function `" + e.text + "` cannot be used as a `fn` pointer value");
                }
                fail(e.pos, "E_NAME",
                     "`" + e.text + "` is a function, not a value; call it with `" + e.text + "(...)`");
            }
            if (fn->is_test && (!current_function_ || !current_function_->is_test))
                fail(e.pos, "E_PROFILE", "cannot reference #[test] function `" + fn->name + "` from non-test code");
            if (fn->is_test_only && !in_test_context(e.pos.file))
                fail(e.pos, "E_PROFILE", "cannot reference #[test_only] function `" + fn->name + "` from product code [CL-20]");
            const Signature& sig = analysis_.signatures.at(fn);
            ExprInfo info;
            info.callee = fn;
            info.type = fn_ptr_type(sig.params, sig.result);
            return record(e, std::move(info));
        }
        fail(e.pos, "E_NAME",
             "`" + e.text + "` is a function, not a value; call it with `" + e.text + "(...)`");
    }
    if (e.text == "None") return check_none(e, scope, expect);
    fail(e.pos, "E_NAME",
         "unknown name `" + e.text + "`; declare it with `let` or as a parameter before use");
}

Type Checker::check_construct(const Expr& e, const Scope& scope) {
    if (!(e.path_generic && e.path_generic->rest.empty())) {
        if (const auto* owner = enum_owner(e.text, e.pos, e.path_generic.get()))
            return check_variant(e, scope, *owner, VariantForm::Record);
        if (const std::string hint = enum_path_hint(e.text, e.pos); !hint.empty())
            fail(e.pos, "E_NAME", "unknown enum variant `" + e.text + "`" + hint);
    }
    const StructInfo* found = (e.path_generic && e.path_generic->rest.empty())
        ? nominal_generic(e.path_generic->base, e.path_generic->args, e.pos)
        : nominal(e.text, e.pos);
    if (!found || found->is_vector() || found->is_arc() || found->is_box() || found->is_sync())
        fail(e.pos, "E_NAME", "unknown struct `" + e.text + "`");
    found = unwrap_alias_struct(found, e.pos);
    if (!found) fail(e.pos, "E_TYPE", "type `" + e.text + "` is not a struct");
    const StructInfo& structure = *found;
    if (structure.decl->type_parameter && !structure.type_argument)
        fail(e.pos, "E_TYPE", "generic struct `" + e.text + "` requires one type argument");
    if (structure.decl->variants) fail(e.pos, "E_TYPE", "construct an enum through one of its named variants");
    if (structure.decl->range_type) fail(e.pos, "E_TYPE", "construct a range value with `new` or `of`");
    if (structure.decl->pos.file != e.pos.file) {
        // 다른 모듈의 구조체 리터럴은 모든 필드가 공개일 때만 쓸 수 있다. 비공개 필드가 있으면 그 모듈의 공개
        // 함수가 값을 만든다.
        for (std::size_t i = 0; i < structure.fields.size(); ++i) {
            const Parameter& field = structure.decl->fields[i];
            if (!field.exported) {
                fail(e.pos, "E_MODULE_PRIVATE",
                     "`" + e.text + "` has the private field `" + field.name + "`, so only " +
                         module_of(structure) + " can construct it; call a function that the module exports");
            }
            require_visible(structure.fields[i], e.pos, "field `" + field.name + "` of `" + e.text + "`");
        }
    }
    ExprInfo info;
    info.type = struct_type(structure);
    if (structure.decl->omitted_body && !e.fields.empty())
        omitted_field(structure, e.fields.front().name, e.fields.front().pos);
    check_initializers(e, scope, structure, structure.decl->fields, info);
    if (e.update_base) {
        if (structure.decl->omitted_body)
            fail(*e.update_base, "E_DOC_FRAGMENT", "a struct update needs the omitted fields of `" + e.text + "`");
        const Expr& base = e.args.back();
        const bool shared = shared_structure_place(base, scope);
        Type base_type = shared && base.kind == Expr::Kind::Name
            ? check_name(base, scope, true) : check_expected(base, scope, info.type);
        base_type = strip_borrow(std::move(base_type));
        require_signature_type(info.type, base_type, base.pos, "struct update base");
        if (analysis_.exprs.at(&place_root(base)).type.is_borrowed_value()) {
            for (const auto index : info.inherited_fields) {
                const Kind kind = leaf_type(structure.fields.at(index)).kind;
                if (kind == Kind::Atomic || kind == Kind::Channel)
                    fail(base.pos, "E_BORROW", "a shared structure parameter cannot expose a mutable shared handle");
            }
        }
    }
    note_drops(info.type, e.pos);
    return record(e, std::move(info));
}

Type Checker::check_tuple(const Expr& e, const Scope& scope, const Type* expect) {
    const auto* expected = expect && expect->kind == Kind::Struct && expect->structure->is_tuple()
        ? expect->structure : nullptr;
    if (expected && e.args.size() != expected->fields.size())
        fail(e.pos, "E_TYPE", "tuple expects " + std::to_string(expected->fields.size()) +
             " elements but receives " + std::to_string(e.args.size()));
    ExprInfo info;
    std::vector<Type> fields;
    bool exits = false;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        const Expr& arg = e.args[i];
        Type value = expected ? check_expected(arg, scope, expected->fields.at(i)) : check_expr(arg, scope);
        info.field_indices.push_back(i);
        if (value.kind == Kind::Never) { exits = true; continue; }
        require_storable_text(value, arg.pos);
        if (!storable_option_payload(value))
            fail(arg.pos, "E_TYPE", "a tuple element must be a storable value type");
        if (expected) {
            const Type& want = expected->fields[i];
            require_signature_type(want, value, arg.pos, "tuple element " + std::to_string(i));
            if (leaf_type(value).quantity && !leaf_type(want).quantity)
                fail(arg.pos, "E_UNIT", "declare the tuple element as f64[1] to retain its unit");
        }
        fields.push_back(std::move(value));
    }
    if (exits) {
        info.type = simple_type(Kind::Never);
        return record(e, std::move(info));
    }
    info.type = struct_type(expected ? *expected : tuple_type(std::move(fields), e.pos));
    note_drops(info.type, e.pos);
    return record(e, std::move(info));
}

Type Checker::check_variant(const Expr& e, const Scope& scope, const StructInfo& owner, VariantForm form) {
    const VariantInfo& variant = lookup_variant(owner, e.text, e.pos);
    if (variant.decl->form != form) fail(e.pos, "E_TYPE", "constructor form does not match variant `" + e.text + "`");
    if (e.update_base) fail(*e.update_base, "E_TYPE", "a struct update is not available for an enum variant");
    if (owner.decl->pos.file != e.pos.file) {
        for (std::size_t i = 0; i < variant.fields.size(); ++i) {
            const std::string& field = variant.decl->fields[i].name;
            require_visible(variant.fields[i], e.pos,
                            (field.empty() ? "payload " + std::to_string(i + 1) : "field `" + field + "`") +
                                " of `" + e.text + "`");
        }
    }
    ExprInfo info;
    info.type = struct_type(owner);
    info.variant = &variant;
    if (infer_ctx_ && contains_infer_var_impl(info.type)) {
        infer_ctx_->variant_owners.emplace(&variant, &owner);
    }
    check_initializers(e, scope, variant, variant.decl->fields, info);
    note_drops(info.type, e.pos);
    return record(e, std::move(info));
}

void Checker::check_initializers(const Expr& e, const Scope& scope, const FieldLayout& layout,
                            const std::vector<Parameter>& fields, ExprInfo& info) {
    if (e.kind == Expr::Kind::Call) require_arity(e, e.text, layout.fields.size(), e.args.size());
    std::vector<bool> initialized(layout.fields.size());
    const std::size_t explicit_count = e.args.size() - e.update_base.has_value();
    for (std::size_t i = 0; i < explicit_count; ++i) {
        std::size_t index = i;
        if (e.kind == Expr::Kind::Construct) {
            const FieldName& field = e.fields.at(i);
            const auto found = layout.field_indices.find(field.name);
            if (found == layout.field_indices.end())
                fail(field.pos, "E_NAME", "`" + e.text + "` has no field `" + field.name + "`");
            index = found->second;
            if (initialized[index]) fail(field.pos, "E_NAME", "field `" + field.name + "` is initialized twice");
        }
        initialized[index] = true;
        const Type& target = layout.fields[index];
        const Type value = check_expected(e.args[i], scope, target);
        require_storable_text(value, e.args[i].pos);
        const std::string label = fields[index].name.empty() ? "payload " + std::to_string(index + 1)
                                                             : "field `" + fields[index].name + "`";
        require_signature_type(target, value, e.args[i].pos, label);
        if (target.kind == Kind::Number && value.quantity && !target.quantity)
            fail(e.args[i].pos, "E_UNIT", "declare " + label + " as f64[1] to retain its unit");
        info.field_indices.push_back(index);
    }
    for (std::size_t i = 0; i < initialized.size(); ++i) {
        if (initialized[i]) continue;
        if (e.update_base) info.inherited_fields.push_back(i);
        else {
            fail(e.pos, "E_TYPE", "missing field `" + fields[i].name + "` in `" + e.text + "`");
        }
    }
}

Type Checker::check_field(const Expr& e, const Scope& scope) {
    const auto& target = e.args.front();
    Type receiver;
    if (target.kind == Expr::Kind::Unary && compact(target.text) == "*") {
        const Expr& inner = target.args.front();
        const bool inner_shared = shared_structure_place(inner, scope);
        const Type ref_t = inner_shared && inner.kind == Expr::Kind::Name
            ? check_name(inner, scope, true) : check_expr(inner, scope);
        if (ref_t.kind == Kind::Never) return record(e, ref_t);
        if ((!ref_t.is_ref() || !ref_t.is_borrowed_value()) && !is_box(ref_t)) {
            fail(target.pos, "E_TYPE",
                 "cannot dereference a value of type " + display_type(ref_t) + " that is not a reference");
        }
        receiver = record(target, ref_t.is_ref() ? strip_borrow(ref_t) : box_payload(ref_t));
    } else {
        const bool shared = shared_structure_place(target, scope);
        receiver = shared && target.kind == Expr::Kind::Name
            ? check_name(target, scope, true) : check_expr(target, scope);
    }
    if (receiver.kind == Kind::Never) return record(e, receiver);
    std::size_t box_deref_depth = 0;
    while (is_box(receiver.referent())) {
        const Type inner = box_payload(receiver.referent());
        receiver = receiver.is_ref() && receiver.is_borrowed_value()
            ? ref_type(inner, receiver.is_exclusive_borrow() ? Mutability::Mutable : Mutability::Shared)
            : inner;
        ++box_deref_depth;
    }
    const Type& recv_val = receiver.referent();
    if (recv_val.kind != Kind::Struct) {
        fail(e.pos, is_protected(receiver) ? "E_PHI" : "E_TYPE",
             "field `" + e.text + "` is not available on " + type_text(receiver));
    }
    const auto& structure = *recv_val.structure;
    const bool numbered = !e.text.empty() && is_integer_literal(e.text);
    if (numbered && !structure.is_tuple())
        fail(e.pos, "E_TYPE", "a numbered field needs a tuple, got " + type_text(receiver));
    const auto found = structure.field_indices.find(field_key(e.text));
    if (found == structure.field_indices.end()) {
        if (structure.decl->omitted_body) omitted_field(structure, e.text, e.pos);
        fail(e.pos, "E_NAME", "`" + spelled(structure, e.pos.file) + "` has no field `" + e.text + "`");
    }
    ExprInfo info;
    info.box_deref_depth = box_deref_depth;
    info.field_index = found->second;
    info.type = structure.fields[info.field_index];
    // 다른 모듈의 구조체는 `export` 필드만 읽을 수 있다. 값의 타입을 적었는지 추론했는지와 무관하다.
    if (structure.decl->pos.file != e.pos.file) {
        const std::string what = "field `" + e.text + "` of `" + spelled(structure, e.pos.file) + "`";
        if (!structure.decl->fields.at(info.field_index).exported) {
            fail(e.pos, "E_MODULE_PRIVATE",
                 what + " is private to its module; the module must declare it `export " + e.text +
                     ": ...` to let other modules read it");
        }
        require_visible(info.type, e.pos, what);
    }
    const Kind leaf = leaf_type(info.type).kind;
    // 이름으로 빌린 값과 호출 결과로 빌린 값 모두 중첩 필드의 뿌리 타입을 본다.
    if ((leaf == Kind::Atomic || leaf == Kind::Channel) &&
        analysis_.exprs.at(&place_root(target)).type.is_borrowed_value())
        fail(e.pos, "E_BORROW", "a shared structure parameter cannot expose a mutable shared handle");
    return record(e, std::move(info));
}

Type Checker::check_format(const Expr& e, const Scope& scope) {
    for (const Expr& part : e.args) {
        if (part.kind == Expr::Kind::String) {
            record(part, simple_type(Kind::Text));
            continue;
        }
        const Type t = check_expr(part, scope);
        require_value(t, part.pos, "an f-string placeholder");
        if (is_protected(t)) {
            fail(part.pos, "E_PHI",
                 "f-string placeholder would render protected " + type_text(t) +
                     " as text; remove the protected value from the message");
        }
        require_displayable(t, part.pos, "an f-string placeholder");
    }
    return record(e, simple_type(Kind::Text));
}

Type Checker::check_dereference(const Expr& e, const Scope& scope) {
    static constexpr std::string_view supported = "bool, i32, i64, f32 or f64";
    const Expr& operand = e.args.front();
    const BindingType* bound = operand.kind == Expr::Kind::Name ? scope.find(operand.text) : nullptr;
    if (bound && bound->borrowed_copy) {
        Type value = check_name(operand, scope);
        return record(e, std::move(value));
    }
    const auto borrowed = [&](const std::string& what) {
        fail(e.pos, "E_BORROW", "cannot move " + what + " out of a shared borrow with `*`; only a " +
             std::string(supported) + " value bound by a pattern on a borrowed value can be dereferenced");
    };
    if (bound && bound->borrowed_pattern && (bound->is_borrowed_value() || bound->is_str_ref() || bound->kind == Kind::Cell))
        borrowed("`" + operand.text + "` (" + (bound->borrowed_string ? std::string("String") : display_type(*bound)) + ")");
    if (bound && bound->borrowed_pattern)
        fail(e.pos, "E_TYPE", "dereferencing borrowed `" + operand.text + "` of type " + display_type(*bound) +
             " is not supported yet; `*` reads only a " + std::string(supported) +
             " binding of a pattern on a borrowed value");
    const Type value = (operand.kind == Expr::Kind::Name && shared_structure_place(operand, scope))
        ? check_name(operand, scope, true)
        : check_expr(operand, scope);
    if (value.kind == Kind::Never) return record(e, value);
    if (value.kind == Kind::RawPtr) {
        if (in_phi_map_) {
            fail(e.pos, "E_PHI",
                 "Phi.map closure must be pure and cannot dereference a raw pointer [CL-72]");
        }
        if (in_contract_) {
            fail(e.pos, "E_TYPE", "a contract or assert predicate cannot dereference a raw pointer");
        }
        if (unsafe_depth_ == 0) {
            fail(e.pos, "E_TYPE",
                 "raw pointer dereference can only be used inside a #[safety(\"...\")] unsafe block");
        }
        if (!value.element || value.element->kind == Kind::Void) {
            fail(e.pos, "E_TYPE",
                 "cannot dereference void raw pointer `" + display_type(value) +
                     "`; cast to a typed pointer first with `.cast::<T>()`");
        }
        Type inner = resolve_type_vars(*value.element);
        if (!is_raw_ptr_data_type(inner)) {
            fail(e.pos, is_copy_type(inner) ? "E_TYPE" : "E_BORROW",
                 "cannot read non-FFI/non-Copy value of type `" + type_text(inner) +
                     "` out of raw pointer `" + display_type(value) + "`");
        }
        return record(e, std::move(inner));
    }
    if (!value.is_ref() && is_box(value)) {
        Type inner = resolve_type_vars(box_payload(value));
        return record(e, std::move(inner));
    }
    if (value.is_borrowed_value() && value.kind == Kind::Ref) {
        Type inner = resolve_type_vars(strip_borrow(value));
        if (inner.kind == Kind::Secret || inner.kind == Kind::PatientId) {
            fail(e.pos, "E_PHI",
                 "cannot dereference protected `" + display_type(value) + "`");
        }
        if (is_copy_type(inner)) return record(e, std::move(inner));
        fail(e.pos, "E_BORROW",
             "cannot move non-Copy value of type `" + type_text(inner) + "` out of a borrow with `*`");
    }
    if (value.is_borrowed_value() || value.is_str_ref() || (bound && bound->kind == Kind::Cell))
        borrowed("a " + display_type(value));
    fail(e.pos, "E_TYPE", "cannot dereference a value of type " + display_type(value) +
         " that is not a reference; `*` applies to a " + std::string(supported) +
         " binding of a pattern on a borrowed value");
}

Type Checker::check_slice_borrow(const Expr& e, const Scope& scope, bool is_mut, const Type* expect) {
    (void)expect;
    const Expr& operand = e.args.front();
    const bool has_range = operand.kind == Expr::Kind::Index && operand.args.size() == 2 &&
                           operand.args[1].kind == Expr::Kind::Range;
    const Expr& base = has_range ? operand.args[0] : operand;
    const Expr& root = place_root(base);
    const Type base_type = base.kind == Expr::Kind::Name && shared_structure_place(base, scope)
        ? check_name(base, scope, true)
        : check_expr(base, scope);
    const Type& base_val = base_type.referent();
    if (base_val.kind == Kind::Phi) {
        fail(e.pos, "E_PHI",
             "protected " + type_text(base_type) +
                 " cannot be sliced; patient data cannot be extracted or inspected");
    }
    const bool is_array = base_val.kind == Kind::Array;
    const bool is_vec = base_val.kind == Kind::Struct && base_val.structure && base_val.structure->is_vector();
    const bool is_slice = base_val.kind == Kind::Slice;
    if (base_type.kind != Kind::Never && !is_array && !is_vec && !is_slice) {
        fail(e.pos, "E_TYPE",
             "cannot take a slice of `" + type_text(base_type) +
                 "`; only arrays `[T; N]`, `Vec<T>`, and slices can be sliced");
    }
    const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
    if (root.kind != Expr::Kind::Name || !binding) {
        fail(e.pos, "E_BORROW", "cannot take a slice of a temporary value");
    }
    if (is_mut) {
        if (is_slice && !base_type.is_mutable_slice()) {
            fail(e.pos, "E_BORROW",
                 "cannot mutably borrow shared slice `" + type_text(base_type) + "`");
        }
        if (!is_slice && !binding->is_mutable && !binding->is_exclusive_borrow()) {
            fail(e.pos, "E_BORROW",
                 "cannot mutably borrow immutable binding `" + root.text + "`; declare it with `var`");
        }
        if (in_contract_ && predicate_outer_->find(root.text) == binding) {
            fail(e.pos, "E_TYPE",
                 "a contract or assert predicate cannot mutably borrow an enclosing binding");
        }
    }
    bool any_never = base_type.kind == Kind::Never;
    if (has_range) {
        const Expr& range = operand.args[1];
        const Type i32 = simple_type(Kind::Int32);
        for (const Expr& bound : range.args) {
            const Type bt = check_expected(bound, scope, i32);
            require_assignable(i32, bt, bound.pos, "slice range bound");
            if (bt.kind == Kind::Never) any_never = true;
        }
        ExprInfo range_info;
        range_info.type = simple_type(Kind::Range);
        record(range, std::move(range_info));
    }
    if (any_never) {
        ExprInfo info;
        info.type = simple_type(Kind::Never);
        info.slice_source = is_array ? ExprInfo::SliceSource::Array
                                     : (is_vec ? ExprInfo::SliceSource::Vec : ExprInfo::SliceSource::Slice);
        info.slice_coercion = !has_range;
        return record(e, std::move(info));
    }
    const Type elem = is_vec ? *base_val.structure->vector_element() : *base_val.element;
    Type result = slice_type(elem, is_mut);
    if (has_range) {
        ExprInfo idx_info;
        idx_info.type = result;
        record(operand, std::move(idx_info));
    }
    ExprInfo info;
    info.type = std::move(result);
    info.slice_source = is_array ? ExprInfo::SliceSource::Array
                                 : (is_vec ? ExprInfo::SliceSource::Vec : ExprInfo::SliceSource::Slice);
    info.slice_coercion = !has_range;
    info.param_borrow = binding->param_borrow;
    return record(e, std::move(info));
}


} // namespace salus::engine_detail
