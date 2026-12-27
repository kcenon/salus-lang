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
    const Type t = resolve_type_vars(raw);
    if (t.is_numeric_var()) {
        return type_text(default_type_of_var(t.infer_var));
    }
    if (!contains_infer_var_impl(t)) return type_text(t);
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
        const Type resolved = resolve_type_vars(cur);
        if (resolved.is_numeric_var()) {
            const std::uint32_t root = find_var(resolved.infer_var);
            if (root != 0) infer_ctx_->vars[root].bound_to_local = true;
            return;
        }
        if (resolved.element) self(self, *resolved.element);
        if ((resolved.kind == Kind::Struct || resolved.kind == Kind::Closure ||
             resolved.kind == Kind::RangeValue) && resolved.structure) {
            if (!seen.insert(resolved.structure).second) return;
            const StructInfo& info = *resolved.structure;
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
    if (!infer_ctx_) return type;
    if (type.is_numeric_var()) {
        const std::uint32_t root = find_var(type.infer_var);
        if (root == 0) return type;
        const InferVar& var = infer_ctx_->vars[root];
        if (var.concrete) {
            Type out = *var.concrete;
            out.quantity = out.quantity || type.quantity;
            out.text_loans = type.text_loans;
            return out;
        }
        Type out = type;
        out.kind = var.float_var ? Kind::FloatVar : Kind::IntVar;
        out.infer_var = root;
        out.quantity = var.quantity || type.quantity;
        out.unit = var.unit;
        return out;
    }
    if (type.element && contains_infer_var_impl(*type.element)) {
        Type out = type;
        out.element = std::make_shared<const Type>(resolve_type_vars(*type.element));
        out.type_id = {};
        return out;
    }
    if (type.kind == Kind::FnPtr && type.fn_sig && contains_infer_var_impl(type)) {
        std::vector<Type> params;
        params.reserve(type.fn_sig->params.size());
        for (const Type& p : type.fn_sig->params) params.push_back(resolve_type_vars(p));
        return fn_ptr_type(std::move(params), resolve_type_vars(type.fn_sig->result));
    }
    return type;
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
    Type cur = resolve_type_vars(type);
    if (cur.is_numeric_var()) {
        if (!apply_default) return cur;
        const std::uint32_t root = find_var(cur.infer_var);
        Type concrete = default_type_of_var(root);
        if (root != 0 && !infer_ctx_->vars[root].concrete) {
            infer_ctx_->vars[root].concrete = concrete;
            materialize_var_literals(root, concrete);
        }
        concrete.quantity = concrete.quantity || cur.quantity;
        concrete.text_loans = type.text_loans;
        concrete.type_id = analysis_.types.intern_type(concrete);
        return concrete;
    }
    if (!contains_infer_var_impl(cur)) {
        if (!cur.type_id.valid()) cur.type_id = analysis_.types.intern_type(cur);
        return cur;
    }
    const Position effective_pos = pos.file != 0 || pos.line != 0 ? pos : Position{};
    Type out = cur;
    if (cur.kind == Kind::Ref && cur.element && !cur.is_str_ref()) {
        out = ref_type(materialize_type(*cur.element, effective_pos, apply_default), cur.mutability);
    } else if (cur.kind == Kind::FnPtr && cur.fn_sig) {
        std::vector<Type> params;
        params.reserve(cur.fn_sig->params.size());
        for (const Type& p : cur.fn_sig->params) {
            params.push_back(materialize_type(p, effective_pos, apply_default));
        }
        out = fn_ptr_type(std::move(params), materialize_type(cur.fn_sig->result, effective_pos, apply_default));
    } else if (cur.kind == Kind::Slice && cur.element) {
        out = slice_type(materialize_type(*cur.element, effective_pos, apply_default), cur.is_mutable_slice());
    } else if (cur.kind == Kind::RawPtr && cur.element) {
        out = raw_ptr_type(materialize_type(*cur.element, effective_pos, apply_default), cur.is_mutable_ptr());
    } else if (cur.kind == Kind::Array && cur.element) {
        out = array_type(materialize_type(*cur.element, effective_pos, apply_default), cur.length, effective_pos);
    } else if (cur.kind == Kind::Phi) {
        out = phi_type(materialize_type(phi_inner(cur), effective_pos, apply_default));
    } else if (cur.kind == Kind::Secret) {
        out = secret_type(materialize_type(secret_inner(cur), effective_pos, apply_default));
    } else if (cur.kind == Kind::Channel) {
        out = channel_type(materialize_type(channel_element(cur), effective_pos, apply_default));
    } else if (cur.kind == Kind::Cell) {
        out = cell_type(materialize_type(cell_element(cur), effective_pos, apply_default));
    } else if (cur.kind == Kind::Struct && cur.structure) {
        const StructInfo& info = *cur.structure;
        if (info.is_tuple()) {
            std::vector<Type> fields;
            fields.reserve(info.fields.size());
            for (const Type& f : info.fields) fields.push_back(materialize_type(f, effective_pos, apply_default));
            out = struct_type(tuple_type(std::move(fields), effective_pos));
        } else if (is_option(cur)) {
            out = struct_type(option_type(
                materialize_type(option_payload(info), effective_pos, apply_default), effective_pos));
        } else if (is_checked_result(cur)) {
            out = struct_type(*explicit_result(
                materialize_type(result_success_type(info), effective_pos, apply_default),
                materialize_type(result_error_type(info), effective_pos, apply_default), effective_pos));
        } else if (const Type* vec_elem = info.vector_element()) {
            const StructInfo* vec_info = vector_type_of(
                materialize_type(*vec_elem, effective_pos, apply_default), effective_pos);
            if (vec_info) out = struct_type(*vec_info);
        } else if (info.is_arc() && !info.fields.empty()) {
            out = struct_type(arc_type(
                materialize_type(info.fields.front(), effective_pos, apply_default), effective_pos));
        } else if (info.is_box() && !info.fields.empty()) {
            out = struct_type(box_type(
                materialize_type(info.fields.front(), effective_pos, apply_default), effective_pos));
        } else if (info.sync_kind() == SyncKind::Mutex && info.sync_payload()) {
            out = struct_type(mutex_type(
                materialize_type(*info.sync_payload(), effective_pos, apply_default), effective_pos));
        } else if (info.sync_kind() == SyncKind::MutexGuard && info.sync_payload()) {
            out = struct_type(mutex_guard_type(
                materialize_type(*info.sync_payload(), effective_pos, apply_default), effective_pos));
        } else if (info.sync_kind() == SyncKind::RwLock && info.sync_payload()) {
            out = struct_type(rwlock_type(
                materialize_type(*info.sync_payload(), effective_pos, apply_default), effective_pos));
        } else if (info.sync_kind() == SyncKind::RwLockReadGuard && info.sync_payload()) {
            out = struct_type(rwlock_read_guard_type(
                materialize_type(*info.sync_payload(), effective_pos, apply_default), effective_pos));
        } else if (info.sync_kind() == SyncKind::RwLockWriteGuard && info.sync_payload()) {
            out = struct_type(rwlock_write_guard_type(
                materialize_type(*info.sync_payload(), effective_pos, apply_default), effective_pos));
        } else if (info.type_argument) {
            std::vector<Type> args;
            for (const Type& a : info.all_type_arguments()) {
                args.push_back(materialize_type(a, effective_pos, apply_default));
            }
            out = struct_type(structure_instance(info, std::move(args), effective_pos));
        }
    }
    out.text_loans = type.text_loans;
    out.type_id = analysis_.types.intern_type(out);
    return out;
}

