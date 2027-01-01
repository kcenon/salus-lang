#include "engine_checker.hpp"

namespace salus::engine_detail {

const StructInfo& Checker::tuple_type(std::vector<Type> fields, Position pos) const {
    const auto [entry, added] = analysis_.tuples.try_emplace(tuple_key(fields));
    auto& tuple = entry->second;
    if (!added) return tuple.info;
    tuple.declaration.pos = pos;
    tuple.declaration.name = "(";
    tuple.declaration.exported = true;
    tuple.info.decl = &tuple.declaration;
    tuple.info.meta = TupleMeta{};
    tuple.info.fields = std::move(fields);
    bool ready = true;
    for (std::size_t i = 0; i < tuple.info.fields.size(); ++i) {
        const Type& field = tuple.info.fields[i];
        const std::string name = std::to_string(i);
        if (i) tuple.declaration.name += ", ";
        tuple.declaration.name += payload_spelling(field);
        tuple.declaration.fields.push_back({pos, name, type_expr_from_type(field, pos), true});
        tuple.info.field_indices.emplace(name, i);
        const auto* structure = leaf_type(field).structure;
        ready &= !structure || structure->state == StructInfo::State::Ready;
    }
    tuple.declaration.name += tuple.info.fields.size() == 1 ? ",)" : ")";
    if (ready) {
        try { resolve_layout(tuple.info, 0); }
        catch (...) { analysis_.tuples.erase(entry); throw; }
    }
    return tuple.info;
}

const StructInfo* Checker::explicit_result(const Type& success, const Type& error, Position pos) const {
    if (error.kind != Kind::Struct || error.is_borrowed() ||
        is_checked_result(error) || is_option(error) || is_arc(error) || is_box(error) ||
        error.structure->is_vector() || error.structure->is_tuple())
        fail(pos, "E_TYPE", "a Result error type must be a named struct or enum");
    const auto& leaf = leaf_type(success);
    if (leaf.kind == Kind::Closure || leaf.kind == Kind::TaskScope || leaf.is_borrowed())
        fail(pos, "E_TYPE", "a Result success type must be a storable value or void");
    const bool builtin = error.structure == checked_error_type().structure;
    if (builtin && (success.kind == Kind::Void || success.kind == Kind::UInt8))
        return checked_result_type(success.kind == Kind::UInt8).structure;

    // 양쪽 페이로드 타입이 완성돼야 깊이·보호·소멸자 정보를 확정할 수 있다.
    const auto key = generic_enum_key(success, error.structure);
    if (const auto existing = analysis_.explicit_results.find(key); existing != analysis_.explicit_results.end())
        return &existing->second.info;
    const std::string shown = (success.owned_text ? "String" : type_text(success));
    const std::string name = "Result<" + shown + (builtin ? "" : ", " + type_text(error)) + ">";
    std::vector<std::pair<std::string, std::vector<Type>>> variants{
        {"Ok", success.kind == Kind::Void ? std::vector<Type>{} : std::vector<Type>{success}}, {"Err", {error}}};
    auto entry = analysis_.explicit_results.try_emplace(key, name, std::move(variants),
                                                         ResultMeta::Mode::Concrete).first;
    auto& result = entry->second;
    result.decl.pos = pos;
    result.info.state = StructInfo::State::New;
    for (auto& variant : *result.decl.variants)
        for (Parameter& field : variant.fields) field.pos = pos;
    if ((!leaf.structure || leaf.structure->state == StructInfo::State::Ready) &&
        error.structure->state == StructInfo::State::Ready) {
        try {
            resolve_layout(result.info, 0);
        } catch (...) {
            analysis_.explicit_results.erase(entry);
            throw;
        }
    }
    return &result.info;
}

const StructInfo& Checker::option_type(const Type& payload, Position pos) const {
    if (!storable_option_payload(payload))
        fail(pos, "E_TYPE", "an Option payload must be a storable value type");
    const Type& leaf = leaf_type(payload);
    const auto key = generic_enum_key(payload);
    if (const auto existing = analysis_.options.find(key); existing != analysis_.options.end())
        return existing->second.info;
    std::vector<std::pair<std::string, std::vector<Type>>> variants{{"Some", {payload}}, {"None", {}}};
    auto entry = analysis_.options.try_emplace(key, "Option<" + payload_spelling(payload) + ">", std::move(variants)).first;
    auto& option = entry->second;
    option.decl.pos = pos;
    option.decl.variants->front().fields.front().pos = pos;
    option.info.meta = OptionMeta{};
    option.info.state = StructInfo::State::New;
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) {
        try { resolve_layout(option.info, 0); }
        catch (...) {
            analysis_.options.erase(entry);
            throw;
        }
    }
    return option.info;
}

const StructInfo* Checker::vector_type_of(const Type& element, Position pos) const {
    const auto is_valid_element = [&](const Type& el) {
        if (!storable_option_payload(el)) return false;
        const Type& lf = leaf_type(el);
        if (lf.kind == Kind::Struct && lf.structure &&
            lf.structure->coordinate_marker_ptr() && lf.structure->coordinate_marker_ptr()->local) {
            return false;
        }
        return true;
    };
    const bool allowed = is_valid_element(element) &&
        (element.kind != Kind::Phi || !element.element || is_valid_element(*element.element));
    if (!allowed)
        fail(pos, "E_TYPE", "Vec requires a storable owned or copyable element type");
    // 같은 타입을 가리키는 모듈 경로·별칭은 하나의 Vec를 공유한다. 원소가
    // 같은 철자의 다른 명목 선언이면 서로 다른 컨테이너가 된다.
    auto [entry, added] = analysis_.vectors.try_emplace(generic_enum_key(element));
    auto& vector = entry->second;
    if (added) {
        vector.declaration.pos = pos;
        vector.declaration.name = "Vec<" + payload_spelling(element) + ">";
        vector.declaration.exported = true;
        vector.info.decl = &vector.declaration;
        vector.info.meta = VectorMeta{element};
    }
    const Type& layout_leaf = leaf_type((element.kind == Kind::Phi && element.element) ? *element.element : element);
    if (!layout_leaf.structure || layout_leaf.structure->state == StructInfo::State::Ready) {
        try { resolve_layout(vector.info, 0); }
        catch (...) {
            if (added) analysis_.vectors.erase(entry);
            throw;
        }
    }
    return &vector.info;
}

const StructInfo& Checker::box_type(const Type& payload, Position pos) const {
    if (!storable_option_payload(payload))
        fail(pos, "E_TYPE", "a Box payload must be a storable value type");
    const auto [entry, added] = analysis_.boxes.try_emplace(generic_enum_key(payload));
    auto& box = entry->second;
    if (added) {
        box.declaration.pos = pos;
        box.declaration.name = "Box<" + payload_spelling(payload) + ">";
        box.declaration.exported = true;
        box.declaration.fields.push_back({pos, "", type_expr_from_type(payload, pos)});
        box.info.decl = &box.declaration;
        box.info.meta = BoxMeta{};
        box.info.fields.push_back(payload);
    }
    const Type& leaf = leaf_type(payload);
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) {
        try { resolve_layout(box.info, 0); }
        catch (...) {
            if (added) analysis_.boxes.erase(entry);
            throw;
        }
    }
    return box.info;
}

const StructInfo& Checker::arc_type(const Type& payload, Position pos) const {
    if (contains_secret(payload))
        fail(pos, "E_PHI", "Secret<T> cannot be placed inside Arc<T>; pinned secrets cannot be shared by reference counting [CL-43]");
    if (!storable_option_payload(payload))
        fail(pos, "E_TYPE", "an Arc payload must be a storable value type");
    const auto [entry, added] = analysis_.arcs.try_emplace(generic_enum_key(payload));
    auto& arc = entry->second;
    if (added) {
        arc.declaration.pos = pos;
        arc.declaration.name = "Arc<" + payload_spelling(payload) + ">";
        arc.declaration.exported = true;
        arc.declaration.fields.push_back({pos, "", type_expr_from_type(payload, pos)});
        arc.info.decl = &arc.declaration;
        arc.info.meta = ArcMeta{};
        arc.info.fields.push_back(payload);
    }
    const Type& leaf = leaf_type(payload);
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) resolve_layout(arc.info, 0);
    return arc.info;
}

const StructInfo& Checker::mutex_type(const Type& payload, Position pos) const {
    if (!storable_option_payload(payload))
        fail(pos, "E_TYPE", "a Mutex payload must be a storable value type");
    const auto [entry, added] = analysis_.mutexes.try_emplace(generic_enum_key(payload));
    auto& mutex = entry->second;
    if (added) {
        mutex.declaration.pos = pos;
        mutex.declaration.name = "Mutex<" + payload_spelling(payload) + ">";
        mutex.declaration.exported = true;
        mutex.info.decl = &mutex.declaration;
        mutex.info.meta = SyncMeta{SyncKind::Mutex, payload};
        mutex.info.protected_fields = is_protected(payload);
    }
    const Type& leaf = leaf_type(payload);
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) resolve_layout(mutex.info, 0);
    return mutex.info;
}

const StructInfo& Checker::mutex_guard_type(const Type& payload, Position pos) const {
    if (!is_storable_element(payload))
        fail(pos, "E_TYPE", "a MutexGuard payload must be a storable value type");
    const auto [entry, added] = analysis_.mutex_guards.try_emplace(generic_enum_key(payload));
    auto& guard = entry->second;
    if (added) {
        guard.declaration.pos = pos;
        guard.declaration.name = "MutexGuard<" + payload_spelling(payload) + ">";
        guard.declaration.exported = true;
        guard.info.decl = &guard.declaration;
        guard.info.meta = SyncMeta{SyncKind::MutexGuard, payload};
        guard.info.protected_fields = is_protected(payload);
    }
    const Type& leaf = leaf_type(payload);
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) resolve_layout(guard.info, 0);
    return guard.info;
}