Type Checker::materialize_default(const Type& type, Position pos) const {
    if (!contains_infer_var_impl(type)) return resolve_type_vars(type);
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

Type Checker::check_if(const Expr& e, const Scope& scope, const Type* expect) {
    const Type condition = check_expr(e.args[0], scope);
    require_assignable(simple_type(Kind::Bool), condition, e.args[0].pos, "`if` condition");
    const Expr& then_arm = e.args[1];
    Type result = void_type();
    if (e.args.size() == 2) {
        require_assignable(result, check_expr(then_arm, scope), then_arm.pos, "`if` without `else`");
    } else {
        const Expr& else_arm = e.args[2];
        const auto check_arm = [&](const Expr& arm, const Type* context) {
            Type type = check_expr(arm, scope, context);
            if (expect) infer_result_from(*expect, type, arm.pos);
            return type;
        };
        const auto shadows = expect && unresolved_result(*expect) ?
            result_shadowing(scope, e.pos) : ResultShadowing{};
        const bool else_first =
            (expect && unresolved_result(*expect) &&
             needs_result_context(then_arm, shadows) && !needs_result_context(else_arm, shadows)) ||
            (!expect && needs_variant_context(then_arm, scope) && !needs_variant_context(else_arm, scope));
        Type second;
        if (else_first) second = check_arm(else_arm, expect);
        Type first = check_arm(then_arm, expect);
        if (!else_first) {
            const Type first_res = resolve_type_vars(first);
            const Type* else_expect = expect ? expect
                : (first_res.kind != Kind::Never && first_res.kind != Kind::Void && !first_res.is_numeric_var()
                       ? &first_res
                       : nullptr);
            second = check_arm(else_arm, else_expect);
        }
        first = resolve_type_vars(first);
        second = resolve_type_vars(second);
        if (first.kind == Kind::Never) {
            result = second;
        } else {
            if (second.kind != Kind::Never && is_protected(first) != is_protected(second)) {
                fail(else_arm.pos, "E_PHI", "both branches of an `if` must keep patient data protected");
            }
            if (second.kind == Kind::Slice && first.kind == Kind::Slice &&
                (!expect || !expect->is_mutable_slice()) && first.is_mutable_slice() && !second.is_mutable_slice() &&
                first.element && second.element &&
                same_type(slice_type(*first.element, false), slice_type(*second.element, false))) {
                first.mutability = Mutability::Shared;
                first.type_id = {};
            }
            if (second.is_ref() && first.is_ref() &&
                (!expect || !expect->is_exclusive_borrow()) && first.is_mut() && !second.is_mut() &&
                first.element && second.element && same_type(*first.element, *second.element)) {
                first.mutability = Mutability::Shared;
                first.type_id = {};
            }
            require_assignable(first, second, else_arm.pos, "`else` branch");
            result = resolve_type_vars(join_types(resolve_type_vars(first), resolve_type_vars(second)));
        }
    }
    ExprInfo if_info;
    if_info.type = condition.kind == Kind::Never ? condition : result;
    if (if_info.type.is_borrowed_value() && e.args.size() == 3) {
        const auto& ti = analysis_.exprs.at(&e.args[1]);
        const auto& ei = analysis_.exprs.at(&e.args[2]);
        if_info.param_borrow = (ti.type.kind == Kind::Never || ti.param_borrow) &&
                               (ei.type.kind == Kind::Never || ei.param_borrow);
    }
    return record(e, std::move(if_info));
}

void Checker::check_scalar_pattern(const Pattern& p, const Type& t) {
    Type resolved = resolve_type_vars(t);
    if (resolved.is_numeric_var() && p.kind == Pattern::Kind::Integer && !resolved.quantity) {
        if (try_unify(simple_type(Kind::Int32), resolved, p.pos)) {
            resolved = resolve_type_vars(resolved);
        }
    }
    if (resolved.is_numeric_var()) resolved = materialize_default(resolved, p.pos);
    const Type& tv = resolved.referent();
    if ((tv.kind == Kind::Bool && p.kind == Pattern::Kind::Boolean) ||
        (tv.kind == Kind::Char && p.kind == Pattern::Kind::Char) ||
        (tv.kind == Kind::JobPriority && p.kind == Pattern::Kind::JobPriority) ||
        (tv.kind == Kind::RoundingMode && p.kind == Pattern::Kind::RoundingMode) ||
        ((tv.kind == Kind::Int8 || tv.kind == Kind::Int16 || (tv.kind == Kind::Int32 && !tv.quantity)) &&
         p.kind == Pattern::Kind::Integer) ||
        (tv.kind == Kind::Text && p.kind == Pattern::Kind::String)) {
        if (tv.kind == Kind::Int8 && (p.lo < std::numeric_limits<std::int8_t>::min() ||
                                      p.hi > std::numeric_limits<std::int8_t>::max())) {
            fail(p.pos, "E_TYPE", "i8 pattern is out of range [-128, 127]");
        }
        if (tv.kind == Kind::Int16 && (p.lo < std::numeric_limits<std::int16_t>::min() ||
                                       p.hi > std::numeric_limits<std::int16_t>::max())) {
            fail(p.pos, "E_TYPE", "i16 pattern is out of range [-32768, 32767]");
        }
        analysis_.patterns[&p].scalar_kind = tv.kind;
        return;
    }
    if (is_protected(resolved) && !is_enum(resolved))
        fail(p.pos, "E_PHI", "a pattern cannot inspect a protected value");
    require_result_pattern(p, resolved);
    require_option_pattern(p, resolved);
    fail(p.pos, "E_TYPE", is_enum(resolved) ? "expected a variant of `" + display_type(resolved) + "` or `_`" :
         tv.kind == Kind::Bool ? "expected a bool pattern" :
         tv.kind == Kind::Char ? "expected a character pattern" :
         is_i32_quantity(tv) ? "integer quantity patterns require a binding or wildcard" :
         tv.kind == Kind::Int8 ? "expected an i8 pattern" :
         tv.kind == Kind::Int16 ? "expected an i16 pattern" :
         tv.kind == Kind::Int32 ? "expected an i32 pattern" :
         tv.kind == Kind::Text ? "expected a string literal or `_`" : "cannot inspect " + display_type(resolved) + " with this pattern");
}

PatternInfo Checker::resolve_variant_pattern(const Pattern& p, const StructInfo& owner, Scope& names) {
    const Type owner_type = struct_type(owner);
    require_result_pattern(p, owner_type);
    require_option_pattern(p, owner_type);
    const bool builtin_pattern = is_checked_result(owner_type) &&
        (bare_result_variant(p.path) || p.path.starts_with("Result::"));
    const bool option_pattern = is_option(owner_type) &&
        (bare_option_variant(p.path) || p.path == "Option::Some" || p.path == "Option::None");
    const auto* written = builtin_pattern || option_pattern ? &owner : enum_owner(p.path, p.pos);
    if (written && written != &owner && owner.type_argument && written->decl == owner.decl && !written->type_argument) {
        written = &owner;
    }
    if (written != &owner) {
        // 경로를 이 파일에서 열거형으로 해석하지 못했고 고칠 import·한정이 있으면 식의 변형 경로와 같은 이름
        // 진단이다. 기대한 타입은 이 파일에서 보이지 않는 모듈일 수 있으므로 메시지에 넣지 않는다.
        if (!written) {
            if (const std::string hint = enum_path_hint(p.path, p.pos); !hint.empty())
                fail(p.pos, "E_NAME", "unknown enum variant `" + p.path + "`" + hint);
        }
        fail(p.pos, "E_TYPE", "expected a variant of `" + spelled(owner, p.pos.file) + "`, got `" + p.path + "`" +
                                  (written ? distinct_note(owner, *written) : std::string()));
    }
    const VariantInfo& v = lookup_variant(owner, p.path, p.variant_pos);
    const bool foreign = owner.decl->pos.file != p.pos.file;
    const bool unit_success = is_unit_result(owner_type) && v.tag == 0;
    if (p.unit_payload && !unit_success)
        fail(*p.unit_payload, "E_TYPE", "the unit payload pattern `()` requires the Ok variant of Result<void>");
    if (p.form != v.decl->form && !(unit_success && p.form == VariantForm::Tuple && p.fields.empty()))
        fail(p.pos, "E_TYPE", "pattern form does not match variant `" + p.path + "`");
    PatternInfo info{&v, {}, {}, builtin_pattern ? "Result" : option_pattern ? "Option" : ""};
    if (p.fields.size() > v.fields.size() && p.form == VariantForm::Tuple)
        fail(p.pos, "E_TYPE", "too many slots in tuple pattern `" + p.path + "`");
    std::vector<bool> seen(v.fields.size());
    for (std::size_t i = 0; i < p.fields.size(); ++i) {
        const PatternField& f = p.fields[i];
        std::size_t index = i;
        if (p.form == VariantForm::Record) {
            const auto it = v.field_indices.find(f.field.name);
            if (it == v.field_indices.end()) fail(f.field.pos, "E_NAME", "unknown pattern field `" + f.field.name + "`");
            index = it->second;
            if (seen[index]) fail(f.field.pos, "E_NAME", "repeated pattern field `" + f.field.name + "`");
        }
        seen[index] = true;
        info.fields.push_back(index);
        const Pattern& child = f.pattern;
        const Type& type = v.fields[index];
        const bool none_variant = child.contextual_none && is_option(type);
        if (child.kind == Pattern::Kind::Wildcard) continue;
        if (child.kind == Pattern::Kind::Binding && !none_variant) {
            if (foreign) require_visible(type, child.pos, "pattern binding `" + child.path + "`");
            if (!names.locals.emplace(child.path, BindingType(type, false, child.pos)).second)
                fail(child.pos, "E_NAME", "duplicate pattern binding `" + child.path + "`");
            info.bindings.push_back({child.path, {{&v, index}}, type});
        } else if (child.kind == Pattern::Kind::Tuple) {
            if (foreign) require_visible(type, child.pos, "nested pattern");
            auto nested = resolve_tuple_pattern(child, type, names);
            for (auto& binding : nested.bindings) {
                binding.path.insert(binding.path.begin(), PatternStep{&v, index});
                info.bindings.push_back(std::move(binding));
            }
            nested.bindings.clear();
            analysis_.patterns[&child] = std::move(nested);
            if (infer_ctx_) infer_ctx_->recorded_patterns.push_back(&child);
        } else if (child.kind == Pattern::Kind::Variant || none_variant) {
            if (foreign) require_visible(type, child.pos, "nested pattern");
            if (!is_protected(type)) {
                require_result_pattern(child, type);
                require_option_pattern(child, type);
            }
            if (!is_enum(type))
                fail(child.pos, is_protected(type) ? "E_PHI" : "E_TYPE",
                     "a nested variant pattern needs an enum payload, got " + type_text(type));
            auto nested = resolve_variant_pattern(child, *type.referent().structure, names);
            for (auto& binding : nested.bindings) {
                binding.path.insert(binding.path.begin(), PatternStep{&v, index});
                info.bindings.push_back(std::move(binding));
            }
            nested.bindings.clear();
            analysis_.patterns[&child] = std::move(nested);
            if (infer_ctx_) infer_ctx_->recorded_patterns.push_back(&child);
        } else {
            if (foreign) require_visible(type, child.pos, "nested pattern");
            check_scalar_pattern(child, type);
        }
    }
    if (!p.rest && p.fields.size() != v.fields.size())
        fail(p.pos, "E_TYPE", "missing payload in pattern `" + p.path + "`; bind or discard each field");
    if (infer_ctx_ && contains_infer_var_impl(owner_type)) {
        infer_ctx_->variant_owners.emplace(&v, &owner);
    }
    return info;
}

PatternInfo Checker::resolve_tuple_pattern(const Pattern& pattern, const Type& subject, Scope& names) {
    const Type& subj = subject.referent();
    if (subj.kind != Kind::Struct || !subj.structure->is_tuple())
        fail(pattern.pos, "E_TYPE", "a tuple pattern needs a tuple value, got " + type_text(subject));
    const auto& tuple = *subj.structure;
    if (pattern.fields.size() != tuple.fields.size())
        fail(pattern.pos, "E_TYPE", "tuple pattern has " + std::to_string(pattern.fields.size()) +
             " slots but its value has " + std::to_string(tuple.fields.size()) + " elements");
    PatternInfo info;
    info.tuple = &tuple;
    for (std::size_t i = 0; i < pattern.fields.size(); ++i) {
        const auto& child = pattern.fields[i].pattern;
        const auto& type = tuple.fields[i];
        const PatternStep step{nullptr, i, &tuple};
        if (child.kind == Pattern::Kind::Wildcard) continue;
        if (child.kind == Pattern::Kind::Tuple) {
            auto nested = resolve_tuple_pattern(child, type, names);
            for (auto& binding : nested.bindings) {
                binding.path.insert(binding.path.begin(), step);
                info.bindings.push_back(std::move(binding));
            }
            nested.bindings.clear();
            analysis_.patterns[&child] = std::move(nested);
            if (infer_ctx_) infer_ctx_->recorded_patterns.push_back(&child);
            continue;
        }
        if (child.kind != Pattern::Kind::Binding || (child.contextual_none && is_option(type)))
            fail(child.pos, "E_TYPE", "tuple patterns currently require a name, `_` or another tuple in each slot");
        if (!names.locals.emplace(child.path, BindingType(type, false, child.pos)).second)
            fail(child.pos, "E_NAME", "duplicate pattern binding `" + child.path + "`");
        info.bindings.push_back({child.path, {step}, type});
    }
    return info;
}

void Checker::align_alternatives(const Pattern& p, const Pattern& first, const Scope& names, const Scope& expected) {
    const auto mismatch = [&] { fail(p.pos, "E_MATCH", "match alternatives must bind the same names and types"); };
    if (expected.locals.size() != names.locals.size()) mismatch();
    for (const auto& [name, type] : names.locals) {
        const auto it = expected.locals.find(name);
        if (it == expected.locals.end() || !same_type(it->second, type) ||
            leaf_type(it->second).quantity != leaf_type(type).quantity) mismatch();
    }
    if (names.locals.empty()) return;
    // 대안들이 필드를 서로 다른 순서로 나열하더라도 선언/해제 순서는 하나로 유지한다.
    auto& current = analysis_.patterns.at(&p).bindings;
    std::unordered_map<std::string, PatternBinding> bindings;
    for (auto& binding : current) {
        const auto name = binding.name;
        bindings.emplace(name, std::move(binding));
    }
    current.clear();
    for (const auto& binding : analysis_.patterns.at(&first).bindings)
        current.push_back(std::move(bindings.at(binding.name)));
}

Checker::Scope Checker::check_alternatives(const std::vector<Pattern>& patterns, PatternDomain& domain,
                             const Scope& outer, bool guarded, bool& reachable, bool borrowed_subject) {
    Scope common{&outer, {}};
    for (const Pattern& p : patterns) {
        Scope names{&outer, {}};
        auto lo = domain.low, hi = domain.high;
        const Type& t = domain.type.referent();
        const bool none_variant = p.contextual_none && is_option(t);
        if (p.kind == Pattern::Kind::Binding && !none_variant) {
            // 일반 패턴 바인딩은 값을 소유한다. 빌린 Vec 원소의 패턴은 아래에서 따로 처리한다.
            if (domain.type.is_borrowed_value() && !borrowed_subject)
                fail(p.pos, "E_BORROW", "bind a returned reference with a plain `let` instead of a pattern");
            names.locals.emplace(p.path, BindingType(domain.type, false, p.pos));
            analysis_.patterns[&p] = {nullptr, {{p.path, {}, domain.type}}, {}};
            if (infer_ctx_) infer_ctx_->recorded_patterns.push_back(&p);
        } else if (p.kind == Pattern::Kind::Tuple) {
            analysis_.patterns[&p] = resolve_tuple_pattern(p, t, names);
            if (infer_ctx_) infer_ctx_->recorded_patterns.push_back(&p);
        } else if (p.kind != Pattern::Kind::Wildcard) {
            if (is_enum(t) && (p.kind == Pattern::Kind::Variant || none_variant)) {
                PatternInfo info = resolve_variant_pattern(p, *t.structure, names);
                lo = hi = info.variant->tag;
                analysis_.patterns[&p] = std::move(info);
                if (infer_ctx_) infer_ctx_->recorded_patterns.push_back(&p);
            } else {
                check_scalar_pattern(p, t);
                lo = p.lo;
                hi = p.hi;
            }
        }
        if (borrowed_subject && !names.locals.empty()) {
            for (auto& binding : analysis_.patterns.at(&p).bindings) {
                auto& local = names.locals.at(binding.name);
                local.borrowed_string = local.owned_text;
                borrow_vector_element(local, {local.position, binding.name}, scope_level(names));
                local.borrowed_copy = dereferenceable_copy(local);
                local.borrowed_pattern = true;
                binding.type = local;
            }
        }
        if (&p == &patterns.front()) common.locals = std::move(names.locals);
        else align_alternatives(p, patterns.front(), names, common);
        if (domain.include(p, lo, hi, guarded)) reachable = true;
    }
    for (const auto& [_, bound] : common.locals) mark_bound_to_local(bound);
    return common;
}

void Checker::check_break(const Expr& e, const Scope& scope, LoopBreaks& target) {
    target.any = true;
    if (e.args.empty()) {
        if (target.valued)
            fail(e.pos, "E_TYPE", "this `break` needs a value; the `break` at " + position_text(*target.valued) +
                 " gives this `loop` a value");
        if (!target.bare) target.bare = e.pos;
        return;
    }
    const Expr& value = e.args.front();
    if (!target.takes_value)
        fail(e.pos, "E_TYPE", "`break` with a value is only allowed inside `loop`; `while` and `for` produce no value");
    if (target.bare)
        fail(e.pos, "E_TYPE", "this `break` gives a value but the `break` at " + position_text(*target.bare) +
             " does not; every `break` of a `loop` must give a value or none must");
    // 값 식 안의 값 없는 break(`break { if c { break; } 5 }`, `break break;`)도 같은 loop를 끝내므로,
    // 값 식을 검사하기 전에 이 break를 기록해야 그 break가 혼용 검사에 걸린다.
    if (!target.valued) target.valued = e.pos;
    std::optional<Type> resolved_value;
    if (target.value) resolved_value = resolve_type_vars(*target.value);
    const Type* context = (target.expect && !target.expect_is_cast_hint)
        ? target.expect
        : (resolved_value && !resolved_value->is_numeric_var() ? &*resolved_value : target.expect);
    Type type = context ? check_expected(value, scope, *context) : check_expr(value, scope);
    type = resolve_type_vars(type);
    require_value(type, value.pos, "`break`");
    if (target.expect && !target.expect_is_cast_hint && type.kind != Kind::Never)
        require_assignable(*target.expect, type, value.pos, "`break` value");
    reject_local_text_escape(type, target.level, value.pos);
    type = resolve_type_vars(type);
    if (type.kind == Kind::Never) return;
    if (target.value) {
        const Type prev = resolve_type_vars(*target.value);
        require_assignable(prev, type, value.pos, "`break` value");
        target.value = resolve_type_vars(join_types(resolve_type_vars(prev), resolve_type_vars(type)));
    } else {
        target.value = type;
    }
}

Type Checker::check_loop(const Expr& e, const Scope& scope, const Type* expect) {
    LoopBreaks breaks;
    breaks.takes_value = true;
    breaks.expect = expect && expect->kind != Kind::Void && expect->kind != Kind::Never ? expect : nullptr;
    breaks.expect_is_cast_hint = breaks.expect && breaks.expect == cast_expect_;
    breaks.level = scope_level(scope) + 1;
    const LoopTarget target(loop_break_, &breaks);
    const Expr& block = e.args.front();
    require_assignable(void_type(), check_expr(block, scope), block.pos, "loop body");
    // break가 없거나 모든 break 값이 발산하면(`break return 1;`) loop도 발산한다.
    ExprInfo info;
    info.type = (!breaks.any || (breaks.valued && !breaks.value))
        ? simple_type(Kind::Never)
        : (breaks.value ? resolve_type_vars(*breaks.value) : void_type());
    return record(e, std::move(info));
}

Type Checker::check_while(const Expr& e, const Scope& scope) {
    LoopBreaks breaks;
    const LoopTarget target(loop_break_, &breaks);
    const Expr& head = e.args.front();
    const bool patterned = e.kind == Expr::Kind::WhileLet;
    Type subject = check_expr(head, scope);
    Scope body{&scope, {}};
    bool always = head.kind == Expr::Kind::Boolean && head.text == "true";
    if (patterned) {
        if (subject.kind == Kind::Void) fail(head.pos, "E_TYPE", "a pattern requires a value");
        const auto& patterns = e.arms.front().patterns;
        Type type = subject;
        if (type.is_numeric_var()) type = materialize_default(type, head.pos);
        if (type.kind == Kind::Never) {
            type = simple_type(Kind::Int32);
            infer_pattern_type(type, patterns);
        }
        PatternDomain domain = domain_for(type, head.pos);
        bool reachable = false;
        body = check_alternatives(patterns, domain, scope, false, reachable);
        always = !domain.missing();
        analysis_.exprs.at(&head).pattern_exhaustive = always;
    } else {
        require_assignable(simple_type(Kind::Bool), subject, head.pos, "`while` condition");
    }
    const Expr& block = e.args.back();
    require_assignable(void_type(), check_expr(block, body), block.pos, "loop body");
    return record(e, !breaks.any && (always || subject.kind == Kind::Never) ? simple_type(Kind::Never) : void_type());
}

const Function& Checker::check_async_producer(const Type& producer, const Expr& source, const Scope& scope) {
    if (producer.is_borrowed_value() || shared_structure_place(source, scope))
        fail(source.pos, "E_BORROW", "`for await` needs an owned producer; it cannot iterate a borrowed value");
    const Function* next = receiver_method(producer, "next");
    if (!next || !next->is_async || !next->borrowed_receiver() || next->mutable_receiver() ||
        next->type_parameter || next->params.size() != 1) {
        fail(source.pos, is_protected(producer) ? "E_PHI" : "E_TYPE",
             "`for await` needs a producer with `async fn next(&self) -> Option<T>`, found " + type_text(producer));
    }
    const Type& prod_val = producer.referent();
    if (next->pos.file != source.pos.file) {
        if (!prod_val.structure->decl->exported || !next->exported)
            fail(source.pos, "E_MODULE_PRIVATE", "method `.next()` is private to its defining module");
        require_imported_signature(*next, source.pos, ".next");
    }
    const Type& result = analysis_.signatures.at(next).result;
    if (!is_option(result))
        fail(source.pos, "E_TYPE", "`for await` needs `.next()` to return Option<T>, found " + type_text(result));
    note_call(*next, source.pos);
    note_drops(result, source.pos);
    note_drops(producer, source.pos);
    return *next;
}

Type Checker::check_for(const Expr& e, const Scope& scope) {
    const Expr& iterable = e.args.front();
    Type sequence;
    std::optional<VectorLoan> loan;
    if (e.for_await) require_task_context(*e.for_await, "`for await`");
    if (!e.for_await && cell_address(iterable) &&
        !(iterable.args.front().kind == Expr::Kind::Index && iterable.args.front().args.size() == 2 &&
          iterable.args.front().args[1].kind == Expr::Kind::Range)) {
        const Expr& owner = iterable.args.front();
        const Type source = owner.kind == Expr::Kind::Name ? check_name(owner, scope, true) : check_expr(owner, scope);
        const Type& src_val = source.referent();
        if (src_val.kind == Kind::Struct && src_val.structure->is_vector()) {
            loan = vector_place(owner, scope);
            if (!loan->root)
                fail(owner.pos, "E_BORROW", "shared Vec iteration requires a named Vec or a field of a named value");
            sequence = with_borrow(source, Mutability::Shared);
            record(iterable, sequence);
        } else {
            sequence = check_expr(iterable, scope);
        }
    } else {
        sequence = check_expr(iterable, scope);
    }
    const auto& patterns = e.arms.front().patterns;
    Type element;
    ExprInfo info;
    const Type& seq_val = sequence.referent();
    if (e.for_await && sequence.kind != Kind::Never) {
        info.callee = &check_async_producer(sequence, iterable, scope);
        const Type& result = analysis_.signatures.at(info.callee).result;
        element = option_payload(*result.structure);
    } else if (loan) {
        element = *seq_val.structure->vector_element();
    } else if (seq_val.kind == Kind::Array) {
        element = *seq_val.element;
    } else if (seq_val.kind == Kind::Slice) {
        element = *seq_val.element;
        const Expr* target = &iterable;
        while (target->kind == Expr::Kind::Unary && (target->text == "&" || target->text == "&mut")) {
            target = &target->args.front();
        }
        if (target->kind == Expr::Kind::Index && target->args.size() == 2 &&
            target->args[1].kind == Expr::Kind::Range) {
            target = &target->args.front();
        }
        const Expr& root_expr = place_root(*target);
        if (root_expr.kind == Expr::Kind::Name) {
            const Type* base_t = analysis_.exprs.contains(target) ? &analysis_.exprs.at(target).type : nullptr;
            const Type* base_val = base_t ? &base_t->referent() : nullptr;
            if (base_val && base_val->kind == Kind::Struct && base_val->structure && base_val->structure->is_vector()) {
                VectorLoan candidate = vector_place(*target, scope);
                if (candidate.root) loan = std::move(candidate);
            }
        }
    } else if (seq_val.kind == Kind::Range) {
        element = simple_type(Kind::Int32);
    } else if (sequence.kind == Kind::Never) {
        element = simple_type(Kind::Int32);
        infer_pattern_type(element, patterns);
    } else {
        fail(iterable.pos, is_protected(sequence) ? "E_PHI" : "E_TYPE",
             "`for` expects a fixed array [T; N], Range<i32>, slice (&[T]/&mut [T]), or shared Vec (`&values`), found " +
                 display_type(sequence));
    }
    PatternDomain domain = domain_for(element, iterable.pos);
    bool reachable = false;
    const Scope body = check_alternatives(patterns, domain, scope, false, reachable,
                                          loan.has_value() || sequence.kind == Kind::Slice);
    if (const auto missing = domain.missing()) {
        fail(patterns.front().pos, "E_MATCH", (missing->uncertain ? "cannot prove for pattern covers " :
             "refutable for pattern: missing ") + domain.witness(*missing) +
             ". Use `if let` in the loop body to filter elements");
    }
    LoopBreaks breaks;
    const LoopTarget target(loop_break_, &breaks);
    const Expr& block = e.args.back();
    const auto* outer = vector_loan_;
    if (loan) vector_loan_ = &*loan;
    Type result;
    try { result = check_expr(block, body); }
    catch (...) { vector_loan_ = outer; throw; }
    vector_loan_ = outer;
    require_assignable(void_type(), result, block.pos, "loop body");
    info.type = sequence.kind == Kind::Never ? sequence : void_type();
    return record(e, std::move(info));
}

Type Checker::check_pattern_let(const Statement& st, Scope& scope) {
    Type type = binding_type(st, scope);
    if ((is_checked_result(type) || is_owned_future(type)) && !explicit_discard(st) &&
        std::ranges::any_of(st.patterns, [](const Pattern& pattern) {
            return pattern.kind == Pattern::Kind::Wildcard;
        }))
        fail(st.patterns.front().pos, "E_TYPE", "discard with `let _ =`");
    auto& initializer = analysis_.exprs.at(&st.values.front());
    if (initializer.discarded_async_call) {
        // 합성 퓨처 값을 만들지 않는다. 단일 와일드카드에 전달할 바인딩도 없다.
        analysis_.patterns.try_emplace(&st.patterns.front());
        initializer.pattern_exhaustive = true;
        return type;
    }
    if (type.kind == Kind::Never) {
        type = simple_type(Kind::Int32);
        infer_pattern_type(type, st.patterns);
    }
    PatternDomain domain = domain_for(type, st.pos);
    bool reachable = false;
    const Scope names = check_alternatives(st.patterns, domain, scope, false, reachable);
    const auto missing = domain.missing();
    analysis_.exprs.at(&st.values.front()).pattern_exhaustive = !missing;
    if (st.values.size() == 2) {
        const Expr& fallback = st.values[1];
        if (check_expr(fallback, scope).kind != Kind::Never) {
            const char* hint = loop_break_ ? "Use a break, continue or return, or use `if let`" :
                                             "Add a return or use `if let`";
            fail(fallback.pos, "E_MATCH", std::string("the `else` block of a pattern binding must exit. ") + hint);
        }
    } else if (missing) {
        fail(st.patterns.front().pos, "E_MATCH", (missing->uncertain ? "cannot prove let pattern covers " :
             "refutable let pattern: missing ") + domain.witness(*missing) + ". Add an `else` block that exits");
    }
    for (const auto& [name, bound] : names.locals) {
        require_new_binding(name, scope, st.patterns.front().pos);
        scope.locals.emplace(name, BindingType(bound, st.is_mutable, bound.position));
    }
    return analysis_.exprs.at(&st.values.front()).type;
}

Type Checker::check_match(const Expr& e, const Scope& scope, const Type* expect) {
    const bool conditional = e.kind == Expr::Kind::IfLet;
    const Expr& input = e.args.front();
    const auto* bound = input.kind == Expr::Kind::Name ? scope.find(input.text) : nullptr;
    const bool tuple_or_enum = bound && (is_enum(*bound) ||
        (bound->referent().kind == Kind::Struct && bound->referent().structure &&
         bound->referent().structure->is_tuple()));
    bool shared = bound && bound->is_borrowed_value() && tuple_or_enum;
    Type subject = shared ? check_name(input, scope, true) : check_expr(input, scope);
    if (subject.is_numeric_var() && !conditional) {
        subject = materialize_default(subject, input.pos);
    }
    const Type& subj_val = subject.referent();
    const bool tuple = subj_val.kind == Kind::Struct && subj_val.structure->is_tuple();
    if (!shared && subject.is_borrowed_value() && (is_enum(subject) || tuple)) shared = true;
    if (!conditional && is_protected(subject) && !is_enum(subject) && !tuple)
        fail(e.args.front().pos, "E_PHI", "match cannot inspect a protected subject");
    if (!conditional && subj_val.kind != Kind::Bool && subj_val.kind != Kind::Int8 &&
        subj_val.kind != Kind::Int16 && subj_val.kind != Kind::Int32 && subj_val.kind != Kind::Char &&
        subj_val.kind != Kind::Text && subject.kind != Kind::Never && subj_val.kind != Kind::JobPriority &&
        subj_val.kind != Kind::RoundingMode && !is_enum(subject) && !tuple)
        fail(e.args.front().pos, "E_TYPE",
             "match subject must be bool, i8, i16, i32, char, str or an enum, got " + display_type(subject));
    if (subject.kind == Kind::Void) fail(e.args.front().pos, "E_TYPE", "a pattern requires a value");
    Type type = subject;
    if (type.kind == Kind::Never) {
        if (e.arms.empty()) return record(e, subject);
        type = simple_type(Kind::Int32);
        for (const MatchArm& arm : e.arms) infer_pattern_type(type, arm.patterns);
    }
    PatternDomain domain = domain_for(type, e.pos);
    std::vector<Scope> scopes;
    for (const MatchArm& arm : e.arms) {
        bool reachable = false;
        scopes.push_back(check_alternatives(arm.patterns, domain, scope, arm.guard.has_value(), reachable, shared));
        if (conditional && &arm == &e.arms.front())
            analysis_.exprs.at(&e.args.front()).pattern_exhaustive = !domain.missing();
        if (!reachable && !conditional) fail(arm.patterns.front().pos, "E_MATCH", "unreachable match arm");
    }
    if (!conditional) {
        if (const auto missing = domain.missing())
            fail(e.pos, "E_MATCH", (missing->uncertain ? "cannot prove match covers " : "non-exhaustive match: missing ") +
                 domain.witness(*missing) + (missing->uncertain || type.is_text() ?
                 "; add an unguarded `_` arm" : "; add an unguarded arm"));
    }

    std::vector<Type> values(e.arms.size());
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < e.arms.size(); ++i) order.push_back(i);
    if (expect && unresolved_result(*expect) && !e.implicit_else) {
        std::stable_partition(order.begin(), order.end(), [&](std::size_t i) {
            return !needs_result_context(e.args[e.arms[i].value], result_shadowing(scopes[i], e.pos));
        });
    } else if (!expect && !e.implicit_else) {
        std::stable_partition(order.begin(), order.end(), [&](std::size_t i) {
            return !needs_variant_context(e.args[e.arms[i].value], scopes[i]);
        });
    }
    std::optional<Type> context_storage;
    if (expect) context_storage = *expect;
    for (const std::size_t i : order) {
        const MatchArm& arm = e.arms[i];
        const Scope& local = scopes[i];
        if (arm.guard) {
            const Expr& guard = e.args[*arm.guard];
            require_assignable(simple_type(Kind::Bool), check_expr(guard, local), guard.pos, "match guard");
        }
        const Expr& expression = e.args[arm.value];
        const Type value = values[i] = check_expr(expression, local, context_storage ? &*context_storage : nullptr);
        reject_local_text_escape(value, scope_level(local), expression.pos);
        if (expect && !e.implicit_else) infer_result_from(*expect, value, expression.pos);
        if (!context_storage && !e.implicit_else && value.kind != Kind::Never && value.kind != Kind::Void &&
            !value.is_numeric_var()) {
            context_storage = value;
        }
    }
    Type result = simple_type(Kind::Never);
    if (e.implicit_else)
        require_assignable(void_type(), values.front(), e.args[1].pos, "`if let` without `else`");
    for (std::size_t i = 0; i < e.arms.size(); ++i) {
        const Expr& arm = e.args[e.arms[i].value];
        Type value = resolve_type_vars(values[i]);
        if (value.kind == Kind::Never) continue;
        if (result.kind == Kind::Never) { result = value; continue; }
        if (is_protected(result) != is_protected(value))
            fail(arm.pos, "E_PHI", conditional ? "both branches of an `if let` must keep patient data protected" :
                                               "all match arms must keep patient data protected");
        if (result.kind == Kind::Slice && value.kind == Kind::Slice &&
            (!expect || !expect->is_mutable_slice()) && result.is_mutable_slice() && !value.is_mutable_slice() &&
            result.element && value.element &&
            same_type(slice_type(*result.element, false), slice_type(*value.element, false))) {
            result.mutability = Mutability::Shared;
            result.type_id = {};
        }
        if (result.is_ref() && value.is_ref() &&
            (!expect || !expect->is_exclusive_borrow()) && result.is_mut() && !value.is_mut() &&
            result.element && value.element && same_type(*result.element, *value.element)) {
            result.mutability = Mutability::Shared;
            result.type_id = {};
        }
        require_assignable(result, value, arm.pos, conditional ? "`if let` branch" : "match arm");
        result = resolve_type_vars(join_types(resolve_type_vars(result), resolve_type_vars(value)));
    }
    ExprInfo info;
    info.type = subject.kind == Kind::Never ? subject : result;
    if (info.type.is_borrowed_value()) {
        info.param_borrow = !e.arms.empty() && std::ranges::all_of(e.arms, [&](const MatchArm& arm) {
            const auto& ai = analysis_.exprs.at(&e.args[arm.value]);
            return ai.type.kind == Kind::Never || ai.param_borrow;
        });
    }
    return record(e, std::move(info));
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

Type Checker::check_unary(const Expr& e, const Scope& scope, const Type* expect) {
    const std::string op = compact(e.text);
    if (op == "*") return check_dereference(e, scope);
    if (op == "&" || op == "&mut") {
        const bool is_mut = op == "&mut";
        const Expr& operand = e.args.front();
        if (operand.kind == Expr::Kind::Index && operand.args.size() == 2 &&
            operand.args[1].kind == Expr::Kind::Range) {
            return check_slice_borrow(e, scope, is_mut, expect);
        }
        if (operand.kind == Expr::Kind::Unary && compact(operand.text) == "*") {
            return check_reborrow_chain(e, operand, scope, is_mut);
        }
        const Type value = operand.kind == Expr::Kind::Name && shared_structure_place(operand, scope)
            ? check_name(operand, scope, true)
            : check_expr(operand, scope);
        const Type& val = value.referent();
        const bool want_fixed_array_ref = expect && expect->kind == Kind::Ref && expect->element &&
                                          expect->element->kind == Kind::Array;
        if (val.kind == Kind::Slice || (!want_fixed_array_ref && val.kind == Kind::Array) ||
            (expect && expect->kind == Kind::Slice &&
             val.kind == Kind::Struct && val.structure && val.structure->is_vector())) {
            return check_slice_borrow(e, scope, is_mut, expect);
        }
        if (!is_mut && value.kind == Kind::Cell) {
            if (operand.kind != Expr::Kind::Name)
                fail(operand.pos, "E_TYPE", "a shared Cell reference needs a named Cell<i32> owner");
            fail(e.pos, "E_TYPE", "a shared Cell reference needs a local let binding or synchronous call argument");
        }
        if (!is_mut && value.is_owned_text() &&
            !(expect && expect->kind == Kind::Ref && expect->element && expect->element->is_owned_text())) {
            if (in_cell_) fail(e.pos, "E_BORROW", "a shared string borrow requires a function scope");
            if (operand.kind != Expr::Kind::Name)
                fail(e.pos, "E_LIFETIME", "a shared string reference needs a named String owner. Bind the String with let first");
            const Scope* owner = &scope;
            while (!owner->locals.contains(operand.text)) owner = owner->parent;
            Type reference = string_view_type();
            reference.text_loans.push_back({TextLoan::Origin::Local, scope_level(*owner),
                                            owner->locals.at(operand.text).position, operand.text});
            return record(e, std::move(reference));
        }
        if (val.kind == Kind::PatientId)
            fail(e.pos, "E_BORROW", is_mut ? "cannot form a mutable `&mut PatientId` reference"
                                           : "a shared PatientId reference is only allowed as an argument for a shared parameter");
        if (val.kind == Kind::Secret)
            fail(e.pos, "E_PHI",
                 is_mut ? "cannot form a mutable `&mut " + type_text(val) + "` reference [CL-43]"
                        : "a shared Secret reference is only allowed as an argument for a shared parameter [CL-43]");
        if (operand.kind == Expr::Kind::Name && value.is_borrowed_value()) {
            if (is_mut && !value.is_exclusive_borrow())
                fail(e.pos, "E_BORROW", "cannot mutably borrow through a shared `&` reference");
            if (!is_mut && !value.is_exclusive_borrow())
                fail(e.pos, "E_BORROW", "pass an already shared structure parameter by name");
        }
        if (val.is_borrowed() || val.kind == Kind::Void || val.kind == Kind::Never ||
            val.kind == Kind::TaskScope || val.kind == Kind::Closure || is_sync_guard(val)) {
            fail(e.pos, "E_TYPE", "cannot borrow value of type `" + type_text(value) + "`");
        }
        const Expr& root = place_root(operand);
        const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
        if (!binding) {
            fail(e.pos, "E_BORROW", is_mut ? "cannot mutably borrow a temporary value" : "cannot borrow a temporary value");
        }
        if (is_mut) {
            if (!binding->is_mutable && !binding->is_exclusive_borrow())
                fail(e.pos, "E_BORROW", "cannot mutably borrow immutable binding `" + root.text + "`; declare it with `var`");
            if (in_contract_ && predicate_outer_->find(root.text) == binding)
                fail(e.pos, "E_TYPE", "a contract or assert predicate cannot mutably borrow an enclosing binding");
        }
        ExprInfo info;
        info.type = ref_type(strip_borrow(value), is_mut ? Mutability::Mutable : Mutability::Shared);
        info.param_borrow = binding->param_borrow;
        return record(e, std::move(info));
    }
    if (e.args.size() != 1) {
        fail(e.pos, "E_TYPE", "malformed unary expression");
    }
    const Expr& operand = e.args[0];
    const bool negate = op == "-";
    const bool bitnot = op == "~";
    if (negate && operand.kind == Expr::Kind::Number && infer_ctx_) {
        const bool int_spelled = is_integer_literal(operand.text);
        Unit unit{};
        bool quantity = false;
        if (!operand.unit.empty()) {
            if (is_blank(operand.unit)) fail_empty_unit(operand.pos);
            unit = parse_unit(operand.unit, operand.pos);
            quantity = true;
        }
        const auto value_ok = parse_number(operand.text);
        if (!value_ok) fail(operand.pos, "E_TYPE", "malformed numeric literal; use a decimal such as 1.5 or 2e3");
        const InferFlavor flavor = !int_spelled ? InferFlavor::Float
                                                : (quantity ? InferFlavor::UnitInt : InferFlavor::Int);
        const Type var_ty = fresh_int_var(flavor, unit, quantity, e.pos);
        ExprInfo num_info;
        num_info.type = var_ty;
        if (flavor == InferFlavor::Float) num_info.number = *value_ok;
        record(operand, std::move(num_info));
        ExprInfo expr_info;
        expr_info.type = var_ty;
        const Type recorded = record(e, std::move(expr_info));
        const auto site_idx = static_cast<std::uint32_t>(infer_ctx_->literal_sites.size());
        infer_ctx_->literal_sites.push_back(LiteralSite{&e, &operand, true, flavor, unit, quantity, var_ty.infer_var});
        infer_ctx_->vars[var_ty.infer_var].sites.push_back(site_idx);
        return recorded;
    }
    if (negate && expect && expect->kind == Kind::Int32 && !expect->quantity && is_bare_integer(operand)) {
        return record_i32_literal(e, operand.text, true);
    }
    const Type t = check_expr(operand, scope, (negate || op == "+" || bitnot) ? expect : nullptr);
    if (t.kind == Kind::Never) return record(e, t);
    if (op == "!") {
        require_assignable(simple_type(Kind::Bool), t, e.pos, "unary `!`");
        return record(e, t);
    }
    if (t.is_numeric_var() && (negate || op == "+" || bitnot)) {
        if (bitnot) {
            if (t.quantity) {
                fail(e.pos, "E_UNIT", "bitwise `~` requires a bare integer operand without units, got " + display_type(t));
            }
            const std::uint32_t root = find_var(t.infer_var);
            if (root != 0 && infer_ctx_->vars[root].float_var) {
                fail(e.pos, "E_TYPE",
                     "bitwise `~` requires an integer operand (i8, i16, i32, i64, u8, u16, u32, u64, or usize) but got " +
                         display_type(t));
            }
            if (root != 0) infer_ctx_->vars[root].int_only = true;
        } else if (negate && t.quantity && is_affine_unit(t.unit)) {
            fail(e.pos, "E_UNIT",
                 "unary `-` cannot negate a computed " + display_type(t) +
                     " temperature point; write a negative point as a literal (e.g. -40[Cel]), "
                     "or subtract points to get a " + type_text(number_type(difference_unit(t.unit), true)) +
                     " difference and negate that");
        }
        infer_ctx_->deferred_unaries.push_back(DeferredUnary{&e, t, op, e.pos});
        return record(e, t);
    }
    validate_unary_types(e, op, t, e.pos);
    if (const auto special = explicit_f64_nonfinite(e); t.kind == Kind::Number && special) {
        ExprInfo info;
        info.type = t;
        info.explicit_nonfinite = true;
        info.constant_scalar = *special;
        return record(e, std::move(info));
    }
    return record(e, t);
}

void Checker::validate_unary_types(const Expr& e, const std::string& op, const Type& t, Position pos) {
    if (t.kind == Kind::Never) return;
    const Expr& operand = e.args[0];
    const bool negate = op == "-";
    const bool bitnot = op == "~";
    if (op == "!") {
        require_assignable(simple_type(Kind::Bool), t, pos, "unary `!`");
        return;
    }
    if (bitnot) {
        require_value(t, operand.pos, "unary `~`");
        if (is_protected(t)) {
            fail(pos, "E_PHI",
                 "bitwise operation on protected " + type_text(t) + " is not allowed; patient data must stay opaque");
        }
        if (t.quantity) {
            fail(pos, "E_UNIT", "bitwise `~` requires a bare integer operand without units, got " + type_text(t));
        }
        if (!is_signed_integer(t.kind) && !is_unsigned_integer(t.kind)) {
            fail(pos, "E_TYPE",
                 "unary `~` requires an integer operand (i8, i16, i32, i64, u8, u16, u32, u64, or usize) but got " +
                     type_text(t));
        }
        return;
    }
    if (op != "-" && op != "+") {
        fail(pos, "E_TYPE", "unsupported unary operator `" + op + "`");
    }
    require_value(t, operand.pos, "unary `" + op + "`");
    if (is_protected(t)) {
        fail(pos, "E_PHI",
             "arithmetic on protected " + type_text(t) + " is not allowed; patient data must stay opaque");
    }
    if (t.kind != Kind::Number && t.kind != Kind::Float32 && !is_signed_integer(t.kind)) {
        fail(pos, "E_TYPE",
             "unary `" + op + "` requires a signed numeric operand (f32, f64, i8, i16, i32, or i64) but got " +
                 type_text(t));
    }
    // 아핀 척도 위의 점에는 덧셈 역원이 없다. 계산된 값으로서 -(10[Cel])은
    // 무엇의 -10 °C도 아니다. -40[Cel] 같은 음의 절대 리터럴만
    // 마이너스로 쓰며, `+`는 항등 연산이다.
    if (negate && is_point_quantity(t) && operand.kind != Expr::Kind::Number) {
        fail(pos, "E_UNIT",
             "unary `-` cannot negate a computed " + type_text(t) +
                 " temperature point; write a negative point as a literal (e.g. -40[Cel]), "
                 "or subtract points to get a " + type_text(number_type(difference_unit(t.unit), true)) +
                 " difference and negate that");
    }
    if (negate && t.kind == Kind::Float32 && is_affine_unit(t.unit) && operand.kind != Expr::Kind::Number)
        fail(pos, "E_UNIT", "cannot negate a computed f32 temperature point");
    if (negate && (is_i32_quantity(t) || is_i64_quantity(t)) && is_affine_unit(t.unit))
        fail(pos, "E_UNIT", "cannot negate a computed integer temperature point");
}

Type Checker::check_assign(const Expr& e, const Scope& scope) {
    const Expr& target = e.args.front();
    const bool deref_target = target.kind == Expr::Kind::Unary && compact(target.text) == "*";
    if (deref_target) {
        const Expr& inner = target.args.front();
        const BindingType* pb = inner.kind == Expr::Kind::Name ? scope.find(inner.text) : nullptr;
        if (pb && (pb->borrowed_pattern || pb->borrowed_copy)) {
            fail(target.pos, "E_TYPE", "assignment through `*` is not supported; `*` only reads a bool, i32, i64, "
                 "f32 or f64 binding of a pattern on a borrowed value");
        }
        const Type ref_t = inner.kind == Expr::Kind::Name && shared_structure_place(inner, scope)
            ? check_name(inner, scope, true)
            : check_expr(inner, scope);
        if (ref_t.kind == Kind::RawPtr) {
            if (in_phi_map_) {
                fail(target.pos, "E_PHI",
                     "Phi.map closure must be pure and cannot write through a raw pointer [CL-72]");
            }
            if (in_contract_) {
                fail(target.pos, "E_TYPE", "a contract or assert predicate cannot write through a raw pointer");
            }
            if (unsafe_depth_ == 0) {
                fail(target.pos, "E_TYPE",
                     "raw pointer write dereference can only be used inside a #[safety(\"...\")] unsafe block");
            }
            if (!ref_t.is_mutable_ptr()) {
                fail(target.pos, "E_BORROW",
                     "cannot assign through immutable raw pointer `" + display_type(ref_t) + "`; use `*mut`");
            }
            if (!ref_t.element || ref_t.element->kind == Kind::Void) {
                fail(target.pos, "E_TYPE",
                     "cannot assign through void raw pointer `" + display_type(ref_t) +
                         "`; cast to a typed pointer first with `.cast::<T>()`");
            }
            const Type expected = resolve_type_vars(*ref_t.element);
            if (!is_raw_ptr_data_type(expected)) {
                fail(target.pos, is_copy_type(expected) ? "E_TYPE" : "E_BORROW",
                     "cannot write non-FFI/non-Copy value of type `" + type_text(expected) +
                         "` through raw pointer `" + display_type(ref_t) + "`");
            }
            record(target, expected);
            const bool exp_qty = leaf_type(expected).quantity;
            const Type raw_actual = e.text == "="
                ? check_expected(e.args[1], scope, expected)
                : check_binary(e, scope, e.text.substr(0, e.text.size() - 1), &expected);
            const Type actual = resolve_type_vars(raw_actual);
            if (!actual.text_loans.empty())
                fail(e.args[1].pos, "E_BORROW", "assign a borrowed string to an immutable let binding");
            require_signature_type(expected, actual, e.pos, "raw pointer write");
            const Type final_actual = resolve_type_vars(actual);
            const Type& leaf_act = leaf_type(final_actual);
            if ((leaf_act.kind == Kind::Number || leaf_act.is_numeric_var()) && leaf_act.quantity && !exp_qty)
                fail(e.pos, "E_UNIT", "dereference assignment would erase a dimensionless unit; declare the binding as f64[1]");
            note_drops(expected, e.pos);
            return record(e, final_actual.kind == Kind::Never ? final_actual : void_type());
        }
        if ((!ref_t.is_ref() || !ref_t.is_borrowed_value()) && !is_box(ref_t)) {
            fail(target.pos, "E_TYPE",
                 "cannot assign through `*` on non-reference type `" + display_type(ref_t) + "`");
        }
        if (ref_t.is_ref() && !ref_t.is_exclusive_borrow()) {
            fail(target.pos, "E_BORROW",
                 "cannot assign through shared reference `" + display_type(ref_t) + "`; use `&mut`");
        }
        const Expr& root = place_root(inner);
        const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
        if (is_box(ref_t) && (!binding || !(binding->is_mutable || binding->is_exclusive_borrow()))) {
            fail(target.pos, "E_BORROW",
                 "cannot assign through `*` on immutable `Box`; declare it with `var`");
        }
        if (in_contract_ && binding && predicate_outer_->find(root.text) == binding)
            fail(target.pos, "E_TYPE", "a contract or assert predicate cannot assign to an enclosing binding");
        const Type expected = resolve_type_vars(ref_t.is_ref() ? strip_borrow(ref_t) : box_payload(ref_t));
        record(target, expected);
        const bool exp_qty = leaf_type(expected).quantity;
        const Type raw_actual = e.text == "="
            ? check_expected(e.args[1], scope, expected)
            : check_binary(e, scope, e.text.substr(0, e.text.size() - 1), &expected);
        const Type actual = resolve_type_vars(raw_actual);
        if (!actual.text_loans.empty())
            fail(e.args[1].pos, "E_BORROW", "assign a borrowed string to an immutable let binding");
        require_signature_type(expected, actual, e.pos, "dereference assignment");
        const Type final_actual = resolve_type_vars(actual);
        const Type& leaf_act = leaf_type(final_actual);
        if ((leaf_act.kind == Kind::Number || leaf_act.is_numeric_var()) && leaf_act.quantity && !exp_qty)
            fail(e.pos, "E_UNIT", "dereference assignment would erase a dimensionless unit; declare the binding as f64[1]");
        note_drops(expected, e.pos);
        return record(e, final_actual.kind == Kind::Never ? final_actual : void_type());
    }
    const bool field = target.kind == Expr::Kind::Field;
    const bool indexed = target.kind == Expr::Kind::Index;
    const Expr& root = (field || indexed) ? place_root(target) : field_root(target);
    if (root.kind == Expr::Kind::Name) capture_contextual_none(root, scope);
    const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
    if (!binding && root.kind == Expr::Kind::Name && named_constant(root))
        fail(root.pos, "E_TYPE", "cannot assign to constant `" + root.text + "`");
    if (shared_structure_place(target, scope) && !((field || indexed) && binding && binding->is_exclusive_borrow()))
        fail(target.pos, "E_BORROW", "cannot change a shared structure parameter");
    if (!field && !indexed && (target.kind != Expr::Kind::Name || target.text.find("::") != std::string::npos))
        fail(target.pos, "E_TYPE", "assignment requires a named local declared with `var`");
    if (!field && !indexed && binding && binding->closure_capture)
        fail(target.pos, "E_TYPE", "reassignment of a captured binding is not supported");
    if (field && !(binding && (binding->is_exclusive_borrow() || binding->is_mutable)))
        fail(target.pos, "E_TYPE", "field assignment requires a mutable `var` binding or `&mut` receiver");
    if (indexed) {
        const Expr& seq_expr = target.args.front();
        Type seq_type;
        if (seq_expr.kind == Expr::Kind::Unary && compact(seq_expr.text) == "*") {
            const Expr& inner = seq_expr.args.front();
            const Type ref_t = inner.kind == Expr::Kind::Name && shared_structure_place(inner, scope)
                ? check_name(inner, scope, true) : check_expr(inner, scope);
            if ((!ref_t.is_ref() || !ref_t.is_borrowed_value()) && !is_box(ref_t)) {
                fail(seq_expr.pos, "E_TYPE",
                     "cannot dereference a value of type " + display_type(ref_t) + " that is not a reference");
            }
            seq_type = ref_t.is_ref() ? strip_borrow(ref_t) : box_payload(ref_t);
        } else {
            seq_type = seq_expr.kind == Expr::Kind::Name && shared_structure_place(seq_expr, scope)
                ? check_name(seq_expr, scope, true) : check_expr(seq_expr, scope);
        }
        while (is_box(seq_type.referent())) {
            const Type inner = box_payload(seq_type.referent());
            seq_type = seq_type.is_ref() && seq_type.is_borrowed_value()
                ? ref_type(inner, seq_type.is_exclusive_borrow() ? Mutability::Mutable : Mutability::Shared)
                : inner;
        }
        const Type& seq_val = seq_type.referent();
        const bool is_vec = seq_val.kind == Kind::Struct && seq_val.structure && seq_val.structure->is_vector();
        const bool is_array = seq_val.kind == Kind::Array;
        const bool is_slice = seq_val.kind == Kind::Slice;
        if (!is_vec && !is_array && !is_slice)
            fail(target.pos, "E_TYPE", "indexed assignment requires a mutable array `[T; N]`, `Vec<T>`, or `&mut [T]`");
        if (is_slice && !seq_type.is_mutable_slice())
            fail(target.pos, "E_BORROW", "cannot assign to element of shared slice `&[T]`; use `&mut [T]`");
        if (!binding || (!binding->is_mutable && !binding->is_exclusive_borrow()))
            fail(target.pos, "E_TYPE",
                 is_array ? "cannot assign to element of immutable array; declare it with `var`"
                          : "cannot assign to element of immutable Vec; declare it with `var`");
        if (in_contract_ && predicate_outer_->find(root.text) == binding)
            fail(target.pos, "E_TYPE", "a contract or assert predicate cannot assign to an enclosing binding");
        uses_owned_ = true;
    }
    const Type expected = !field && !indexed && e.text == "=" ? check_name(target, scope, false, nullptr, false) :
                                                                check_expr(target, scope);
    if (!field && !indexed && !binding)
        fail(target.pos, "E_TYPE", "assignment requires a named local declared with `var`");
    if (!field && !indexed && !binding->is_mutable)
        fail(target.pos, "E_TYPE", "cannot assign to immutable binding `" + target.text + "`; declare it with `var`");
    if (in_contract_ && predicate_outer_->find(root.text) == binding)
        fail(target.pos, "E_TYPE", "a contract or assert predicate cannot assign to an enclosing binding");
    const bool exp_qty = leaf_type(resolve_type_vars(expected)).quantity;
    const Type raw_actual = e.text == "=" ? check_expected(e.args[1], scope, expected) :
        check_binary(e, scope, e.text.substr(0, e.text.size() - 1), &expected);
    const Type resolved_expected = resolve_type_vars(expected);
    const Type actual = resolve_type_vars(raw_actual);
    if (!actual.text_loans.empty())
        fail(e.args[1].pos, "E_BORROW", "assign a borrowed string to an immutable let binding");
    const std::string label = indexed ? "indexed assignment" : "assignment to `" + target.text + "`";
    const bool act_qty = leaf_type(actual).quantity;
    require_signature_type(resolved_expected, actual, e.pos, label);
    const Type final_actual = resolve_type_vars(actual);
    const Type& leaf_act = leaf_type(final_actual);
    if ((leaf_act.kind == Kind::Number || leaf_act.is_numeric_var()) && act_qty && !exp_qty)
        fail(e.pos, "E_UNIT", label + " would erase a dimensionless unit; declare the binding as f64[1]");
    if (field || indexed) note_drops(resolved_expected, e.pos);
    return record(e, final_actual.kind == Kind::Never ? final_actual : void_type());
}

Type Checker::check_binary(const Expr& e, const Scope& scope, const std::string& op,
                           const Type* expect) {
    if (e.args.size() != 2) {
        fail(e.pos, "E_TYPE", "malformed binary expression");
    }
    const Expr& lhs = e.args[0];
    const Expr& rhs = e.args[1];
    if (is_short_circuit(op)) {
        const Type boolean = simple_type(Kind::Bool);
        const Type left = check_expr(lhs, scope);
        require_assignable(boolean, left, lhs.pos, "left operand of `" + op + "`");
        const Type right = check_expr(rhs, scope);
        require_assignable(boolean, right, rhs.pos, "right operand of `" + op + "`");
        // 발산하는 오른쪽 피연산자도 여전히 단락 평가 경로를 벗어난다.
        return record(e, left.kind == Kind::Never ? left : boolean);
    }
    const bool comparison = is_comparison(op);
    const bool bitwise = is_bitwise_op(op);
    const bool equality = op == "==" || op == "!=";
    if (!comparison && !bitwise && op != "+" && op != "-" && op != "*" && op != "/" && op != "%") {
        fail(e.pos, "E_TYPE", "unsupported operator `" + op + "`");
    }
    const Type* operand_expect =
        (!comparison && expect && !expect->is_numeric_var() && !expect->quantity &&
         (is_signed_integer(expect->kind) || is_unsigned_integer(expect->kind) ||
          expect->kind == Kind::Float32 || expect->kind == Kind::Number))
            ? expect
            : nullptr;
    const bool eq_rhs_first = equality && needs_variant_context(lhs, scope) && !needs_variant_context(rhs, scope);
    Type right;
    Type left;
    if (eq_rhs_first) {
        right = check_expr(rhs, scope);
        const Type stripped = strip_borrow(right);
        left = check_expr(lhs, scope, &stripped);
    } else {
        left = resolve_type_vars(check_expr(lhs, scope, operand_expect));
        if (bitwise && !left.is_numeric_var() && left.kind != Kind::Never && !is_protected(left) &&
            !left.quantity && !is_signed_integer(left.kind) && !is_unsigned_integer(left.kind)) {
            require_value(left, lhs.pos, "operator `" + op + "`");
            fail(e.pos, "E_TYPE",
                 "bitwise operator `" + op +
                     "` needs two matching integer operands (i8, i16, i32, i64, u8, u16, u32, u64, or usize), got " +
                     display_type(left));
        }
        const Type* rhs_expect = operand_expect;
        Type expected_carrier;
        if (equality && (is_option(left) || is_checked_result(left))) {
            expected_carrier = strip_borrow(left);
            rhs_expect = &expected_carrier;
        } else if (!left.is_numeric_var() && !left.quantity && left.kind == Kind::Int64) {
            rhs_expect = &left;
        }
        right = check_expr(rhs, scope, rhs_expect);
    }
    left = resolve_type_vars(left);
    right = resolve_type_vars(right);

    require_value(left, e.args[0].pos, "operator `" + op + "`");
    require_value(right, e.args[1].pos, "operator `" + op + "`");
    if (is_protected(left) || is_protected(right)) {
        const Type& p = is_protected(left) ? left : right;
        fail(e.pos, "E_PHI",
             "operator `" + op + "` cannot be applied to protected " + display_type(p) +
                 "; patient data must stay opaque, remove it from the computation");
    }
    if (left.kind == Kind::Never || right.kind == Kind::Never) return record(e, simple_type(Kind::Never));

    if (comparison) {
        if (left.kind == Kind::Slice || right.kind == Kind::Slice) {
            fail(e.pos, "E_TYPE", "comparison `" + op + "` is not defined for " + display_type(left));
        }
        if (equality &&
            ((is_option(left) && is_option(right)) ||
             (is_checked_result(left) && is_checked_result(right)) ||
             (is_unit_enum(left) && is_unit_enum(right)))) {
            // 동등성은 값을 관찰한다. 바깥 대여 방식과 페이로드의 타입은 별개다.
            left = strip_borrow(std::move(left));
            right = strip_borrow(std::move(right));
        }
        require_assignable(left, right, e.pos, "comparison `" + op + "`");
        left = resolve_type_vars(left);
        if (!left.is_numeric_var() && !ordered_scalar(left.kind) && !(equality && equatable(left))) {
            fail(e.pos, "E_TYPE", "comparison `" + op + "` is not defined for " + display_type(left));
        }
        return record(e, simple_type(Kind::Bool));
    }

    if (bitwise) {
        if (left.quantity || right.quantity) {
            fail(e.pos, "E_UNIT", "bitwise operator `" + op + "` requires bare integer operands without units");
        }
        if (left.is_numeric_var() && infer_ctx_->vars[find_var(left.infer_var)].float_var) {
            return validate_binary_types(e, op, materialize_default(left, lhs.pos),
                                         materialize_default(right, rhs.pos), e.pos, true);
        }
        if (right.is_numeric_var() && infer_ctx_->vars[find_var(right.infer_var)].float_var) {
            return validate_binary_types(e, op, materialize_default(left, lhs.pos),
                                         materialize_default(right, rhs.pos), e.pos, true);
        }
        if (left.is_numeric_var()) set_var_int_only(left.infer_var, lhs.pos);
        if (right.is_numeric_var()) set_var_int_only(right.infer_var, rhs.pos);
        if (!try_unify(left, right, e.pos)) {
            return validate_binary_types(e, op, materialize_default(left, lhs.pos),
                                         materialize_default(right, rhs.pos), e.pos, true);
        }
        const Type res = resolve_type_vars(left);
        if (res.is_numeric_var()) {
            infer_ctx_->deferred_binaries.push_back({&e, res, res, res, op, e.pos});
            return e.kind == Expr::Kind::Binary ? record(e, res) : res;
        }
        return validate_binary_types(e, op, res, res, e.pos, e.kind == Expr::Kind::Binary);
    }

    if (op == "%") {
        if (left.quantity || right.quantity ||
            (left.is_numeric_var() && infer_ctx_->vars[find_var(left.infer_var)].float_var) ||
            (right.is_numeric_var() && infer_ctx_->vars[find_var(right.infer_var)].float_var)) {
            if (left.quantity || right.quantity) {
                (void)try_unify(left, right, e.pos);
                left = resolve_type_vars(left);
                right = resolve_type_vars(right);
            }
            return validate_binary_types(e, op, materialize_default(left, lhs.pos),
                                         materialize_default(right, rhs.pos), e.pos, e.kind == Expr::Kind::Binary);
        }
        if (left.is_numeric_var()) set_var_int_only(left.infer_var, lhs.pos);
        if (right.is_numeric_var()) set_var_int_only(right.infer_var, rhs.pos);
        if (!try_unify(left, right, e.pos)) {
            return validate_binary_types(e, op, materialize_default(left, lhs.pos),
                                         materialize_default(right, rhs.pos), e.pos, e.kind == Expr::Kind::Binary);
        }
        const Type res = resolve_type_vars(left);
        if (res.is_numeric_var()) {
            infer_ctx_->deferred_binaries.push_back({&e, res, res, res, op, e.pos});
            return e.kind == Expr::Kind::Binary ? record(e, res) : res;
        }
        return validate_binary_types(e, op, res, res, e.pos, e.kind == Expr::Kind::Binary);
    }

    if (left.kind == Kind::Affine || left.kind == Kind::Point || right.kind == Kind::Point) {
        const Type lc = left.is_numeric_var() ? materialize_default(left, lhs.pos) : left;
        const Type rc = right.is_numeric_var() ? materialize_default(right, rhs.pos) : right;
        return validate_binary_types(e, op, lc, rc, e.pos, e.kind == Expr::Kind::Binary);
    }

    const auto is_affine_var = [](const Type& t) {
        return t.is_numeric_var() && t.quantity && is_affine_unit(t.unit);
    };
    if ((op == "+" || op == "-") &&
        (is_point_quantity(left) || is_point_quantity(right) || is_affine_var(left) || is_affine_var(right))) {
        const auto concrete_float_for_point = [&](const Type& side) -> Type {
            if (!side.is_numeric_var()) return side;
            const std::uint32_t root = find_var(side.infer_var);
            if (root != 0 && infer_ctx_->vars[root].int_only) {
                return materialize_default(side, e.pos);
            }
            Type num = number_type(side.unit, side.quantity);
            if (!try_unify(num, side, e.pos)) return materialize_default(side, e.pos);
            return resolve_type_vars(side);
        };
        const Type lp = concrete_float_for_point(left);
        const Type rp = concrete_float_for_point(right);
        return validate_binary_types(e, op, lp, rp, e.pos, e.kind == Expr::Kind::Binary);
    }

    if ((op == "*" || op == "/") && (left.quantity || right.quantity)) {
        const auto non_float_operand = [](const Type& t) {
            return !t.is_numeric_var() && t.kind != Kind::Number && t.kind != Kind::Float32;
        };
        if (non_float_operand(left) || non_float_operand(right) ||
            (left.is_numeric_var() && infer_ctx_->vars[find_var(left.infer_var)].int_only) ||
            (right.is_numeric_var() && infer_ctx_->vars[find_var(right.infer_var)].int_only)) {
            return validate_binary_types(e, op, materialize_default(left, lhs.pos),
                                         materialize_default(right, rhs.pos), e.pos, e.kind == Expr::Kind::Binary);
        }
        if ((left.kind == Kind::Float32 && right.kind == Kind::Number) ||
            (left.kind == Kind::Number && right.kind == Kind::Float32)) {
            fail(e.pos, "E_TYPE", "f32 arithmetic requires two f32 operands");
        }
        if (left.is_numeric_var()) set_var_float_only(left.infer_var);
        if (right.is_numeric_var()) set_var_float_only(right.infer_var);
        const Unit combined = combine_units(left.unit, right.unit, op == "/", e.pos);
        if (left.kind == Kind::Float32 || right.kind == Kind::Float32) {
            if ((left.quantity && is_affine_unit(left.unit)) || (right.quantity && is_affine_unit(right.unit))) {
                fail(e.pos, "E_UNIT", "arithmetic on f32 temperature points is not supported");
            }
            if (left.is_numeric_var()) propagate_float_width(left, Kind::Float32, e.pos);
            if (right.is_numeric_var()) propagate_float_width(right, Kind::Float32, e.pos);
            Type out = number_type(combined, true);
            out.kind = Kind::Float32;
            return e.kind == Expr::Kind::Binary ? record(e, std::move(out)) : out;
        }
        if (left.kind == Kind::Number || right.kind == Kind::Number) {
            if (left.is_numeric_var()) propagate_float_width(left, Kind::Number, e.pos);
            if (right.is_numeric_var()) propagate_float_width(right, Kind::Number, e.pos);
            Type out = number_type(combined, true);
            return e.kind == Expr::Kind::Binary ? record(e, std::move(out)) : out;
        }
        if ((left.quantity && is_affine_unit(left.unit)) || (right.quantity && is_affine_unit(right.unit))) {
            return validate_binary_types(e, op, materialize_default(left, lhs.pos),
                                         materialize_default(right, rhs.pos), e.pos, e.kind == Expr::Kind::Binary);
        }
        Type out = fresh_float_var(combined, true, e.pos);
        if (infer_ctx_) infer_ctx_->float_width_links.push_back(FloatWidthLink{left, right, out, e.pos});
        return e.kind == Expr::Kind::Binary ? record(e, std::move(out)) : out;
    }

    if (left.is_numeric_var() || right.is_numeric_var()) {
        bool unit_mismatch = false;
        if (!try_unify(left, right, e.pos, &unit_mismatch)) {
            const auto fallback_side = [&](const Type& side, const Type& peer, Position spos) -> Type {
                if (!side.is_numeric_var()) return side;
                if (unit_mismatch && !peer.is_numeric_var() &&
                    infer_ctx_ && allows_infer_kind(infer_ctx_->vars[find_var(side.infer_var)], peer.kind) &&
                    (peer.kind == Kind::Int32 || peer.kind == Kind::Int64 ||
                     peer.kind == Kind::Float32 || peer.kind == Kind::Number)) {
                    Type out = side;
                    out.kind = peer.kind;
                    out.infer_var = 0;
                    return out;
                }
                return materialize_default(side, spos);
            };
            return validate_binary_types(e, op, fallback_side(left, right, lhs.pos),
                                         fallback_side(right, left, rhs.pos), e.pos, e.kind == Expr::Kind::Binary);
        }
        Type res = resolve_type_vars(left);
        if (res.kind == Kind::Number || res.is_numeric_var()) {
            res.quantity = res.quantity || left.quantity || right.quantity;
        }
        if (res.is_numeric_var()) {
            infer_ctx_->deferred_binaries.push_back({&e, res, res, res, op, e.pos});
            return e.kind == Expr::Kind::Binary ? record(e, std::move(res)) : res;
        }
        return validate_binary_types(e, op, res, res, e.pos, e.kind == Expr::Kind::Binary);
    }

    return validate_binary_types(e, op, left, right, e.pos, e.kind == Expr::Kind::Binary);
}

Type Checker::validate_binary_types(const Expr& e, const std::string& op, Type left, Type right,
                                    Position pos, bool record_result) {
    const auto finish = [&](Type t) -> Type {
        return record_result ? record(e, std::move(t)) : t;
    };
    const bool comparison = is_comparison(op);
    const bool bitwise = is_bitwise_op(op);
    const bool equality = op == "==" || op == "!=";
    if (!comparison && !bitwise && op != "+" && op != "-" && op != "*" && op != "/" && op != "%") {
        fail(pos, "E_TYPE", "unsupported operator `" + op + "`");
    }
    require_value(left, e.args[0].pos, "operator `" + op + "`");
    require_value(right, e.args[1].pos, "operator `" + op + "`");
    if (is_protected(left) || is_protected(right)) {
        const Type& p = is_protected(left) ? left : right;
        fail(pos, "E_PHI",
             "operator `" + op + "` cannot be applied to protected " + type_text(p) +
                 "; patient data must stay opaque, remove it from the computation");
    }
    if (left.kind == Kind::Never || right.kind == Kind::Never) return finish(simple_type(Kind::Never));

    if (comparison) {
        if (left.kind == Kind::Slice || right.kind == Kind::Slice) {
            fail(pos, "E_TYPE", "comparison `" + op + "` is not defined for " + type_text(left));
        }
        if (equality &&
            ((is_option(left) && is_option(right)) ||
             (is_checked_result(left) && is_checked_result(right)) ||
             (is_unit_enum(left) && is_unit_enum(right)))) {
            left = strip_borrow(std::move(left));
            right = strip_borrow(std::move(right));
        }
        require_assignable(left, right, pos, "comparison `" + op + "`");
        if (!ordered_scalar(left.kind) && !(equality && equatable(left))) {
            fail(pos, "E_TYPE", "comparison `" + op + "` is not defined for " + type_text(left));
        }
        return finish(simple_type(Kind::Bool));
    }

    if (bitwise) {
        if (left.quantity || right.quantity) {
            fail(pos, "E_UNIT", "bitwise operator `" + op + "` requires bare integer operands without units");
        }
        const bool valid_type = (is_signed_integer(left.kind) || is_unsigned_integer(left.kind)) &&
                                left.kind == right.kind;
        if (!valid_type) {
            fail(pos, "E_TYPE",
                 "bitwise operator `" + op +
                     "` needs two matching integer operands (i8, i16, i32, i64, u8, u16, u32, u64, or usize), got " +
                     type_text(left) + " and " + type_text(right));
        }
        return finish(left);
    }

    // 설계는 실수와 단위 수량의 나머지를 정하지 않았다. 단위 없는 정수(i8/i16/i32/i64/u32/u64/usize)만 받는다.
    // 정수 수량은 아래 경로에서 E_UNIT으로 거부한다.
    if (op == "%" && !((left.kind == Kind::Int8 && right.kind == Kind::Int8) ||
                       (left.kind == Kind::Int16 && right.kind == Kind::Int16) ||
                       (left.kind == Kind::Int32 && right.kind == Kind::Int32) ||
                       (left.kind == Kind::Int64 && right.kind == Kind::Int64) ||
                       (left.kind == Kind::UInt32 && right.kind == Kind::UInt32) ||
                       (left.kind == Kind::UInt64 && right.kind == Kind::UInt64) ||
                       (left.kind == Kind::USize && right.kind == Kind::USize)))
        fail(pos, "E_TYPE",
             "operator `%` needs two matching i8, i16, i32, i64, u32, u64, or usize operands, got " +
                 type_text(left) + " and " + type_text(right) +
                 "; the remainder is defined only for i8, i16, i32, i64, u32, u64, and usize");
    if (left.kind == Kind::Float32 || right.kind == Kind::Float32) {
        if (left.kind != right.kind)
            fail(pos, "E_TYPE", "f32 arithmetic requires two f32 operands");
        if ((left.quantity && is_affine_unit(left.unit)) || (right.quantity && is_affine_unit(right.unit)))
            fail(pos, "E_UNIT", "arithmetic on f32 temperature points is not supported");
        if (op == "+" || op == "-") {
            require_assignable(left, right, pos, "operator `" + op + "`");
            return finish(left);
        }
        Type result = number_type(combine_units(left.unit, right.unit, op == "/", pos), left.quantity || right.quantity);
        result.kind = Kind::Float32;
        return finish(result);
    }
    if (left.kind == Kind::Int64 || right.kind == Kind::Int64) {
        if (left.kind != right.kind) {
            fail(pos, "E_TYPE",
                 "operator `" + op + "` needs two i64 operands for 64-bit integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            if (op != "+" && op != "-")
                fail(pos, "E_UNIT", "integer quantities support addition and subtraction, not `" + op + "`");
            require_assignable(left, right, pos, "operator `" + op + "`");
            if (is_affine_unit(left.unit))
                fail(pos, "E_UNIT", "arithmetic on integer temperature points is not supported");
        }
        return finish(left);
    }
    if (left.kind == Kind::UInt32 || right.kind == Kind::UInt32) {
        if (left.kind != right.kind) {
            fail(pos, "E_TYPE",
                 "operator `" + op + "` needs two u32 operands for unsigned 32-bit integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            fail(pos, "E_UNIT", "u32 quantities are not supported in arithmetic");
        }
        return finish(left);
    }
    if (left.kind == Kind::Int8 || right.kind == Kind::Int8) {
        if (left.kind != right.kind) {
            fail(pos, "E_TYPE",
                 "operator `" + op + "` needs two i8 operands for 8-bit signed arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        return finish(left);
    }
    if (left.kind == Kind::Int16 || right.kind == Kind::Int16) {
        if (left.kind != right.kind) {
            fail(pos, "E_TYPE",
                 "operator `" + op + "` needs two i16 operands for 16-bit signed arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        return finish(left);
    }
    if (left.kind == Kind::UInt64 || right.kind == Kind::UInt64) {
        if (left.kind != right.kind) {
            fail(pos, "E_TYPE",
                 "operator `" + op + "` needs two u64 operands for unsigned 64-bit integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            fail(pos, "E_UNIT", "u64 quantities are not supported in arithmetic");
        }
        return finish(left);
    }
    if (left.kind == Kind::USize || right.kind == Kind::USize) {
        if (left.kind != right.kind) {
            fail(pos, "E_TYPE",
                 "operator `" + op + "` needs two usize operands for pointer-sized unsigned arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        return finish(left);
    }
    if (is_unsigned_integer(left.kind) || is_unsigned_integer(right.kind))
        fail(pos, "E_TYPE", "u8/u16 arithmetic requires explicit widening, e.g. with `as i32`");

    if (left.kind == Kind::Int32 || right.kind == Kind::Int32) {
        if (left.kind != right.kind) {
            fail(pos, "E_TYPE",
                 "operator `" + op + "` needs two i32 operands for integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            if (op != "+" && op != "-")
                fail(pos, "E_UNIT", "integer quantities support addition and subtraction, not `" + op + "`");
            require_assignable(left, right, pos, "operator `" + op + "`");
            if (is_affine_unit(left.unit))
                fail(pos, "E_UNIT", "arithmetic on integer temperature points is not supported");
        }
        return finish(left);
    }

    if (left.kind == Kind::Affine) {
        if (op == "*" && right.kind == Kind::Point) {
            if (right.frame.marker)
                fail(pos, "E_SPACE", type_text(left) + " cannot transform " + type_text(right));
            if (right.frame != left.frame) {
                const std::string already = right.frame == left.target ?
                    "the point is already in " + frame_name(left.target) + ", so drop the transform, or " :
                    std::string{};
                fail(pos, "E_SPACE",
                     type_text(left) + " transforms points in " + frame_name(left.frame) +
                         " but the point is " + type_text(right) + "; " + already + "use `Affine::<" +
                         frame_name(right.frame) + "," + frame_name(left.frame) +
                         ">::flip_xy()` to convert it into " + frame_name(left.frame));
            }
            return finish(point_type(left.target));
        }
        fail(pos, "E_TYPE",
             "an affine transform can only be applied as `transform * point`, not `" +
                 type_text(left) + " " + op + " " + type_text(right) + "`");
    }

    if (left.kind == Kind::Point || right.kind == Kind::Point) {
        if (left.kind == Kind::Point && right.kind == Kind::Point && left.frame != right.frame) {
            fail(pos, "E_SPACE",
                 "operator `" + op + "` mixes " + type_text(left) + " and " + type_text(right) +
                     "; points from different frames must be transformed explicitly" +
                     (left.frame.marker || right.frame.marker ? std::string{} : ", e.g. with Affine::<From,To>::flip_xy()"));
        }
        fail(pos, "E_TYPE",
             "operator `" + op + "` is not defined for " + type_text(left) + " and " +
                 type_text(right) + "; use `.distance()` or an Affine transform");
    }

    if (left.kind != Kind::Number || right.kind != Kind::Number) {
        fail(pos, "E_TYPE",
             "operator `" + op + "` requires f64 operands but got " + type_text(left) + " and " +
                 type_text(right) + (left.is_text() || right.is_text()
                                         ? "; build text with an f-string instead"
                                         : ""));
    }

    if ((op == "+" || op == "-") && (is_point_quantity(left) || is_point_quantity(right))) {
        return finish(check_point_arithmetic(e, op, left, right));
    }

    // 단위가 완전히 상쇄되더라도 어느 한 피연산자가 양이면 결과는 양이다
    // (mg/mg는 단순한 f64가 아니라 f64[1]이다).
    const bool quantity = left.quantity || right.quantity;
    if (op == "+" || op == "-") {
        if (!(left.unit == right.unit)) {
            const std::string verb = op == "+" ? "add" : "subtract";
            const std::string advice = left.quantity ? unit_advice(left, right, pos)
                                                     : unit_advice(right, left, pos);
            fail(pos, "E_UNIT",
                 "cannot " + verb + " " + type_text(left) + " and " + type_text(right) + "; " +
                     advice);
        }
        return finish(number_type(left.unit, quantity));
    }
    return finish(number_type(combine_units(left.unit, right.unit, op == "/", pos),
                                 quantity));
}

Type Checker::check_point_arithmetic(const Expr& e, const std::string& op, const Type& left,
                                       const Type& right) {
    const Type& point = is_point_quantity(left) ? left : right;
    const Type interval = number_type(difference_unit(point.unit), true);
    const std::string pair = type_text(left) + " and " + type_text(right);
    const bool left_point = is_point_quantity(left);
    const bool right_point = is_point_quantity(right);
    if (left_point && right_point) {
        if (!(left.unit == right.unit)) {
            fail(e.pos, "E_UNIT",
                 "cannot " + std::string(op == "+" ? "add " : "subtract ") + pair +
                     ": the temperature points are on different scales and Salus never converts "
                     "implicitly; convert one explicitly with `as " + type_text(left) + "`");
        }
        if (op == "+") {
            fail(e.pos, "E_UNIT",
                 "cannot add two " + type_text(left) +
                     " temperature points; subtract them to get a " + type_text(interval) +
                     " difference, or add a " + type_text(interval) + " difference to one point");
        }
        return interval; // P - P
    }
    if (right_point && op == "-") {
        fail(e.pos, "E_UNIT",
             "cannot subtract temperature point " + type_text(right) + " from " + type_text(left) +
                 "; only `point - point` and `point - " + type_text(interval) + "` are defined");
    }
    const Type& other = left_point ? right : left;
    if (!(other.unit == interval.unit) || !other.quantity) {
        std::string advice;
        if (!other.quantity) {
            advice = "a bare f64 carries no unit; write the difference with its unit, e.g. 1.0[" +
                     unit_text(interval.unit) + "]";
        } else {
            try {
                static_cast<void>(unit_conversion(other.unit, interval.unit, e.pos));
                advice = "a " + type_text(point) + " point only moves by its native " + type_text(interval) +
                         " difference; convert the difference explicitly with `as " + type_text(interval) +
                         "`";
            } catch (const Diagnostic& d) {
                advice = d.message;
            }
        }
        fail(e.pos, "E_UNIT",
             std::string("cannot ") + (op == "+" ? "add " : "subtract ") + pair + "; " + advice);
    }
    return point; // P + D, D + P, P - D
}

Type Checker::check_array(const Expr& e, const Scope& scope, const Type* expect) {
    const Type* want = expect && expect->kind == Kind::Array ? expect->element.get() : nullptr;
    if (e.args.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
        fail(e.pos, "E_TYPE", "array literal has too many elements");
    }
    // 반복은 논리적 길이와 관계없이 초기화식이 하나다.
    const auto length = e.kind == Expr::Kind::Repeat ? parse_i32_literal(e.text, false, e.pos)
                                                    : static_cast<std::int32_t>(e.args.size());
    if (e.args.empty()) {
        if (want == nullptr) {
            fail(e.pos, "E_TYPE",
                 "cannot infer the element type of the empty array `[]`; give it a type, e.g. "
                 "`let values: [f64;0] = [];`");
        }
        return record(e, array_type(*want, 0, e.pos));
    }
    Type element = want ? resolve_type_vars(*want) : simple_type(Kind::Never);
    bool exits = false;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        const Expr& arg = e.args[i];
        const Type* peer = (element.kind == Kind::Never || element.is_numeric_var()) ? nullptr : &element;
        const Type t = resolve_type_vars(check_element(arg, scope, peer));
        if (t.is_borrowed_value())
            fail(arg.pos, "E_BORROW", "an array cannot store a structure reference");
        if (t.kind == Kind::Never) {
            exits = true;
            continue;
        }
        if (element.kind == Kind::Never) {
            element = t;
        } else {
            if (!want && is_protected(element) != is_protected(t)) {
                fail(arg.pos, "E_PHI", "all elements of an array must keep patient data protected");
            }
            require_assignable(element, t, arg.pos, "array element");
            element = resolve_type_vars(join_types(resolve_type_vars(element), resolve_type_vars(t)));
        }
    }
    if (exits) return record(e, simple_type(Kind::Never));
    if (e.kind == Expr::Kind::Repeat && length > 1 && is_owned(element)) {
        fail(e.pos, "E_MOVE", "array repetition would copy move-only " + display_type(element));
    }
    return record(e, array_type(std::move(element), length, e.pos));
}

Type Checker::check_index(const Expr& e, const Scope& scope) {
    if (e.args.size() != 2) {
        fail(e.pos, "E_TYPE", "malformed index expression");
    }
    if (e.args[1].kind == Expr::Kind::Range) {
        fail(e.pos, "E_TYPE", "a slice range requires a borrow; write `&a[...]` or `&mut a[...]`");
    }
    // 한쪽이 일찍 반환되더라도 두 피연산자를 모두 검사한다. 공유 매개변수로 받은 Vec도 첨자로 읽을 수 있다.
    const Expr& target = e.args[0];
    Type receiver;
    if (target.kind == Expr::Kind::Unary && compact(target.text) == "*") {
        const Expr& inner = target.args.front();
        const Type ref_t = inner.kind == Expr::Kind::Name && shared_structure_place(inner, scope)
            ? check_name(inner, scope, true) : check_expr(inner, scope);
        if (ref_t.kind == Kind::Never) return record(e, ref_t);
        if ((!ref_t.is_ref() || !ref_t.is_borrowed_value()) && !is_box(ref_t)) {
            fail(target.pos, "E_TYPE",
                 "cannot dereference a value of type " + display_type(ref_t) + " that is not a reference");
        }
        receiver = record(target, ref_t.is_ref() ? strip_borrow(ref_t) : box_payload(ref_t));
    } else {
        receiver = target.kind == Expr::Kind::Name && shared_structure_place(target, scope)
            ? check_name(target, scope, true) : check_expr(target, scope);
    }
    std::size_t box_deref_depth = 0;
    while (is_box(receiver.referent())) {
        const Type inner = box_payload(receiver.referent());
        receiver = receiver.is_ref() && receiver.is_borrowed_value()
            ? ref_type(inner, receiver.is_exclusive_borrow() ? Mutability::Mutable : Mutability::Shared)
            : inner;
        ++box_deref_depth;
    }
    const Type index = check_expected(e.args[1], scope, simple_type(Kind::Int32));
    require_value(receiver, e.args[0].pos, "indexing");
    const Type& recv_val = receiver.referent();
    const bool vector = recv_val.kind == Kind::Struct && recv_val.structure->is_vector();
    const bool slice = recv_val.kind == Kind::Slice;
    if (receiver.kind != Kind::Never && recv_val.kind != Kind::Array && !vector && !slice) {
        if (is_protected(receiver)) {
            fail(e.pos, "E_PHI",
                 "protected " + display_type(receiver) +
                     " cannot be indexed; patient data cannot be extracted or inspected");
        }
        fail(e.pos, "E_TYPE",
             "cannot index " + display_type(receiver) + "; only arrays `[T;N]`, `Vec<T>`, and slices can be indexed");
    }
    require_assignable(simple_type(Kind::Int32), index, e.args[1].pos,
                       vector ? "Vec index" : (slice ? "slice index" : "array index"));
    if (receiver.kind == Kind::Never || index.kind == Kind::Never) {
        return record(e, simple_type(Kind::Never));
    }
    // 배열과 같이 원소를 빌려 읽는다. 복사 가능한 원소만 값으로 꺼낼 수 있고, 이동 전용 원소의 이동은 이동 검사가 거부한다.
    ExprInfo info;
    info.box_deref_depth = box_deref_depth;
    info.type = vector ? *recv_val.structure->vector_element() : *recv_val.element;
    return record(e, std::move(info));
}

Type Checker::check_cast(const Expr& e, const Scope& scope) {
    if (e.args.size() != 1 || !e.cast_type) {
        fail(e.pos, "E_TYPE", "malformed cast expression");
    }
    const Type target = resolve_type(*e.cast_type, e.pos);
    const Expr& operand = e.args.front();
    std::optional<double> special;
    if (target.kind == Kind::Number && target.quantity) special = explicit_f64_nonfinite(operand);
    if ((checking_constant_value_ || (current_function_ && current_function_->is_constexpr)) &&
        ((e.cast_type->kind == TypeExpr::Kind::Named && is_bound_type_parameter(e.cast_type->base)) ||
         !is_constexpr_cast_target(target, operand)))
        fail(e.pos, "E_TYPE", "constexpr evaluation supports only integer unit casts and supported floating-point casts");

    struct CastExpectGuard {
        const Type*& slot;
        const Type* previous;
        CastExpectGuard(const Type*& s, const Type* next) : slot(s), previous(std::exchange(s, next)) {}
        ~CastExpectGuard() { slot = previous; }
    };
    Type source;
    if (is_i64_quantity(target) && integer_quantity_literal(operand)) {
        source = *check_i64_literal(operand, target, false);
    } else {
        const CastExpectGuard cast_guard(cast_expect_, &target);
        source = check_expected(operand, scope, target);
    }
    source = resolve_type_vars(source);
    if (target.kind == Kind::Void) {
        fail(e.pos, "E_TYPE", "cannot cast to void");
    }
    require_value(source, e.args[0].pos, "a cast");
    if (source.kind == Kind::Never) return record(e, source);

    if (contains_infer_var_impl(source)) {
        std::unordered_set<const StructInfo*> seen;
        auto has_local_bound_var = [&](auto& self, const Type& t) -> bool {
            const Type r = resolve_type_vars(t);
            if (r.is_numeric_var()) {
                const std::uint32_t root = find_var(r.infer_var);
                return root != 0 && infer_ctx_->vars[root].bound_to_local;
            }
            if (r.element && self(self, *r.element)) return true;
            if ((r.kind == Kind::Struct || r.kind == Kind::Closure || r.kind == Kind::RangeValue) && r.structure) {
                if (!seen.insert(r.structure).second) return false;
                for (const Type& f : r.structure->fields) if (self(self, f)) return true;
                if (const Type* vec_elem = r.structure->vector_element(); vec_elem && self(self, *vec_elem)) return true;
                if (const Type* sync = r.structure->sync_payload(); sync && self(self, *sync)) return true;
                if (r.structure->type_argument) {
                    for (const Type& a : r.structure->all_type_arguments()) if (self(self, a)) return true;
                }
            }
            return false;
        };
        if (has_local_bound_var(has_local_bound_var, source)) {
            if (infer_ctx_) {
                infer_ctx_->deferred_casts.push_back(DeferredCast{&e, &operand, source, target, special});
            }
            ExprInfo info;
            info.type = target;
            info.number = 1.0;
            return record(e, std::move(info));
        }
        if (!try_unify(target, source, e.pos) && source.is_numeric_var()) {
            const std::uint32_t root = find_var(source.infer_var);
            const InferVar& v = infer_ctx_->vars[root];
            if (target.kind == Kind::Float32 && !v.int_only) {
                Type f32 = number_type(v.unit, v.quantity);
                f32.kind = Kind::Float32;
                (void)try_unify(f32, source, e.pos);
            } else if (is_i64_quantity(target) && !v.float_var) {
                Type i64_ty = simple_type(Kind::Int64);
                i64_ty.unit = v.unit;
                i64_ty.quantity = v.quantity;
                (void)try_unify(i64_ty, source, e.pos);
            } else if (is_i32_quantity(target) && !v.float_var) {
                Type i32_ty = simple_type(Kind::Int32);
                i32_ty.unit = v.unit;
                i32_ty.quantity = v.quantity;
                (void)try_unify(i32_ty, source, e.pos);
            }
        }
        source = materialize_default(source, operand.pos);
    }
    validate_cast_types(e, operand, source, target, special, true);
    return analysis_.exprs.at(&e).type;
}

void Checker::validate_cast_types(const Expr& e, const Expr& operand, const Type& source, const Type& target,
                                  std::optional<double> special, bool record_result) {
    ExprInfo info;
    info.type = target;
    info.number = 1.0;
    const auto finish = [&]() {
        if (record_result) {
            record(e, std::move(info));
        } else {
            info.type.type_id = analysis_.types.intern_type(info.type);
            analysis_.exprs[&e] = std::move(info);
        }
    };

    if (is_protected(source)) {
        if (same_type(source, target)) {
            finish();
            return;
        }
        if (!is_protected(target)) {
            fail(e.pos, "E_PHI",
                 "casting protected " + type_text(source) + " to " + type_text(target) +
                     " would expose patient data; keep it protected");
        }
        fail(e.pos, "E_TYPE",
             "cannot cast " + type_text(source) + " to " + type_text(target));
    }
    if (is_protected(target)) {
        fail(e.pos, "E_TYPE",
             "a cast cannot create protected data from " + type_text(source) +
                 "; construct it with `Phi::new(...)`");
    }
    if (source.kind == Kind::RawPtr || target.kind == Kind::RawPtr) {
        if (source.kind == Kind::RawPtr && target.kind == Kind::RawPtr &&
            source.element && target.element && same_type(*source.element, *target.element) &&
            (source.is_mutable_ptr() == target.is_mutable_ptr() || (source.is_mutable_ptr() && !target.is_mutable_ptr()))) {
            finish();
            return;
        }
        fail(e.pos, "E_TYPE",
             "cannot cast " + type_text(source) + " to " + type_text(target));
    }
    if (source.kind == Kind::RangeValue || target.kind == Kind::RangeValue) {
        require_assignable(target, source, e.pos, "range type cast");
        finish();
        return;
    }
    if (source.kind == Kind::Float32 || target.kind == Kind::Float32) {
        // binary32의 유효 자릿수 24비트에는 i8, i16, u8, u16의 모든 값이 들어간다.
        if (target.kind == Kind::Float32 && !target.quantity &&
            (source.kind == Kind::Int8 || source.kind == Kind::Int16 ||
             source.kind == Kind::UInt8 || source.kind == Kind::UInt16)) {
            finish();
            return;
        }
        if (source.kind == Kind::Float32 && (target.kind == Kind::Float32 || target.kind == Kind::Number)) {
            if (source.unit == target.unit && source.quantity == target.quantity) {
                finish();
                return;
            }
            if (target.kind == Kind::Float32 && !source.quantity) {
                finish();
                return;
            }
            fail(e.pos, "E_UNIT", "an f32 cast cannot remove or change a unit");
        }
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }
    if (is_i64_quantity(source) || is_i64_quantity(target)) {
        if (!target.quantity)
            fail(e.pos, "E_UNIT", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 "; an integer quantity cannot drop its unit");
        if (target.kind != Kind::Int64)
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 " without losing values");
        if (source.kind != Kind::Int64)
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 "; making an i64 quantity requires an i64 value or a unit-tagged integer literal");
        if (source.quantity) info.i64_scale = i64_unit_scale(source.unit, target.unit, e.pos);
        if (const auto literal = analysis_.exprs.at(&operand).i64_literal) {
            try { info.i64_literal = eval_i64_scale(*literal, info.i64_scale, e.pos); }
            catch (const Diagnostic& error) { fail(error.pos, "E_TYPE", error.message + " in constant expression"); }
        }
        finish();
        return;
    }
    if (is_i32_quantity(source) || is_i32_quantity(target)) {
        if (is_i32_quantity(source) && target.kind == Kind::Number && target.quantity && source.unit == target.unit) {
            finish();
            return; // i32의 모든 값이 같은 단위의 f64에 정확히 들어간다.
        }
        if (!is_i32_quantity(target))
            fail(e.pos, "E_UNIT", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 "; an integer quantity cannot drop or change its unit this way");
        if (source.kind != Kind::Int32)
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
                 "; making an integer quantity requires an i32 value");
        if (source.quantity) info.i32_scale = i32_unit_scale(source.unit, target.unit, e.pos);
        if (i32_constant_tree(e.args.front())) {
            const auto input = fold_constant(e.args.front()).i32_literal;
            try { info.i32_literal = eval_i32_scale(*input, info.i32_scale, e.pos); }
            catch (const Diagnostic& error) { fail(error.pos, "E_TYPE", error.message + " in constant expression"); }
        }
        finish();
        return;
    }
    if (source.kind == Kind::JobPriority || target.kind == Kind::JobPriority) {
        require_assignable(target, source, e.pos, "job priority cast");
        finish();
        return;
    }
    if (source.kind == Kind::RoundingMode || target.kind == Kind::RoundingMode) {
        require_assignable(target, source, e.pos, "rounding mode cast");
        finish();
        return;
    }
    if ((source.kind == Kind::Atomic) != (target.kind == Kind::Atomic)) {
        fail(e.pos, "E_TYPE",
             "cannot cast " + type_text(source) + " to " + type_text(target) +
                 "; AtomicI32 is opaque, use `AtomicI32::new(value)` and `.load()`");
    }

    if (is_terminology_code(source.kind) || is_terminology_code(target.kind)) {
        require_assignable(target, source, e.pos, "code cast");
        finish();
        return;
    }
    if (source.kind == Kind::Cell || target.kind == Kind::Cell) {
        require_assignable(target, source, e.pos, "Cell cast");
        finish();
        return;
    }
    if (source.kind == Kind::Slice || target.kind == Kind::Slice) {
        fail(e.pos, "E_TYPE", "cannot cast slice type `" + type_text(source) + "`");
    }
    if (source.kind == Kind::Range || target.kind == Kind::Range ||
        source.kind == Kind::Array || target.kind == Kind::Array ||
        source.referent().kind == Kind::Struct || target.referent().kind == Kind::Struct) {
        require_assignable(target, source, e.pos, "aggregate cast");
        info.type = join_types(target, source);
        finish();
        return;
    }

    if (source.kind == Kind::Int64 || target.kind == Kind::Int64) {
        if (target.kind == Kind::Int64 && widens_to_i64(source.kind)) {
            finish();
            return;
        }
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }

    if (source.kind == Kind::Char || target.kind == Kind::Char) {
        if ((source.kind == Kind::Char &&
             (target.kind == Kind::Char || target.kind == Kind::UInt32 ||
              target.kind == Kind::UInt64 || target.kind == Kind::USize)) ||
            (source.kind == Kind::UInt8 && target.kind == Kind::Char)) {
            finish();
            return;
        }
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }

    if (source.kind == Kind::Int8 || source.kind == Kind::Int16) {
        if (source.kind == target.kind ||
            (source.kind == Kind::Int8 && target.kind == Kind::Int16) ||
            target.kind == Kind::Int32 || target.kind == Kind::Number) {
            finish();
            return;
        }
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }

    if (is_unsigned_integer(source.kind) || is_unsigned_integer(target.kind)) {
        const bool unsigned_source = is_unsigned_integer(source.kind);
        const bool narrow_unsigned = source.kind == Kind::UInt8 || source.kind == Kind::UInt16 ||
                                     source.kind == Kind::UInt32;
        if (source.kind == target.kind ||
            (source.kind == Kind::UInt8 && (target.kind == Kind::UInt16 || target.kind == Kind::Int16)) ||
            (narrow_unsigned && (target.kind == Kind::UInt64 || target.kind == Kind::USize || target.kind == Kind::Number)) ||
            (source.kind == Kind::USize && target.kind == Kind::UInt64) ||
            (narrow_unsigned && (target.kind == Kind::UInt32 ||
                                 (target.kind == Kind::Int32 && source.kind != Kind::UInt32)))) {
            finish();
            return;
        }
        if (unsigned_source && !is_unsigned_integer(target.kind) &&
            target.kind != Kind::Int32 && target.kind != Kind::Int16 && target.kind != Kind::Int8)
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target));
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }

    if (target.kind == Kind::Int32) {
        if (source.kind == Kind::Int32) {
            finish();
            return; // 항등 변환이다.
        }
        fail(e.pos, "E_TYPE",
             "cannot cast " + type_text(source) +
                 " to i32; only integer literals and i32 values can be used as i32, "
                 "f64 values and quantities are never narrowed");
    }
    if (source.kind == Kind::Int32) {
        if (target.kind == Kind::Number) {
            // 정확한 확장이다. 그다음 f64[unit]이 지정된 단위를 붙인다.
            finish();
            return;
        }
        fail(e.pos, "E_TYPE", "cannot cast i32 to " + type_text(target));
    }

    if (source.kind == Kind::Point && target.kind == Kind::Point) {
        if (source.frame != target.frame) {
            fail(e.pos, "E_SPACE",
                 "`as` cannot relabel " + type_text(source) + " as " + type_text(target) +
                     frame_change(source.frame, target.frame, "; transform it explicitly", " with "));
        }
        finish();
        return;
    }

    if (source.kind == Kind::Affine && target.kind == Kind::Affine) {
        if (!same_type(source, target)) {
            fail(e.pos, "E_SPACE",
                 "`as` cannot relabel " + type_text(source) + " as " + type_text(target) +
                     "; construct the intended transform directly");
        }
        finish();
        return;
    }

    if (source.kind == Kind::Number && target.kind == Kind::Number) {
        // 단순한 f64는 척도가 없으므로 `as`는 대상 단위를 그대로 붙인다.
        // 양(f64[1] 포함)은 정확하게 변환되며, 단위 라이브러리는
        // 차원 불일치나 표현할 수 없는 척도 계수를 보고한다.
        // 온도 점(Cel, [degF])은 정확한 척도와 오프셋으로
        // 다른 척도로 변환된다. 비율 양은 차원이 일치하더라도 `as`를 통해
        // 점이 되지 않는다. 그러려면 명시적인
        // Cel::from_absolute / DegF::from_absolute 생성자가 필요하다.
        if (source.quantity && !(source.unit == target.unit)) {
            const UnitConversion conversion = unit_conversion(source.unit, target.unit, e.pos);
            info.number = conversion.scale;
            info.offset = conversion.offset;
        }
        info.type.quantity = source.quantity || target.quantity;
        // 명시 특수값의 단위 표기만 비트를 그대로 보존한다. 일반 환산은 계속 검사한다.
        if (special && !source.quantity) {
            info.explicit_nonfinite = true;
            info.constant_scalar = *special;
        }
        finish();
        return;
    }

    if (source.is_text() && target.is_text()) {
        require_text_representation(target, source, e.pos);
        info.type.text_loans = source.text_loans;
        if (info.type.kind == Kind::Text) {
            info.type.owned_text = info.type.text_loans.empty() && (source.is_owned_text() || target.is_owned_text());
        } else if (info.type.text_loans.empty() && (source.is_owned_text() || target.is_owned_text())) {
            info.type = owned_string_type();
        }
        finish();
        return;
    }
    if (source.kind == target.kind) {
        finish();
        return; // str as String처럼 내부 타입 종류가 같은 변환이다.
    }

    fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target));
}

} // namespace salus::engine_detail