const StructInfo& Checker::rwlock_type(const Type& payload, Position pos) const {
    if (!storable_option_payload(payload))
        fail(pos, "E_TYPE", "an RwLock payload must be a storable value type");
    const auto [entry, added] = analysis_.rwlocks.try_emplace(generic_enum_key(payload));
    auto& lock = entry->second;
    if (added) {
        lock.declaration.pos = pos;
        lock.declaration.name = "RwLock<" + payload_spelling(payload) + ">";
        lock.declaration.exported = true;
        lock.info.decl = &lock.declaration;
        lock.info.meta = SyncMeta{SyncKind::RwLock, payload};
        lock.info.protected_fields = is_protected(payload);
    }
    const Type& leaf = leaf_type(payload);
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) resolve_layout(lock.info, 0);
    return lock.info;
}

const StructInfo& Checker::rwlock_read_guard_type(const Type& payload, Position pos) const {
    if (!is_storable_element(payload))
        fail(pos, "E_TYPE", "an RwLockReadGuard payload must be a storable value type");
    const auto [entry, added] = analysis_.rwlock_read_guards.try_emplace(generic_enum_key(payload));
    auto& guard = entry->second;
    if (added) {
        guard.declaration.pos = pos;
        guard.declaration.name = "RwLockReadGuard<" + payload_spelling(payload) + ">";
        guard.declaration.exported = true;
        guard.info.decl = &guard.declaration;
        guard.info.meta = SyncMeta{SyncKind::RwLockReadGuard, payload};
        guard.info.protected_fields = is_protected(payload);
    }
    const Type& leaf = leaf_type(payload);
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) resolve_layout(guard.info, 0);
    return guard.info;
}

const StructInfo& Checker::rwlock_write_guard_type(const Type& payload, Position pos) const {
    if (!is_storable_element(payload))
        fail(pos, "E_TYPE", "an RwLockWriteGuard payload must be a storable value type");
    const auto [entry, added] = analysis_.rwlock_write_guards.try_emplace(generic_enum_key(payload));
    auto& guard = entry->second;
    if (added) {
        guard.declaration.pos = pos;
        guard.declaration.name = "RwLockWriteGuard<" + payload_spelling(payload) + ">";
        guard.declaration.exported = true;
        guard.info.decl = &guard.declaration;
        guard.info.meta = SyncMeta{SyncKind::RwLockWriteGuard, payload};
        guard.info.protected_fields = is_protected(payload);
    }
    const Type& leaf = leaf_type(payload);
    if (!leaf.structure || leaf.structure->state == StructInfo::State::Ready) resolve_layout(guard.info, 0);
    return guard.info;
}

Type Checker::cell_reference_type(const TypeExpr& ref) const {
    if (!ref.is_shared_cell_ref())
        fail(ref.pos, "E_TYPE", "unsupported Cell reference `" + ref.name + "`");
    const Type inner = resolve_type(*ref.inner, ref.pos);
    return cell_ref_type(cell_element(inner));
}


const StructInfo& Checker::structure_instance(const StructInfo& origin, std::vector<Type> arguments, Position pos) const {
    const Structure& decl = *origin.decl;
    const auto params = decl.all_type_parameters();
    if (arguments.size() != params.size()) {
        fail(pos, "E_TYPE",
             "generic struct `" + decl.name + "` expects " + std::to_string(params.size()) +
                 " type argument(s), got " + std::to_string(arguments.size()));
    }
    for (const auto& argument : arguments) {
        if (!storable_option_payload(argument))
            fail(pos, "E_TYPE", "a struct type argument must be a storable value type");
    }
    auto& instances = analysis_.structure_instances[&decl];
    auto key = generic_args_key(arguments);
    if (auto found = instances.find(key); found != instances.end()) {
        if (structures_collected_ && active_structure_instances_.empty()) resolve_layout(found->second, 0);
        return found->second;
    }
    if (active_structure_instances_.contains(&decl))
        fail(pos, "E_TYPE", "recursive generic struct fields in `" + decl.name + "`");
    if (active_structure_instances_.size() >= max_array_rank)
        fail(pos, "E_TYPE", "struct fields are nested too deeply");
    StructInfo info;
    info.decl = &decl;
    info.module = origin.module;
    info.type_argument = arguments[0];
    for (std::size_t i = 1; i < arguments.size(); ++i) info.extra_type_arguments.push_back(arguments[i]);
    active_structure_instances_.insert(&decl);
    try {
        const TestOnlyDeclScope test_scope(*this, decl.is_test_only);
        const MethodTypeBinding binding = make_type_binding(params, arguments);
        const StructureFieldContext fields(*this, binding);
        collect_fields(info, decl.fields, decl.name);
        if (decl.variants) {
            for (const EnumVariant& variant : *decl.variants) {
                const auto tag = info.variants.size();
                if (tag >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
                    fail(variant.name.pos, "E_TYPE", "too many enum variants");
                if (!info.variant_indices.emplace(variant.name.name, tag).second)
                    fail(variant.name.pos, "E_NAME",
                         "duplicate variant `" + variant.name.name + "` in `" + decl.name + "`");
                VariantInfo& layout = info.variants.emplace_back();
                layout.decl = &variant;
                layout.tag = static_cast<std::int32_t>(tag);
                collect_fields(layout, variant.fields, decl.name + "::" + variant.name.name);
            }
        }
    } catch (...) {
        active_structure_instances_.erase(&decl);
        throw;
    }
    active_structure_instances_.erase(&decl);
    auto& instance = instances.emplace(std::move(key), std::move(info)).first->second;
    if (structures_collected_ && active_structure_instances_.empty()) resolve_layout(instance, 0);
    return instance;
}

const StructInfo* Checker::nominal_generic(const std::string& base, const std::vector<TypeExpr>& args,
                                             Position pos, TypeLookup lookup) const {
    if (base == "Result") {
        if (args.size() == 1) {
            return explicit_result(resolve_type(args[0], pos), checked_error_type(), pos);
        }
        if (args.size() == 2) {
            return explicit_result(resolve_type(args[0], pos), resolve_type(args[1], pos), pos);
        }
        fail(pos, "E_TYPE", "Result expects one or two type arguments");
    }
    if (base == "Option") {
        if (args.size() != 1) fail(pos, "E_TYPE", "Option expects one type argument");
        return &option_type(resolve_type(args[0], pos), pos);
    }
    if (base == "Vec") {
        if (args.size() != 1) fail(pos, "E_TYPE", "Vec expects one type argument");
        return vector_type_of(resolve_type(args[0], pos), pos);
    }
    if (base == "Arc") {
        if (args.size() != 1) fail(pos, "E_TYPE", "Arc expects one type argument");
        return &arc_type(resolve_type(args[0], pos), pos);
    }
    if (base == "Box") {
        const StructInfo* user_box = nullptr;
        if (local_types_) {
            if (const auto* local = local_types_->find("Box")) user_box = *local;
        }
        if (!user_box) {
            if (const auto it = analysis_.structures.find(scoped_name(pos.file, "Box"));
                it != analysis_.structures.end()) {
                user_box = &it->second;
            }
        }
        if (!user_box) user_box = selected_type("Box", pos);
        if (!user_box) {
            if (args.size() != 1) fail(pos, "E_TYPE", "Box expects one type argument");
            return &box_type(resolve_type(args[0], pos), pos);
        }
    }
    if (base == "Mutex") {
        if (args.size() != 1) fail(pos, "E_TYPE", "Mutex expects one type argument");
        return &mutex_type(resolve_type(args[0], pos), pos);
    }
    if (base == "MutexGuard") {
        if (args.size() != 1) fail(pos, "E_TYPE", "MutexGuard expects one type argument");
        return &mutex_guard_type(resolve_type(args[0], pos), pos);
    }
    if (base == "RwLock") {
        if (args.size() != 1) fail(pos, "E_TYPE", "RwLock expects one type argument");
        return &rwlock_type(resolve_type(args[0], pos), pos);
    }
    if (base == "RwLockReadGuard") {
        if (args.size() != 1) fail(pos, "E_TYPE", "RwLockReadGuard expects one type argument");
        return &rwlock_read_guard_type(resolve_type(args[0], pos), pos);
    }
    if (base == "RwLockWriteGuard") {
        if (args.size() != 1) fail(pos, "E_TYPE", "RwLockWriteGuard expects one type argument");
        return &rwlock_write_guard_type(resolve_type(args[0], pos), pos);
    }
    if (base == "Secret") {
        const StructInfo* user_secret = nullptr;
        if (local_types_) {
            if (const auto* local = local_types_->find("Secret")) user_secret = *local;
        }
        if (!user_secret) {
            if (const auto it = analysis_.structures.find(scoped_name(pos.file, "Secret"));
                it != analysis_.structures.end()) {
                user_secret = &it->second;
            }
        }
        if (!user_secret) user_secret = selected_type("Secret", pos);
        if (!user_secret) return nullptr;
    }
    if (base == "Point3" || base == "Affine" || base == "Phi" || base == "Channel" ||
        base == "Range" || base == "Cell") {
        return nullptr;
    }
    const auto* origin = nominal(base, pos, lookup);
    if (!origin) return nullptr;
    if (!origin->decl->type_parameter)
        fail(pos, "E_TYPE", "type `" + base + "` does not take a type argument");
    std::vector<Type> resolved_args;
    resolved_args.reserve(args.size());
    for (const auto& arg : args) {
        resolved_args.push_back(resolve_type(arg, pos));
    }
    return check_test_only_type(&structure_instance(*origin, std::move(resolved_args), pos), pos);
}

Type Checker::resolve_ref_target_type(const TypeExpr& ref_expr, Position pos, bool exclusive) const {
    if (ref_expr.is_str_ref()) {
        if (exclusive) fail(pos, "E_TYPE", "mutable `&mut str` slice references are not supported");
        return string_view_type();
    }
    if (ref_expr.is_shared_cell_ref())
        fail(pos, "E_TYPE", "&Cell<i32> is only allowed as a local let binding or synchronous parameter");
    if (ref_expr.is_live_handle_borrow()) {
        if (!exclusive) fail(pos, "E_TYPE", "a resource borrow requires `&mut`");
        return simple_type(*live_handle_type(ref_expr.inner->base));
    }
    Type inner = ref_expr.inner ? resolve_type(*ref_expr.inner, ref_expr.pos) : void_type();
    if (inner.is_borrowed())
        fail(pos, "E_TYPE", "nested references (`&&T`) are not supported");
    if (inner.kind == Kind::Void || inner.kind == Kind::Never || inner.kind == Kind::TaskScope ||
        inner.kind == Kind::Closure || is_sync_guard(inner)) {
        fail(pos, "E_TYPE", "cannot form a reference to `" + type_text(inner) + "`");
    }
    if (inner.kind == Kind::PatientId && exclusive)
        fail(pos, "E_TYPE", "cannot form a mutable `&mut PatientId` reference");
    if (inner.kind == Kind::Secret && exclusive)
        fail(pos, "E_PHI", "cannot form a mutable `&mut " + type_text(inner) + "` reference [CL-43]");
    return ref_type(std::move(inner), exclusive ? Mutability::Mutable : Mutability::Shared);
}

Type Checker::resolve_fn_ptr_type(const TypeExpr& expr, Position pos, int rank) const {
    std::vector<Type> params;
    params.reserve(expr.args.size());
    for (const TypeExpr& pexpr : expr.args) {
        Type param;
        if (pexpr.kind == TypeExpr::Kind::Ref && !pexpr.is_str_ref()) {
            if (pexpr.is_shared_cell_ref() || pexpr.is_live_handle_borrow()) {
                (void)resolve_type(pexpr, pexpr.pos, rank);
            }
            param = resolve_ref_target_type(pexpr, pexpr.pos, pexpr.is_mut);
        } else {
            param = resolve_type(pexpr, pexpr.pos, rank);
        }
        if (param.kind == Kind::Void) {
            fail(pexpr.pos, "E_TYPE", "a `fn(...)` parameter cannot have type void");
        }
        params.push_back(std::move(param));
    }
    Type ret = void_type();
    if (expr.inner && expr.inner->kind != TypeExpr::Kind::Unit) {
        const TypeExpr& rexpr = *expr.inner;
        if (rexpr.kind == TypeExpr::Kind::Ref && !rexpr.is_str_ref() && !rexpr.is_shared_cell_ref()) {
            const bool need_mut = rexpr.is_mut;
            const bool ok = std::ranges::any_of(params, [&](const Type& p) {
                return need_mut ? p.is_exclusive_borrow() : p.is_borrowed_value();
            });
            if (!ok) {
                ret = resolve_type(rexpr, rexpr.pos, rank);
            } else {
                ret = resolve_ref_target_type(rexpr, rexpr.pos, need_mut);
            }
        } else {
            ret = resolve_type(rexpr, rexpr.pos, rank);
        }
    }
    (void)pos;
    return fn_ptr_type(std::move(params), std::move(ret));
}

Type Checker::resolve_type(const TypeExpr& expr, Position pos, int rank) const {
    using K = TypeExpr::Kind;
    switch (expr.kind) {
    case K::Empty:
    case K::Unit:
        return void_type();
    case K::Array: {
        if (rank >= max_array_rank) fail(pos, "E_TYPE", "array type is nested too deeply");
        if (!expr.inner) fail(pos, "E_TYPE", "malformed array type; write `[T;N]`, e.g. `[f64[mg];3]`");
        Type element = resolve_type(*expr.inner, pos, rank + 1);
        if (element.kind == Kind::Void) {
            fail(pos, "E_TYPE", "array elements cannot have type void; use a value type such as f64");
        }
        if (leaf_type(element).kind == Kind::Slice) {
            fail(pos, "E_TYPE", "an array cannot store slice references `" + type_text(element) + "`");
        }
        const auto length = parse_i32_literal(expr.array_length, false, pos);
        return array_type(std::move(element), length, pos);
    }
    case K::Quantity: {
        if (is_blank(expr.unit)) fail_empty_unit(pos);
        Type type = number_type(parse_unit(expr.unit, pos), true);
        if (expr.base == "i32") type.kind = Kind::Int32;
        else if (expr.base == "i64") type.kind = Kind::Int64;
        else if (expr.base == "f32") type.kind = Kind::Float32;
        return type;
    }
    case K::RawPtr: {
        Type pointee = resolve_type(*expr.inner, pos, rank);
        if (leaf_type(pointee).kind == Kind::Slice) {
            fail(pos, "E_TYPE", "a raw pointer cannot point to a slice type `" + type_text(pointee) + "`");
        }
        if (is_protected(pointee)) {
            fail(pos, "E_PHI", "protected type `" + type_text(pointee) + "` cannot be used behind a raw pointer");
        }
        return raw_ptr_type(std::move(pointee), expr.is_mut);
    }
    case K::Slice: {
        Type element = resolve_type(*expr.inner, pos, rank);
        if (!is_storable_element(element)) {
            fail(pos, "E_TYPE", "unsupported slice element type `" + type_text(element) + "`");
        }
        return slice_type(std::move(element), expr.is_mut);
    }
    case K::Ref:
        if (expr.is_str_ref()) return string_view_type();
        if (expr.is_shared_cell_ref())
            fail(pos, "E_TYPE", "&Cell<i32> is only allowed as a local let binding or synchronous parameter");
        if (expr.is_live_handle_borrow())
            fail(pos, "E_TYPE", "a resource borrow is only allowed as a synchronous parameter");
        fail(pos, "E_TYPE", "a shared structure reference is only allowed as a function or method parameter");
    case K::Tuple: {
        std::vector<Type> fields;
        fields.reserve(expr.args.size());
        for (const auto& elem : expr.args) {
            const Type field = resolve_type(elem, pos);
            if (!storable_option_payload(field))
                fail(pos, "E_TYPE", "a tuple element must be a storable value type");
            fields.push_back(field);
        }
        return struct_type(tuple_type(std::move(fields), pos));
    }
    case K::Optional:
        return struct_type(option_type(resolve_type(*expr.inner, pos), pos));
    case K::FnPtr:
        return resolve_fn_ptr_type(expr, pos, rank);
    case K::Named: {
        if (const auto* binding = active_type_binding()) {
            if (const Type* bound = binding->find(expr.base)) return *bound;
        }
        if (const StructInfo* info = nominal(expr.base, pos, TypeLookup::Ordinary)) {
            if (info->decl->type_parameter && !info->type_argument) {
                const std::size_t need = info->decl->all_type_parameters().size();
                fail(pos, "E_TYPE",
                     "generic struct `" + expr.base + "` requires " +
                         (need == 1 ? std::string("one type argument")
                                    : std::to_string(need) + " type arguments"));
            }
            return struct_type(*info);
        }
        const std::string& s = expr.base;
        if (s.empty() || s == "void") return void_type();
        if (s == "f64") return number_type(Unit{}, false);
        if (s == "i32") return simple_type(Kind::Int32);
        if (s == "f32") return simple_type(Kind::Float32);
        if (s == "i64") return simple_type(Kind::Int64);
        if (s == "Duration") return duration_type();
        if (s == "Code")
            fail(pos, "E_TYPE", "the built-in Code type supports only Code<Loinc>, Code<Snomed>, Code<Kcd<8>> and Code<Kcd<9>>");
        if (s == "i8") return simple_type(Kind::Int8);
        if (s == "i16") return simple_type(Kind::Int16);
        if (s == "u8") return simple_type(Kind::UInt8);
        if (s == "u16") return simple_type(Kind::UInt16);
        if (s == "u32") return simple_type(Kind::UInt32);
        if (s == "u64") return simple_type(Kind::UInt64);
        if (s == "usize") return simple_type(Kind::USize);
        if (s == "char") return simple_type(Kind::Char);
        if (s == "Cell") fail(pos, "E_TYPE", "`Cell` needs its element type; write Cell<i32>");
        if (const auto kind = live_handle_type(s)) return simple_type(*kind);
        if (s == "task::Priority") return simple_type(Kind::JobPriority);
        if (s == "RoundingMode") return simple_type(Kind::RoundingMode);
        if (s == "Range") fail(pos, "E_TYPE", "unsupported range type `Range`; write Range<i32>");
        if (s == "bool") return simple_type(Kind::Bool);
        if (s == "String") return owned_string_type();
        if (s == "str") return simple_type(Kind::Text);
        if (s == "PatientId") return simple_type(Kind::PatientId);
        if (s == "Secret") fail(pos, "E_TYPE", "`Secret` needs its payload type; write e.g. Secret<str>");
        if (s == "Channel") fail(pos, "E_TYPE", "`Channel` needs its element type; write Channel<i32>");
        if (s == atomic_name) return simple_type(Kind::Atomic);
        break;
    }
    case K::Generic: {
        if (const StructInfo* info = nominal_generic(expr.base, expr.args, pos, TypeLookup::Ordinary)) {
            return struct_type(*info);
        }
        if (expr.base == "Code") {
            if (expr.args.size() == 1) {
                const TypeExpr& arg = expr.args[0];
                if (arg.kind == K::Named && arg.base == "Loinc") return simple_type(Kind::LoincCode);
                if (arg.kind == K::Named && arg.base == "Snomed") return simple_type(Kind::SnomedCode);
                if (arg.kind == K::Generic && arg.base == "Kcd" && arg.args.size() == 1) {
                    if (arg.args[0].kind == K::Named) {
                        if (const auto kind = kcd_edition(arg.args[0].base)) return simple_type(*kind);
                    }
                    fail(pos, "E_TYPE", "a KCD code type requires edition 8 or 9");
                }
            }
            fail(pos, "E_TYPE", "the built-in Code type supports only Code<Loinc>, Code<Snomed>, Code<Kcd<8>> and Code<Kcd<9>>");
        }
        if (expr.base == "Cell") {
            if (expr.args.size() != 1) fail(pos, "E_TYPE", "`Cell` needs its element type; write Cell<i32>");
            Type element = resolve_type(expr.args[0], pos, rank);
            if (!is_storable_element(element))
                fail(pos, "E_TYPE", "unsupported cell type `" + expr.name + "`; Cell requires a storable value type");
            return cell_type(std::move(element));
        }
        if (expr.base == "Range") {
            if (expr.args.size() == 1 && expr.args[0].kind == K::Named && expr.args[0].base == "i32") {
                return simple_type(Kind::Range);
            }
            fail(pos, "E_TYPE", "unsupported range type `" + expr.name + "`; write Range<i32>");
        }
        if (expr.base == "Channel") {
            if (expr.args.size() != 1) fail(pos, "E_TYPE", "`Channel` needs its element type; write Channel<i32>");
            Type element = resolve_type(expr.args[0], pos, rank);
            if (!is_storable_element(element))
                fail(pos, "E_TYPE", "unsupported channel type `" + expr.name + "`; Channel requires a storable value type");
            return channel_type(std::move(element));
        }
        if (expr.base == "Point3" && expr.args.size() == 1 && expr.args[0].kind == K::Named) {
            return point_type(parse_frame(expr.args[0].base, pos, named_type()));
        }
        if (expr.base == "Phi" && expr.args.size() == 1) {
            const TypeExpr& arg = expr.args[0];
            if ((arg.kind == K::Named && arg.base == "str") || arg.is_str_ref()) {
                return simple_type(Kind::Phi);
            }
            Type inner = resolve_type(arg, pos, rank);
            if (inner.kind == Kind::Void) fail(pos, "E_TYPE", "Phi<T> cannot wrap void");
            if (inner.kind == Kind::Phi) fail(pos, "E_TYPE", "nested Phi<Phi<...>> is not allowed");
            if (contains_secret(inner)) {
                fail(pos, "E_PHI", "Phi<T> cannot wrap Secret<T>; keep secrets inside Secret<T> [CL-43]");
            }
            if (inner.is_borrowed()) {
                fail(pos, "E_TYPE", "Phi<T> cannot wrap a borrowed or slice type");
            }
            return phi_type(std::move(inner));
        }
        if (expr.base == "Secret") {
            if (expr.args.size() != 1) fail(pos, "E_TYPE", "Secret expects one type argument");
            const TypeExpr& arg = expr.args[0];
            Type inner = ((arg.kind == K::Named && arg.base == "str") || arg.is_str_ref())
                ? simple_type(Kind::Text)
                : resolve_type(arg, pos, rank);
            if (inner.kind == Kind::Secret)
                fail(pos, "E_TYPE", "nested Secret<Secret<...>> is not allowed");
            if (inner.kind == Kind::Phi || inner.kind == Kind::PatientId)
                fail(pos, "E_TYPE", "Secret<T> cannot wrap `" + type_text(inner) + "`; use Secret<str> or Secret<Bytes>");
            if (inner.is_owned_text()) inner = simple_type(Kind::Text);
            if (!is_allowed_secret_payload(inner)) {
                fail(pos, "E_TYPE",
                     "Secret<T> supports str, Bytes, integer scalars, and [u8; N], got `" + type_text(inner) + "`");
            }
            return secret_type(std::move(inner));
        }
        if (expr.base == "Affine" && expr.args.size() == 2 &&
            expr.args[0].kind == K::Named && expr.args[1].kind == K::Named) {
            const Frame from = parse_frame(expr.args[0].base, pos, named_type());
            const Frame to = parse_frame(expr.args[1].base, pos, named_type());
            require_builtin_affine(from, to, pos);
            if (from == to) {
                fail(pos, "E_SPACE",
                     "Affine<" + expr.args[0].base + "," + expr.args[1].base +
                         "> would map a frame onto itself; flip_xy transforms between "
                         "different frames, e.g. Affine<Ras,Lps> or Affine<Lps,Ras>");
            }
            return affine_type(from, to);
        }
        break;
    }
    }
    fail(pos, "E_TYPE",
         "unsupported type `" + expr.name +
         "`; supported types are f64, f64[unit], i8, i16, i32, i32[unit], i64, u8, u16, u32, u64, usize, bool, char, str, &str, String, void, "
             "Point3<Frame>, Affine<From,To>, Phi<str>, PatientId, Channel<i32>, AtomicI32, arrays [T;N] and declared structs or enums");
}

const StructInfo* Checker::nominal(const std::string& path, Position pos, TypeLookup lookup) const {
    const auto resolve_if_alias = [&](const StructInfo* info) -> const StructInfo* {
        check_test_only_type(info, pos);
        if (info && info->decl && info->decl->type_alias) {
            (void)resolve_type_alias(const_cast<StructInfo&>(*info), pos);
        }
        return info;
    };
    const auto sep = path.find("::");
    if (sep == std::string::npos) {
        if (local_types_)
            if (const auto* local = local_types_->find(path)) return resolve_if_alias(*local);
        const auto it = analysis_.structures.find(scoped_name(pos.file, path));
        if (it != analysis_.structures.end()) return resolve_if_alias(&it->second);
        if (concept_probe_ && path.starts_with("__salus_c")) {
            const auto wit = analysis_.structures.find(scoped_name(concept_probe_file_, path));
            if (wit != analysis_.structures.end()) return resolve_if_alias(&wit->second);
        }
        if (const auto* selected = selected_type(path, pos)) return resolve_if_alias(selected);
        if (path == "Error") return checked_error_type().structure;
        if (path == "ParseError") return parse_error_type().structure;
        if (path == "LockError") return lock_error_type().structure;
        if (lookup == TypeLookup::CoordinateFrame && (path == "Lps" || path == "Ras")) return nullptr;
        // 내장 타입 이름이 아닌데 직접 가져온 모듈이 같은 이름을 공개하면 한정한 표기를 알려 준다.
        static const std::unordered_set<std::string_view> builtin = {
            "void", "f64", "f32", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "usize",
            "Duration", "bool", "char", "str", "String", "PatientId", "Range", "Channel",
            "Cell", "Mutex", "MutexGuard", "RwLock", "RwLockReadGuard", "RwLockWriteGuard", "LockError",
            "Code", atomic_name};
        if (is_identifier(path) && !builtin.contains(path) && !is_live_handle_name(path)) {
            if (const std::string hint = imported_type_hint(pos.file, path); !hint.empty())
                fail(pos, "E_NAME", "unknown type `" + path + "` in this file" + hint);
        }
        return nullptr;
    }
    const std::string qualifier = path.substr(0, sep), name = path.substr(sep + 2);
    if (!is_identifier(qualifier) || !is_identifier(name)) return nullptr;
    if (const StructInfo* info = foreign_type(qualifier, name, path, pos)) return resolve_if_alias(info);
    if (is_builtin_namespace(qualifier)) return nullptr; // task::Priority 같은 내장 표기다.
    fail(pos, "E_NAME",
         "unknown type `" + path + "`; `" + qualifier + "` is not the qualifier of a module imported by this "
         "file; a type of another module needs " + direct_import_hint(qualifier, pos));
}

std::string Checker::spelled(const StructInfo& info, std::uint32_t file) const {
    const std::uint32_t owner = info.decl->pos.file;
    if (owner == file) return info.decl->name;
    if (!program_.modules.empty()) {
        for (const auto& [name, item] : program_.modules.at(file).selections)
            if (item.kind == LinkedExport::Kind::Type && item.owner == owner && item.member == info.decl->name)
                return name;
        for (const auto& [qualifier, target] : program_.modules.at(file).imports)
            if (target == owner) return qualifier + "::" + info.decl->name;
        for (const auto& [qualifier, target] : program_.modules.at(file).imports)
            for (const auto& [name, item] : program_.modules.at(target).reexports)
                if (item.kind == LinkedExport::Kind::Type && item.owner == owner && item.member == info.decl->name)
                    return qualifier + "::" + name;
    }
    return type_text(struct_type(info));
}

const Type& Checker::resolve_type_alias(StructInfo& info, Position use_pos) const {
    auto ensure_target_layout = [&](const Type& target) {
        if (!structures_collected_ || !active_structure_instances_.empty()) return;
        const Type& leaf = leaf_type(target);
        if (leaf.kind == Kind::Struct && leaf.structure &&
            leaf.structure->state == StructInfo::State::New &&
            (!leaf.structure->decl || !leaf.structure->decl->type_parameter || leaf.structure->type_argument)) {
            resolve_layout(const_cast<StructInfo&>(*leaf.structure), 0);
        }
    };
    if (info.is_alias_resolved()) {
        ensure_target_layout(*info.aliased_type());
        return *info.aliased_type();
    }
    if (info.is_alias_resolving())
        fail(use_pos, "E_TYPE", "cyclic type alias `" + info.decl->name + "`");
    info.meta = TypeAliasMeta{TypeAliasMeta::State::Resolving, std::nullopt};
    struct AliasAttempt {
        StructInfo& info;
        ~AliasAttempt() {
            if (!info.is_alias_resolved())
                info.meta = NominalMeta{};
        }
    } attempt{info};
    const TestOnlyDeclScope test_scope(*this, info.decl->is_test_only);
    struct ModuleAliasScope {
        const Checker& checker;
        const LocalTypes* previous_locals;
        const MethodTypeBinding* previous_binding;
        ModuleAliasScope(const Checker& c)
            : checker(c),
              previous_locals(std::exchange(c.local_types_, nullptr)),
              previous_binding(std::exchange(c.type_binding_, nullptr)) {}
        ~ModuleAliasScope() {
            checker.type_binding_ = previous_binding;
            checker.local_types_ = previous_locals;
        }
    } mod_scope(*this);
    Type resolved = resolve_type(*info.decl->type_alias);
    if (leaf_type(resolved).kind == Kind::Closure)
        fail(info.decl->type_alias->pos, "E_TYPE", "a type alias cannot refer to a closure type");
    if (leaf_type(resolved).kind == Kind::Slice)
        fail(info.decl->type_alias->pos, "E_TYPE", "a type alias cannot refer to a slice type");
    if (info.decl->exported)
        require_exported_alias_target_visible(resolved, info.decl->type_alias->pos, info.decl->name);
    info.meta = TypeAliasMeta{TypeAliasMeta::State::Resolved, std::move(resolved)};
    info.state = StructInfo::State::Ready;
    info.depth = 1;
    ensure_target_layout(*info.aliased_type());
    return *info.aliased_type();
}

const StructInfo* Checker::unwrap_alias_struct(const StructInfo* info, Position pos) const {
    while (info && info->decl && info->decl->type_alias) {
        const Type& target = resolve_type_alias(const_cast<StructInfo&>(*info), pos);
        if ((target.kind != Kind::Struct && target.kind != Kind::RangeValue) || !target.structure)
            return nullptr;
        info = target.structure;
    }
    return info;
}

void Checker::resolve_layout(StructInfo& info, int nesting) const {
    if (info.state == StructInfo::State::Ready) return;
    if (info.state == StructInfo::State::Resolving) {
        fail(info.decl->pos, "E_TYPE", "recursive by-value field in struct `" + info.decl->name + "`");
    }
    if (nesting >= max_array_rank) fail(info.decl->pos, "E_TYPE", "struct fields are nested too deeply");
    info.state = StructInfo::State::Resolving;
    struct LayoutAttempt {
        StructInfo& info;
        ~LayoutAttempt() {
            if (info.state == StructInfo::State::Ready) return;
            info.state = StructInfo::State::New;
            info.depth = 0;
            info.destructors.clear();
            info.protected_fields = false;
        }
    } attempt{info};
    info.depth = 1;
    std::unordered_set<const Function*> seen;
    if (info.decl->destructor && !info.type_argument) {
        info.destructors.push_back(&*info.decl->destructor);
    }
    const auto include = [&](const Type& field) {
        const Type& raw_leaf = leaf_type(field);
        const Type& leaf = (raw_leaf.kind == Kind::Phi && raw_leaf.element) ? leaf_type(*raw_leaf.element) : raw_leaf;
        // Result의 변형 페이로드 경계도 추론한 Result와 같이 깊이에 포함한다.
        int levels = field.rank + 1 + (info.is_concrete_result() || info.is_option());
        if (leaf.kind == Kind::Struct) {
            const StructInfo& child = *leaf.structure;
            const bool is_heap_indirection = child.is_box() || child.is_vector();
            if (is_heap_indirection) {
                // Heap indirections break by-value layout cycles; defer their own layout resolution until outer nesting == 0.
                if (child.state == StructInfo::State::New) {
                    deferred_indirection_layouts_.push_back(const_cast<StructInfo*>(&child));
                }
                levels += 1;
            } else {
                if (child.state != StructInfo::State::Ready) {
                    if (child.is_tuple()) {
                        resolve_layout(analysis_.tuples.at(tuple_key(child.fields)).info, nesting + 1);
                    } else if (child.is_arc()) {
                        resolve_layout(analysis_.arcs.at(generic_enum_key(child.fields.front())).info, nesting + 1);
                    } else if (child.sync_kind() == SyncKind::Mutex) {
                        resolve_layout(analysis_.mutexes.at(generic_enum_key(*child.sync_payload())).info, nesting + 1);
                    } else if (child.sync_kind() == SyncKind::MutexGuard) {
                        resolve_layout(analysis_.mutex_guards.at(generic_enum_key(*child.sync_payload())).info, nesting + 1);
                    } else if (child.sync_kind() == SyncKind::RwLock) {
                        resolve_layout(analysis_.rwlocks.at(generic_enum_key(*child.sync_payload())).info, nesting + 1);
                    } else if (child.sync_kind() == SyncKind::RwLockReadGuard) {
                        resolve_layout(analysis_.rwlock_read_guards.at(generic_enum_key(*child.sync_payload())).info, nesting + 1);
                    } else if (child.sync_kind() == SyncKind::RwLockWriteGuard) {
                        resolve_layout(analysis_.rwlock_write_guards.at(generic_enum_key(*child.sync_payload())).info, nesting + 1);
                    } else if (is_checked_result(leaf)) {
                        const auto key = generic_enum_key(result_success_type(child), result_error_type(child).structure);
                        resolve_layout(analysis_.explicit_results.at(key).info, nesting + 1);
                    } else if (is_option(leaf)) {
                        resolve_layout(analysis_.options.at(generic_enum_key(option_payload(child))).info, nesting + 1);
                    } else if (child.type_argument) {
                        resolve_layout(analysis_.structure_instances.at(child.decl).at(generic_args_key(child.all_type_arguments())), nesting + 1);
                    } else {
                        const Structure& decl = *child.decl;
                        resolve_layout(analysis_.structures.at(scoped_name(decl.pos.file, decl.name)), nesting + 1);
                    }
                }
                levels += child.depth;
            }
        }
        if (levels > max_array_rank) fail(info.decl->pos, "E_TYPE", "struct fields are nested too deeply");
        if (levels > info.depth) info.depth = levels;
        info.protected_fields |= is_protected(field);
        if (const auto* targets = destructors_of(field)) {
            for (const Function* dtor : *targets) {
                if (seen.insert(dtor).second) info.destructors.push_back(dtor);
            }
        }
    };
    for (const Type& field : info.fields) include(field);
    if (const Type* vec_elem = info.vector_element()) include(*vec_elem);
    if (const Type* sp = info.sync_payload()) include(*sp);
    for (const VariantInfo& variant : info.variants)
        for (const Type& field : variant.fields) include(field);
    info.state = StructInfo::State::Ready;
    if (nesting == 0) drain_indirection_layouts();
    if (info.decl->destructor && info.type_argument && !info.specialized_destructor) {
        if (!declarations_collected_) {
            deferred_destructor_layouts_.push_back(&info);
        } else {
            try {
                info.specialized_destructor =
                    &const_cast<Checker*>(this)->specialize_method(*info.decl->destructor, info.all_type_arguments(),
                                                                   info.decl->destructor->pos);
                info.destructors.insert(info.destructors.begin(), info.specialized_destructor);
            } catch (...) {
                info.state = StructInfo::State::New;
                throw;
            }
        }
    }
}

void Checker::drain_indirection_layouts() const {
    if (deferred_indirection_layouts_.empty()) return;
    for (std::size_t i = 0; i < deferred_indirection_layouts_.size(); ++i) {
        StructInfo* target = deferred_indirection_layouts_[i];
        if (!target || target->state == StructInfo::State::Ready) continue;
        try {
            resolve_layout(*target, 0);
        } catch (...) {
            deferred_indirection_layouts_.clear();
            throw;
        }
    }
    deferred_indirection_layouts_.clear();
}

void Checker::propagate_cyclic_layout_traits() const {
    std::vector<StructInfo*> ready_layouts;
    auto collect_table = [&](auto& table) {
        for (auto& entry : table) {
            if (entry.second.info.state == StructInfo::State::Ready) ready_layouts.push_back(&entry.second.info);
        }
    };
    for (auto& [_, info] : analysis_.structures) {
        if (info.state == StructInfo::State::Ready) ready_layouts.push_back(&info);
    }
    for (auto& [_, instances] : analysis_.structure_instances) {
        for (auto& entry : instances) {
            if (entry.second.state == StructInfo::State::Ready) ready_layouts.push_back(&entry.second);
        }
    }
    collect_table(analysis_.explicit_results);
    collect_table(analysis_.options);
    collect_table(analysis_.arcs);
    collect_table(analysis_.boxes);
    collect_table(analysis_.mutexes);
    collect_table(analysis_.mutex_guards);
    collect_table(analysis_.rwlocks);
    collect_table(analysis_.rwlock_read_guards);
    collect_table(analysis_.rwlock_write_guards);
    collect_table(analysis_.tuples);
    collect_table(analysis_.vectors);
    for (auto& [_, entry] : analysis_.inferred_results) {
        if (entry.info.state == StructInfo::State::Ready) ready_layouts.push_back(&entry.info);
    }
    for (auto& local : analysis_.local_structures) {
        if (local && local->info.state == StructInfo::State::Ready) ready_layouts.push_back(&local->info);
    }

    for (StructInfo* info : ready_layouts) {
        const Function* own_dtor = info->type_argument
            ? info->specialized_destructor
            : (info->decl && info->decl->destructor ? &*info->decl->destructor : nullptr);
        info->destructors.clear();
        if (own_dtor) info->destructors.push_back(own_dtor);
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (StructInfo* info : ready_layouts) {
            auto absorb_field = [&](const Type& field) {
                const bool field_prot = is_protected(field);
                if (field_prot && !info->protected_fields) {
                    info->protected_fields = true;
                    changed = true;
                }
                if (const auto* targets = destructors_of(field)) {
                    for (const Function* dtor : *targets) {
                        if (std::ranges::find(info->destructors, dtor) == info->destructors.end()) {
                            info->destructors.push_back(dtor);
                            changed = true;
                        }
                    }
                }
            };
            for (const Type& field : info->fields) absorb_field(field);
            if (const Type* vec_elem = info->vector_element()) absorb_field(*vec_elem);
            if (const Type* sp = info->sync_payload()) absorb_field(*sp);
            for (const VariantInfo& variant : info->variants) {
                for (const Type& field : variant.fields) absorb_field(field);
            }
        }
    }
}

void Checker::finalize_deferred_destructors() {
    if (!deferred_destructor_layouts_.empty()) {
        struct ClearDeferred {
            std::vector<StructInfo*>& list;
            ~ClearDeferred() { list.clear(); }
        } clear_deferred{deferred_destructor_layouts_};
        for (std::size_t i = 0; i < deferred_destructor_layouts_.size(); ++i) {
            StructInfo* info = deferred_destructor_layouts_[i];
            if (!info || !info->decl || !info->decl->destructor || !info->type_argument || info->specialized_destructor) {
                continue;
            }
            try {
                info->specialized_destructor =
                    &specialize_method(*info->decl->destructor, info->all_type_arguments(), info->decl->destructor->pos);
                info->destructors.insert(info->destructors.begin(), info->specialized_destructor);
            } catch (...) {
                info->state = StructInfo::State::New;
                info->depth = 0;
                info->destructors.clear();
                info->protected_fields = false;
                throw;
            }
        }
    }
    propagate_cyclic_layout_traits();
}

float Checker::parse_float32_bound(const Expr& e, const Type& base) {
    const bool signed_literal = e.kind == Expr::Kind::Unary && (e.text == "-" || e.text == "+");
    const Expr& literal = signed_literal ? e.args.front() : e;
    if (literal.kind != Expr::Kind::Number)
        fail(e.pos, "E_TYPE", "f32 range bounds must be finite numeric literals");
    if (!literal.unit.empty() && (!base.quantity || parse_unit(literal.unit, literal.pos) != base.unit))
        fail(literal.pos, "E_UNIT", "a range bound must use the base unit of " + type_text(base));
    const auto magnitude = parse_number<float>(literal.text);
    if (!magnitude || !std::isfinite(*magnitude))
        fail(e.pos, "E_TYPE", "f32 range bounds must be finite numeric literals");
    return signed_literal && e.text == "-" ? -*magnitude : *magnitude;
}

BoundedRange Checker::resolve_bounded_range(const RangeTypeDeclaration& declaration) const {
    const auto type = resolve_type(declaration.base);
    const auto& interval = declaration.interval;
    if (type.kind == Kind::Float32) {
        const auto lower = parse_float32_bound(interval.args[0], type);
        const auto upper = parse_float32_bound(interval.args[1], type);
        return {type, checked_bounds(lower, upper, interval)};
    }
    if (type.quantity || (type.kind != Kind::Int8 && type.kind != Kind::Int16 &&
        type.kind != Kind::Int32 && type.kind != Kind::Int64 &&
        (!is_unsigned_integer(type.kind) || type.kind == Kind::UInt64 || type.kind == Kind::USize)))
        fail(declaration.base.pos, "E_TYPE",
             "a range type requires f32 or a bare i8, i16, i32, i64, u8, u16 or u32 base");
    const auto maximum = type.kind == Kind::Int8 ? std::numeric_limits<std::int8_t>::max() :
        type.kind == Kind::Int16 ? std::numeric_limits<std::int16_t>::max() :
        type.kind == Kind::Int32 ? std::numeric_limits<std::int32_t>::max() :
        is_unsigned_integer(type.kind) ? static_cast<std::int64_t>(unsigned_max(type.kind)) :
        std::numeric_limits<std::int64_t>::max();
    const auto bound = [&](const Expr& e) -> std::int64_t {
        const bool signed_literal = e.kind == Expr::Kind::Unary && (e.text == "-" || e.text == "+");
        const Expr& literal = signed_literal ? e.args.front() : e;
        const bool negative = signed_literal && e.text == "-";
        if (!is_bare_integer(literal))
            fail(e.pos, "E_TYPE", "range bounds must be integer literals");
        const auto magnitude = parse_integer_magnitude(literal.text);
        if (!magnitude || *magnitude > static_cast<std::uint64_t>(maximum) + negative ||
            (negative && is_unsigned_integer(type.kind) && *magnitude))
            fail(e.pos, "E_TYPE", "range bound is out of range for " + type_text(type));
        if (*magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return std::numeric_limits<std::int64_t>::min();
        const auto value = static_cast<std::int64_t>(*magnitude);
        return negative ? -value : value;
    };
    const auto lower = bound(interval.args[0]);
    const auto upper = bound(interval.args[1]);
    return {type, checked_bounds(lower, upper, interval)};
}

std::string Checker::impl_receiver_spelling(const ImplDecl& impl_decl) {
    if (impl_decl.target_type_args.empty()) return impl_decl.target_type;
    std::string out = impl_decl.target_type + "<";
    for (std::size_t i = 0; i < impl_decl.target_type_args.size(); ++i) {
        if (i) out += ", ";
        out += impl_decl.target_type_args[i].name;
    }
    out += ">";
    return out;
}

bool Checker::match_impl_type_args(const ImplDecl& impl_decl, const StructInfo& target,
                                   std::vector<Type>& matched_out) const {
    if (impl_decl.target_type_args.empty()) {
        if (!impl_decl.type_parameters.empty() || target.type_argument) return false;
        matched_out.clear();
        return true;
    }
    const auto target_args = target.all_type_arguments();
    if (impl_decl.target_type_args.size() != target_args.size()) return false;
    std::unordered_set<std::string> tp_set;
    for (const FieldName& tp : impl_decl.type_parameters) tp_set.insert(tp.name);
    std::unordered_map<std::string, Type> bound;
    auto mentions_tp = [&](auto& self, const TypeExpr& pat) -> bool {
        if ((pat.kind == TypeExpr::Kind::Named || pat.kind == TypeExpr::Kind::Generic) &&
            tp_set.contains(pat.base)) {
            return true;
        }
        if (pat.inner && self(self, *pat.inner)) return true;
        for (const auto& a : pat.args) {
            if (self(self, a)) return true;
        }
        return false;
    };
    auto unify = [&](auto& self, const TypeExpr& pat, Position pat_pos, const Type& actual) -> bool {
        using K = TypeExpr::Kind;
        if (pat.kind == K::Named && tp_set.contains(pat.base)) {
            if (const auto it = bound.find(pat.base); it != bound.end()) {
                return same_type(it->second, actual);
            }
            bound.emplace(pat.base, actual);
            return true;
        }
        if (!mentions_tp(mentions_tp, pat)) {
            const Type concrete = resolve_type(pat, pat_pos);
            return same_type(concrete, actual);
        }
        if (pat.kind == K::RawPtr) {
            if (actual.kind != Kind::RawPtr || actual.is_mutable_ptr() != pat.is_mut || !actual.element || !pat.inner)
                return false;
            return self(self, *pat.inner, pat_pos, *actual.element);
        }
        if (pat.kind == K::Slice) {
            if (actual.kind != Kind::Slice || actual.is_mutable_slice() != pat.is_mut || !actual.element || !pat.inner)
                return false;
            return self(self, *pat.inner, pat_pos, *actual.element);
        }
        if (pat.kind == K::Tuple) {
            if (actual.kind != Kind::Struct || !actual.structure || !actual.structure->is_tuple()) return false;
            if (pat.args.size() != actual.structure->fields.size()) return false;
            for (std::size_t k = 0; k < pat.args.size(); ++k) {
                if (!self(self, pat.args[k], pat_pos, actual.structure->fields[k])) return false;
            }
            return true;
        }
        if (pat.kind == K::Array) {
            if (actual.kind != Kind::Array || !actual.element || !pat.inner) return false;
            if (pat.array_length != std::to_string(actual.length)) return false;
            return self(self, *pat.inner, pat_pos, *actual.element);
        }
        if (pat.kind == K::Optional) {
            if (!is_option(actual) || !pat.inner) return false;
            return self(self, *pat.inner, pat_pos, option_payload(*actual.structure));
        }
        if (pat.kind == K::Generic) {
            if (pat.base == "Phi" && pat.args.size() == 1) {
                if (actual.kind != Kind::Phi || !actual.element) return false;
                return self(self, pat.args[0], pat_pos, *actual.element);
            }
            if (actual.kind != Kind::Struct || !actual.structure || !actual.structure->type_argument) return false;
            if (pat.base == "Vec") {
                const Type* vec_elem = actual.structure->vector_element();
                if (!vec_elem || pat.args.size() != 1) return false;
                return self(self, pat.args[0], pat_pos, *vec_elem);
            }
            if (pat.base == "Option") {
                if (!is_option(actual) || pat.args.size() != 1) return false;
                return self(self, pat.args[0], pat_pos, option_payload(*actual.structure));
            }
            if (pat.base == "Arc") {
                if (!is_arc(actual) || pat.args.size() != 1) return false;
                return self(self, pat.args[0], pat_pos, actual.structure->fields.front());
            }
            if (pat.base == "Box" && actual.structure->is_box()) {
                if (pat.args.size() != 1 || actual.structure->fields.empty()) return false;
                return self(self, pat.args[0], pat_pos, actual.structure->fields.front());
            }
            if (pat.base == "Result") {
                if (!is_checked_result(actual)) return false;
                if (pat.args.size() == 1) {
                    return result_error_type(*actual.structure).structure == checked_error_type().structure &&
                           self(self, pat.args[0], pat_pos, result_success_type(*actual.structure));
                }
                if (pat.args.size() != 2) return false;
                return self(self, pat.args[0], pat_pos, result_success_type(*actual.structure)) &&
                       self(self, pat.args[1], pat_pos, result_error_type(*actual.structure));
            }
            const StructInfo* base_info = nominal(pat.base, pat_pos);
            if (!base_info || base_info->decl != actual.structure->decl) return false;
            const auto inner_args = actual.structure->all_type_arguments();
            if (pat.args.size() != inner_args.size()) return false;
            for (std::size_t k = 0; k < pat.args.size(); ++k) {
                if (!self(self, pat.args[k], pat_pos, inner_args[k])) return false;
            }
            return true;
        }
        return false;
    };
    for (std::size_t i = 0; i < impl_decl.target_type_args.size(); ++i) {
        if (!unify(unify, impl_decl.target_type_args[i], impl_decl.target_type_args[i].pos, target_args[i]))
            return false;
    }
    matched_out.clear();
    matched_out.reserve(impl_decl.type_parameters.size());
    for (const FieldName& tp : impl_decl.type_parameters) {
        const auto it = bound.find(tp.name);
        if (it == bound.end()) return false;
        matched_out.push_back(it->second);
    }
    return true;
}

std::vector<std::pair<std::string, Type>> Checker::resolve_impl_assoc_types(
    const ImplDecl& impl_decl, const MethodTypeBinding* target_binding,
    const StructInfo* self_struct, Position call_pos) const {
    std::vector<std::pair<std::string, Type>> out;
    if (impl_decl.associated_types.empty()) return out;
    std::unordered_map<std::string, const TypeExpr*> assoc_refs;
    for (const auto& [assoc, ref] : impl_decl.associated_types) {
        assoc_refs.emplace(assoc.name, &ref);
    }
    auto extract_self_assoc_refs = [](const TypeExpr& root) {
        std::vector<std::string> deps;
        auto visit = [&](auto& self, const TypeExpr& t) -> void {
            if ((t.kind == TypeExpr::Kind::Named || t.kind == TypeExpr::Kind::Generic) &&
                t.base.starts_with("Self::")) {
                deps.emplace_back(t.base.substr(6));
            }
            if (t.inner) self(self, *t.inner);
            for (const auto& a : t.args) self(self, a);
        };
        visit(visit, root);
        return deps;
    };
    MethodTypeBinding working;
    const Type self_ty = self_struct ? struct_type(*self_struct) : void_type();
    if (target_binding) {
        working.parameter = target_binding->parameter;
        working.argument = target_binding->argument;
        working.extra = target_binding->extra;
        if (self_struct) working.extra.emplace_back("Self", self_ty);
    } else if (self_struct) {
        working.parameter = "Self";
        working.argument = self_ty;
    }
    enum class Color { White, Gray, Black };
    std::unordered_map<std::string, Color> color;
    std::unordered_map<std::string, Type> resolved;
    const std::string receiver_name = impl_receiver_spelling(impl_decl);
    auto visit = [&](auto& self, const std::string& aname) -> void {
        const Color c = color[aname];
        if (c == Color::Black) return;
        const TypeExpr& ref = *assoc_refs.at(aname);
        if (c == Color::Gray) {
            fail(ref.pos.line ? ref.pos : call_pos, "E_TYPE",
                 "cyclic associated type reference `Self::" + aname + "` in `impl " +
                     impl_decl.concept_name + " for " + receiver_name + "`");
        }
        color[aname] = Color::Gray;
        for (const std::string& dep : extract_self_assoc_refs(ref)) {
            if (assoc_refs.contains(dep)) self(self, dep);
        }
        const StructureFieldContext bind_ctx(*this, working);
        Type t = resolve_type(ref);
        resolved.emplace(aname, t);
        working.extra.emplace_back("Self::" + aname, std::move(t));
        color[aname] = Color::Black;
    };
    out.reserve(impl_decl.associated_types.size());
    for (const auto& [assoc, ref] : impl_decl.associated_types) {
        visit(visit, assoc.name);
        out.emplace_back(assoc.name, resolved.at(assoc.name));
    }
    return out;
}

const Function* Checker::receiver_method(const Type& type, const std::string& name) const {
    const Type& val = type.referent();
    if (val.kind != Kind::Struct || is_enum(val)) return nullptr;
    const auto& decl = *val.structure->decl;
    const auto matches_impl_name = [&](const Function* fn) {
        if (!fn->has_receiver()) return false;
        const auto sep = fn->name.rfind("::");
        return (sep == std::string::npos ? std::string_view(fn->name)
                                         : std::string_view(fn->name).substr(sep + 2)) == name;
    };
    if (const auto impl_it = analysis_.impl_methods.find(val.structure);
        impl_it != analysis_.impl_methods.end()) {
        for (const Function* fn : impl_it->second) {
            if (matches_impl_name(fn)) return fn;
        }
    }
    if (val.structure->type_argument) {
        const auto owner = analysis_.structures.find(scoped_name(decl.pos.file, decl.name));
        if (owner != analysis_.structures.end()) {
            if (const auto impl_it = analysis_.impl_methods.find(&owner->second);
                impl_it != analysis_.impl_methods.end()) {
                std::vector<Type> dummy_matched;
                for (const Function* fn : impl_it->second) {
                    if (!matches_impl_name(fn)) continue;
                    const auto decl_it = analysis_.impl_method_decl.find(fn);
                    if (decl_it == analysis_.impl_method_decl.end() ||
                        match_impl_type_args(*decl_it->second, *val.structure, dummy_matched)) {
                        return fn;
                    }
                }
            }
        }
    }
    const auto member = analysis_.functions.find(scoped_name(decl.pos.file, decl.name + "::" + name));
    if (member == analysis_.functions.end() || !member->second->has_receiver()) return nullptr;
    if (member->second->type_parameter) {
        const auto owner = analysis_.structures.find(scoped_name(decl.pos.file, decl.name));
        if (owner == analysis_.structures.end()) return nullptr;
        if (member->second->uses_receiver_type_parameter) {
            if (!val.structure->type_argument || owner->second.decl != val.structure->decl) return nullptr;
        } else if (&owner->second != val.structure) return nullptr;
    } else if (analysis_.signatures.at(member->second).params.front().struct_info() != val.structure) return nullptr;
    return member->second;
}

const Function& Checker::specialize_method(const Function& declaration, std::vector<Type> arguments, Position call,
                                      bool definition_probe) {
    const auto tps = declaration.all_type_parameters();
    if (arguments.size() != tps.size()) {
        fail(call, "E_TYPE",
             "generic function `" + declaration.name + "` expects " + std::to_string(tps.size()) +
                 " type argument(s), got " + std::to_string(arguments.size()));
    }
    std::vector<TypeId> type_args;
    type_args.reserve(arguments.size());
    for (const Type& arg : arguments) {
        type_args.push_back(analysis_.types.intern_type(arg));
    }
    MethodSpecKey spec_key{&declaration, type_args};
    const MethodInstance* same = nullptr;
    if (const auto it = analysis_.method_instance_cache.find(spec_key);
        it != analysis_.method_instance_cache.end()) {
        same = it->second;
    }
    if (const auto active = analysis_.active_method_specializations.find(&declaration);
        active != analysis_.active_method_specializations.end() && active->second != same) {
        if (probe_root_ && &declaration == probe_root_) probe_foreign_failure_ = true;
        fail(call, "E_TYPE", "recursive method specialization must reuse the same type argument");
    }
    if (same) {
        if (same->failed) fail(call, "E_TYPE", "invalid specialization of `" + declaration.name + "`");
        if (checking_cell_ && !definition_probe) has_cell_specializations_ = true;
        return same->body;
    }
    auto owned = std::make_unique<MethodInstance>(
        MethodInstance{&declaration, std::move(type_args), make_type_binding(tps, arguments), declaration});
    MethodInstance* raw_inst = owned.get();
    analysis_.method_instances.push_back(std::move(owned));
    analysis_.method_instance_cache.emplace(std::move(spec_key), raw_inst);
    ++analysis_.method_instance_counts[&declaration];
    analysis_.active_method_specializations[&declaration] = raw_inst;
    struct ActiveSpecGuard {
        std::unordered_map<const Function*, const MethodInstance*>& map;
        const Function* fn;
        ~ActiveSpecGuard() { map.erase(fn); }
    } active_guard{analysis_.active_method_specializations, &declaration};
    auto& instance = *raw_inst;
    if (checking_cell_ && !definition_probe) has_cell_specializations_ = true;
    auto& fn = instance.body;
    try {
        std::string suffix;
        for (std::size_t i = 0; i < tps.size(); ++i) {
            if (i) suffix += ",";
            suffix += definition_probe ? tps[i].name : type_identity(arguments[i]);
        }
        fn.name += "::<" + suffix + ">";
        fn.local = true; // 특수화는 MIR 호출자의 소스 판에 함께 고정한다.
        if (const auto impl_it = analysis_.impl_method_decl.find(&declaration);
            impl_it != analysis_.impl_method_decl.end()) {
            const ImplDecl& impl_decl = *impl_it->second;
            const StructInfo* base_target = nullptr;
            if (impl_decl.target_type.find("::") != std::string::npos) {
                base_target = nominal(impl_decl.target_type, impl_decl.target_pos);
            } else if (const auto tit = analysis_.structures.find(scoped_name(impl_decl.pos.file, impl_decl.target_type));
                       tit != analysis_.structures.end()) {
                base_target = &tit->second;
            } else {
                base_target = nominal(impl_decl.target_type, impl_decl.target_pos);
            }
            if (base_target) {
                const StructInfo* self_target = base_target;
                if (!impl_decl.target_type_args.empty()) {
                    std::vector<Type> resolved_target_args;
                    resolved_target_args.reserve(impl_decl.target_type_args.size());
                    const StructureFieldContext bind_ctx(*this, instance.binding);
                    for (const auto& arg_ref : impl_decl.target_type_args) {
                        resolved_target_args.push_back(resolve_type(arg_ref));
                    }
                    self_target = &structure_instance(*base_target, std::move(resolved_target_args), call);
                }
                const auto resolved_assocs =
                    resolve_impl_assoc_types(impl_decl, &instance.binding, self_target, call);
                instance.binding.extra.emplace_back("Self", struct_type(*self_target));
                for (const auto& [aname, atype] : resolved_assocs) {
                    instance.binding.extra.emplace_back("Self::" + aname, atype);
                }
            }
        }
        if (!definition_probe || concept_probe_) {
            const auto bounds = declaration.all_type_bounds();
            for (std::size_t i = 0; i < tps.size() && i < bounds.size(); ++i) {
                if (!bounds[i] || arguments[i].kind != Kind::Struct || !arguments[i].structure) continue;
                const std::string ckey = resolve_concept_key(declaration.pos.file, bounds[i]->name, bounds[i]->pos);
                const ImplDecl* matched_impl = nullptr;
                if (const auto it = analysis_.concept_impls.find(std::pair{ckey, arguments[i].structure});
                    it != analysis_.concept_impls.end()) {
                    matched_impl = it->second;
                } else if (arguments[i].structure->type_argument) {
                    const auto base_it = analysis_.structures.find(
                        scoped_name(arguments[i].structure->decl->pos.file, arguments[i].structure->decl->name));
                    if (base_it != analysis_.structures.end()) {
                        if (const auto bit = analysis_.concept_impls.find(std::pair{ckey, &base_it->second});
                            bit != analysis_.concept_impls.end()) {
                            std::vector<Type> dummy_matched;
                            if (match_impl_type_args(*bit->second, *arguments[i].structure, dummy_matched)) {
                                matched_impl = bit->second;
                            }
                        }
                    }
                }
                if (!matched_impl) continue;
                std::vector<Type> matched_impl_args;
                std::optional<MethodTypeBinding> impl_ctx_binding;
                if (!matched_impl->type_parameters.empty()) {
                    if (!match_impl_type_args(*matched_impl, *arguments[i].structure, matched_impl_args)) continue;
                    impl_ctx_binding = make_type_binding(matched_impl->type_parameters, matched_impl_args);
                }
                const auto resolved_assocs = resolve_impl_assoc_types(
                    *matched_impl, impl_ctx_binding ? &*impl_ctx_binding : nullptr, arguments[i].structure, call);
                for (const auto& [aname, atype] : resolved_assocs) {
                    instance.binding.extra.emplace_back(tps[i].name + "::" + aname, atype);
                }
            }
        }
        bind_method_tree(fn, instance.binding);
        if (definition_probe) probe_body_ = &fn;
        analysis_.local_functions.push_back(&fn);
        {
            FunctionBodyContext context(*this, fn);
            collect_signature(fn);
            check_parameter_defaults(fn);
        }
        if (analysis_.inferred_results.contains(&fn)) infer_result(fn, call);
        else check_function_body(fn);
    } catch (const Diagnostic&) {
        instance.checking = false;
        instance.failed = true;
        if (probe_root_ && &declaration != probe_root_) probe_foreign_failure_ = true;
        throw;
    }
    instance.checking = false;
    return fn;
}

const Function& Checker::specialize_explicit_free(const Function& declaration,
                                                  const std::vector<TypeExpr>& type_args, Position call) {
    const auto tps = declaration.all_type_parameters();
    if (type_args.size() != tps.size()) {
        fail(call, "E_TYPE",
             "generic function `" + declaration.name + "` expects " + std::to_string(tps.size()) +
                 " type argument(s), got " + std::to_string(type_args.size()));
    }
    std::vector<Type> resolved;
    resolved.reserve(type_args.size());
    for (std::size_t i = 0; i < type_args.size(); ++i) {
        Type t = resolve_type(type_args[i], call);
        if (t.kind != Kind::Void && !storable_option_payload(t))
            fail(call, "E_TYPE", "a generic type argument must be a storable value type or void");
        require_type_bound(declaration, i, t, call);
        resolved.push_back(std::move(t));
    }
    return specialize_method(declaration, std::move(resolved), call);
}

const Function& Checker::specialize_quantity_function(const Function& declaration, const Expr& call,
                                                 const Scope& scope) {
    const auto tps = declaration.all_type_parameters();
    std::vector<Type> inferred_args;
    inferred_args.reserve(tps.size());
    for (std::size_t k = 0; k < tps.size(); ++k) {
        const std::string& tp = tps[k].name;
        const auto is_named_tp = [&](const TypeExpr& t) {
            return t.kind == TypeExpr::Kind::Named && t.base == tp;
        };
        const auto is_shared_tp_ref = [&](const TypeExpr& t) {
            return t.kind == TypeExpr::Kind::Ref && !t.is_mut && t.inner && is_named_tp(*t.inner);
        };
        const auto is_slice_tp = [&](const TypeExpr& t) {
            return t.kind == TypeExpr::Kind::Slice && t.inner && is_named_tp(*t.inner);
        };
        const auto param_it = std::ranges::find_if(declaration.params, [&](const Parameter& p) {
            return is_named_tp(p.type) || is_shared_tp_ref(p.type) || is_slice_tp(p.type);
        });
        if (param_it == declaration.params.end()) {
            fail(call.pos, "E_TYPE",
                 "cannot infer type parameter `" + tp + "` for `" + declaration.name +
                     "`; specify explicit type arguments with `::<...>`");
        }
        const std::size_t param_index = static_cast<std::size_t>(param_it - declaration.params.begin());
        const bool borrowed_param = is_shared_tp_ref(param_it->type);
        const bool slice_param = is_slice_tp(param_it->type);
        const Expr* sample_arg = nullptr;
        for (std::size_t i = 0; i < call.args.size(); ++i) {
            if (i < call.argument_labels.size() && !call.argument_labels[i].name.empty()) {
                if (call.argument_labels[i].name == param_it->name) {
                    sample_arg = &call.args[i];
                    break;
                }
            } else if (i == param_index) {
                sample_arg = &call.args[i];
                break;
            }
        }
        if (!sample_arg)
            fail(call.pos, "E_TYPE", "missing argument for `" + param_it->name + "` to infer `" + tp + "`");
        Type inferred;
        if (slice_param) {
            const bool want_mut = param_it->type.is_mutable_slice();
            const Type expect_slice = slice_type(simple_type(Kind::Void), want_mut);
            if ((sample_arg->kind == Expr::Kind::Unary &&
                 (sample_arg->text == "&" || sample_arg->text == "&mut") && !sample_arg->args.empty())) {
                const Expr& inner = sample_arg->args.front();
                const Expr& base = (inner.kind == Expr::Kind::Index && inner.args.size() == 2 &&
                                    inner.args[1].kind == Expr::Kind::Range)
                    ? inner.args[0] : inner;
                const Type raw = base.kind == Expr::Kind::Name && shared_structure_place(base, scope)
                    ? check_name(base, scope, true) : check_expr(base, scope);
                const Type& raw_val = raw.referent();
                if (raw_val.kind == Kind::Array && raw_val.element) {
                    inferred = *raw_val.element;
                } else if (raw_val.kind == Kind::Slice && raw_val.element) {
                    inferred = *raw_val.element;
                } else if (raw_val.kind == Kind::Struct && raw_val.structure && raw_val.structure->vector_element()) {
                    inferred = *raw_val.structure->vector_element();
                } else {
                    inferred = check_expected(*sample_arg, scope, expect_slice);
                    if (inferred.kind == Kind::Slice && inferred.element) inferred = *inferred.element;
                }
            } else {
                const Type raw = check_expr(*sample_arg, scope);
                inferred = (raw.kind == Kind::Slice && raw.element) ? *raw.element : raw;
            }
        } else {
            inferred = borrowed_param ? check_shared_structure_argument(*sample_arg, scope)
                                      : check_expr(*sample_arg, scope);
            if (borrowed_param) inferred = strip_borrow(std::move(inferred));
        }
        inferred = materialize_default(inferred, sample_arg->pos);
        if (inferred.kind != Kind::Void && !storable_option_payload(inferred))
            fail(sample_arg->pos, "E_TYPE", "a generic type argument must be a storable value type or void");
        require_type_bound(declaration, k, inferred, sample_arg->pos);
        inferred_args.push_back(std::move(inferred));
    }
    return specialize_method(declaration, std::move(inferred_args), call.pos);
}

const Function& Checker::specialize_callback_method(const Function& declaration, const Expr& call, const Scope& scope) {
    ExprInfo layout;
    bind_arguments(call, declaration, "." + call.text, 0, layout, false);
    const auto callback = std::ranges::find_if(declaration.params, [&](const Parameter& parameter) {
        return parameter.type.kind == TypeExpr::Kind::Named &&
               parameter.type.base == declaration.type_parameter->name;
    });
    const auto slot = static_cast<std::size_t>(callback - declaration.params.begin());
    for (std::size_t i = 1; i < call.args.size(); ++i) {
        if (layout.argument_slot(i) != slot) continue;
        return specialize_method(declaration, strip_borrow(check_callback_argument(call.args[i], scope, &declaration)), call.pos);
    }
    fail(call.pos, "E_TYPE", "a Fn callback argument must be supplied explicitly");
}


} // namespace salus::engine_detail
