#include "engine_checker.hpp"
#include <algorithm>
#include <unordered_map>

namespace salus::engine_detail {

Type Checker::check_result_constructor(const Expr& e, const Scope& scope, const Type* expect, const std::string& path) {
    require_positional(e, path);
    if (!expect || !is_checked_result(*expect))
        fail(e.pos, "E_TYPE", "Result construction needs an expected Result type");
    const bool success = path == "Ok" || path == "Result::Ok";
    if (success && (unresolved_result(*expect) ||
        (is_unit_result(*expect) && e.args.size() == 1 &&
         (e.args.front().kind == Expr::Kind::Unit || analysis_.inferred_results.contains(current_function_))))) {
        if (e.args.size() > 1) require_arity(e, path, 1, e.args.size());
        const Position at = e.args.empty() ? e.pos : e.args.front().pos;
        const Type payload = e.args.empty() ? void_type() : check_expr(e.args.front(), scope);
        require_storable_text(payload, at);
        if (payload.kind == Kind::Never) {
            ExprInfo info;
            info.type = payload;
            info.unit_result_argument = true;
            return record(e, std::move(info));
        }
        if (unresolved_result(*expect)) finish_result(materialize_default(payload, at), at);
        else require_signature_type(void_type(), payload, at, "Result success value");
        ExprInfo info;
        info.type = *expect;
        info.variant = &expect->structure->variants.front();
        if (infer_ctx_ && contains_infer_var(info.type)) {
            infer_ctx_->variant_owners.emplace(info.variant, expect->structure);
        }
        info.unit_result_argument = payload.kind == Kind::Void && !e.args.empty();
        if (payload.kind != Kind::Void) info.field_indices.push_back(0);
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }
    const auto form = lookup_variant(*expect->structure, path, e.pos).decl->form;
    return check_variant(e, scope, *expect->structure, form);
}

Type Checker::check_some(const Expr& e, const Scope& scope, const Type* expect, const std::string& path) {
    require_positional(e, path);
    require_arity(e, path, 1, e.args.size());
    if (expect && is_option(*expect))
        return check_variant(e, scope, *expect->structure, VariantForm::Tuple);
    const Expr& arg = e.args.front();
    const Type payload = check_expr(arg, scope);
    require_storable_text(payload, arg.pos);
    const StructInfo& owner = option_type(payload, arg.pos);
    ExprInfo info;
    info.type = struct_type(owner);
    info.variant = &owner.variants.front();
    if (infer_ctx_ && contains_infer_var(info.type)) {
        infer_ctx_->variant_owners.emplace(info.variant, &owner);
    }
    info.field_indices.push_back(0);
    note_drops(info.type, e.pos);
    return record(e, std::move(info));
}

void Checker::check_fn_ptr_call_args(const Expr& e, const Scope& scope, const FnPtrSig& sig,
                                     std::size_t arg_offset, ExprInfo& info) {
    if (in_phi_map_)
        fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call indirect function pointers [CL-72]");
    if (in_contract_)
        fail(e.pos, "E_TYPE", "a contract predicate cannot call an indirect function pointer");
    require_positional(e, "fn pointer");
    const std::size_t supplied = e.args.size() - arg_offset;
    require_arity(e, "fn pointer", sig.params.size(), supplied);
    struct BorrowedPlace {
        const BindingType* root;
        std::vector<std::string> path;
        bool exclusive;
    };
    auto extract_field_path = [](const Expr& place) {
        std::vector<std::string> segments;
        const Expr* cur = &place;
        while ((cur->kind == Expr::Kind::Field || (cur->kind == Expr::Kind::Unary && cur->text == "*")) &&
               !cur->args.empty()) {
            if (cur->kind == Expr::Kind::Field) segments.push_back(cur->text);
            cur = &cur->args.front();
        }
        std::reverse(segments.begin(), segments.end());
        return std::pair{cur, std::move(segments)};
    };
    auto paths_overlap = [](const std::vector<std::string>& a, const std::vector<std::string>& b) {
        const std::size_t n = std::min(a.size(), b.size());
        for (std::size_t k = 0; k < n; ++k) {
            if (a[k] != b[k]) return false;
        }
        return true;
    };
    std::vector<BorrowedPlace> borrowed_places;
    for (std::size_t i = 0; i < supplied; ++i) {
        const Expr& arg = e.args[arg_offset + i];
        const Type expected = resolve_type_vars(sig.params[i]);
        const Type t = expected.referent().kind == Kind::Closure ? check_callback_argument(arg, scope) :
            expected.kind == Kind::Slice ? check_expected(arg, scope, expected) :
            expected.is_exclusive_borrow() ? check_exclusive_structure_argument(arg, scope) :
            expected.is_borrowed_value() ? check_shared_structure_argument(arg, scope) :
            expected.is_cell_ref() ? check_cell_reference(arg, scope)
                                   : check_expected(arg, scope, expected);
        if (expected.is_exclusive_borrow()) {
            info.exclusive_structure_args.resize(e.args.size());
            info.exclusive_structure_args[arg_offset + i] = true;
        }
        if (expected.is_borrowed_value()) {
            const Expr& stripped = (cell_address(arg) || is_mut_borrow(arg)) ? arg.args.front() : arg;
            const Expr& place = (stripped.kind == Expr::Kind::Index && stripped.args.size() == 2 &&
                                 stripped.args[1].kind == Expr::Kind::Range)
                ? stripped.args[0] : stripped;
            const auto [root_ptr, field_path] = extract_field_path(place);
            if (root_ptr->kind == Expr::Kind::Name) {
                if (const auto* root_binding = scope.find(root_ptr->text)) {
                    for (const auto& prev : borrowed_places) {
                        if (prev.root == root_binding && paths_overlap(prev.path, field_path) &&
                            (prev.exclusive || expected.is_exclusive_borrow())) {
                            fail(arg.pos, "E_BORROW",
                                 "cannot borrow `" + root_ptr->text +
                                     "` as mutable while it is already borrowed in the same call");
                        }
                    }
                    borrowed_places.push_back({root_binding, field_path, expected.is_exclusive_borrow()});
                }
            }
        }
        require_signature_type(expected, t, arg.pos,
                               "argument " + std::to_string(i + 1) + " of `fn(...)`");
        if (!t.text_loans.empty() && !expected.is_str_ref())
            fail(arg.pos, "E_BORROW", "a borrowed string can only be passed to a `str` parameter");
    }
    const Type ret = resolve_type_vars(sig.result);
    if (ret.is_borrowed_value()) {
        bool any_borrowed = false;
        bool all_param = true;
        for (std::size_t i = 0; i < supplied; ++i) {
            if (sig.params[i].is_borrowed_value()) {
                any_borrowed = true;
                const auto it = analysis_.exprs.find(&e.args[arg_offset + i]);
                if (it == analysis_.exprs.end() || (!it->second.param_borrow && it->second.type.kind != Kind::Never)) {
                    all_param = false;
                }
            }
        }
        info.param_borrow = any_borrowed && all_param;
    }
}

Type Checker::check_call(const Expr& e, const Scope& scope, const Type* expect) {
    if (e.closure_invocation) {
        const auto& closure = check_closure(e, scope);
        return check_user_call(e, closure.body, "closure", scope, &closure);
    }
    if (e.indirect_call) {
        const Type callee_t = resolve_type_vars(check_expr(e.args[0], scope));
        if (callee_t.kind == Kind::Never) return record(e, callee_t);
        if (callee_t.kind != Kind::FnPtr || !callee_t.fn_sig) {
            fail(e.args[0].pos, "E_TYPE",
                 "cannot call value of type `" + display_type(callee_t) + "`; expected a function or `fn(...)` pointer");
        }
        ExprInfo info;
        info.indirect_call = true;
        check_fn_ptr_call_args(e, scope, *callee_t.fn_sig, 1, info);
        info.type = resolve_type_vars(callee_t.fn_sig->result);
        return record(e, std::move(info));
    }
    const std::string path = compact(e.text);
    capture_contextual_none(e, scope);
    if (const auto* local = scope.find(path); local && local->referent().closure) {
        const ClosureInfo* cl = local->referent().closure;
        if (in_contract_ && cl->access != CaptureAccess::Read && predicate_outer_->find(path) == local)
            fail(e.pos, "E_TYPE", "a contract or assert cannot call a FnMut or FnOnce closure");
        return check_user_call(e, cl->body, path, scope, cl);
    }
    if (const auto* local = scope.find(path); local && local->referent().kind == Kind::FnPtr && local->referent().fn_sig) {
        ExprInfo info;
        info.indirect_call = true;
        check_fn_ptr_call_args(e, scope, *local->referent().fn_sig, 0, info);
        info.type = resolve_type_vars(local->referent().fn_sig->result);
        return record(e, std::move(info));
    }
    if (local_functions_)
        if (const auto* local = local_functions_->find(path))
            return check_user_call(e, **local, path, scope);
    if (e.text.find("::") == e.text.rfind("::") && named_constant(e))
        fail(e.pos, "E_NAME", "`" + e.text + "` is a constant and cannot be called");
    if (const auto* range = bounded_range_owner(path, e.pos))
        return check_bounded_range_constructor(e, path, scope, *range);
    if (const auto ext_it = extern_functions_.find(path); ext_it != extern_functions_.end()) {
        if (in_phi_map_) {
            fail(e.pos, "E_PHI",
                 "Phi.map closure must be pure and cannot call extern \"C\" function `" + path + "` [CL-72]");
        }
        if (in_contract_) {
            fail(e.pos, "E_TYPE", "a contract predicate cannot call extern \"C\" function `" + path + "`");
        }
        if (unsafe_depth_ == 0) {
            fail(e.pos, "E_TYPE",
                 "extern \"C\" function `" + path + "` can only be called inside a #[safety(\"...\")] unsafe block");
        }
        const Signature& sig = ext_it->second;
        require_arity(e, path, sig.params.size(), e.args.size());
        ExprInfo info;
        struct BorrowedPlace {
            const BindingType* root;
            std::vector<std::string> path;
            bool exclusive;
        };
        auto extract_field_path = [](const Expr& place) {
            std::vector<std::string> segments;
            const Expr* cur = &place;
            while (cur->kind == Expr::Kind::Field && !cur->args.empty()) {
                segments.push_back(cur->text);
                cur = &cur->args.front();
            }
            std::reverse(segments.begin(), segments.end());
            return std::pair{cur, std::move(segments)};
        };
        auto paths_overlap = [](const std::vector<std::string>& a, const std::vector<std::string>& b) {
            const std::size_t n = std::min(a.size(), b.size());
            for (std::size_t k = 0; k < n; ++k) {
                if (a[k] != b[k]) return false;
            }
            return true;
        };
        std::vector<BorrowedPlace> borrowed_places;
        for (std::size_t i = 0; i < sig.params.size(); ++i) {
            const Type& expected = sig.params[i];
            const Type actual = expected.is_exclusive_borrow() ? check_exclusive_structure_argument(e.args[i], scope) :
                                expected.is_borrowed_value() ? check_shared_structure_argument(e.args[i], scope) :
                                                               check_expected(e.args[i], scope, expected);
            if (expected.is_exclusive_borrow()) {
                info.exclusive_structure_args.resize(e.args.size());
                info.exclusive_structure_args[i] = true;
            }
            if (expected.is_borrowed_value()) {
                const Expr& place = (cell_address(e.args[i]) || is_mut_borrow(e.args[i]))
                    ? e.args[i].args.front()
                    : e.args[i];
                const auto [root_ptr, field_path] = extract_field_path(place);
                if (root_ptr->kind == Expr::Kind::Name) {
                    if (const auto* root_binding = scope.find(root_ptr->text)) {
                        for (const auto& prev : borrowed_places) {
                            if (prev.root == root_binding && paths_overlap(prev.path, field_path) &&
                                (prev.exclusive || expected.is_exclusive_borrow())) {
                                fail(e.args[i].pos, "E_BORROW",
                                     "cannot borrow `" + root_ptr->text +
                                         "` as mutable while it is already borrowed in the same call");
                            }
                        }
                        borrowed_places.push_back({root_binding, field_path, expected.is_exclusive_borrow()});
                    }
                }
            }
            require_assignable(expected, actual, e.args[i].pos,
                               "argument " + std::to_string(i + 1) + " of extern `" + path + "`");
        }
        if (current_function_) ffi_effects_.insert(current_function_);
        info.type = sig.result;
        info.extern_callee = path;
        return record(e, std::move(info));
    }
    if (const Function* associated = associated_callee(path, e.pos)) {
        if ((checking_constant_value_ || (current_function_ && current_function_->is_constexpr)) &&
            associated->type_parameter) {
            fail(e.pos, "E_TYPE", "a compile-time scalar expression can only call a visible constexpr fn");
        }
        return check_user_call(e, *associated, path, scope);
    }
    const auto* owner = enum_owner(path, e.pos, e.path_generic.get());
    if (checking_constant_value_ || (current_function_ && current_function_->is_constexpr)) {
        if (const Function* imported = module_callee(e, path, owner)) {
            if (imported->type_parameter) {
                fail(e.pos, "E_TYPE",
                     imported->is_constexpr ? "constexpr fn does not support type parameters"
                                            : "a constant expression can only call a visible constexpr fn");
            }
            return check_user_call(e, *imported, path, scope);
        }
        const auto local = analysis_.functions.find(scoped_name(e.pos.file, path));
        if (!owner && local != analysis_.functions.end() && local->second->associated_type.empty()) {
            if (local->second->type_parameter) {
                fail(e.pos, "E_TYPE",
                     local->second->is_constexpr ? "constexpr fn does not support type parameters"
                                                 : "a constant expression can only call a visible constexpr fn");
            }
            return check_user_call(e, *local->second, path, scope);
        }
        fail(e.pos, "E_TYPE", "a compile-time scalar expression can only call a visible constexpr fn");
    }
    if (owner && owner->variant_indices.contains(variant_name(path)))
        return check_variant(e, scope, *owner, VariantForm::Tuple);
    if (!owner && (path == "Result::Ok" || path == "Result::Err") &&
        !imported_module("Result", path, e.pos))
        return check_result_constructor(e, scope, expect, path);
    if (!owner && path == "Option::Some" && !imported_module("Option", path, e.pos))
        return check_some(e, scope, expect, path);
    ExprInfo info;

    if (builtin_duration_constructor(e))
        return check_duration_conversion(e, path, scope);

    const auto check_wrapper_new = [&](std::string_view type_name, Builtin builtin_kind,
                                     bool (*match_expect)(const Type&),
                                     const Type& (*extract_expect)(const Type&),
                                     const StructInfo& (Checker::*make_type)(const Type&, Position) const,
                                     bool pure_banned) -> std::optional<Type> {
        const std::string plain = std::string(type_name) + "::new";
        const bool is_explicit = e.path_generic && e.path_generic->base == type_name &&
                                 e.path_generic->rest == "::new";
        if (owner || (!is_explicit && path != plain) || imported_module(std::string(type_name), path, e.pos))
            return std::nullopt;
        if (pure_banned) {
            if (in_phi_map_)
                fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot create " + std::string(type_name) + " [CL-72]");
            if (in_contract_)
                fail(e.pos, "E_TYPE", "a contract predicate cannot create " + std::string(type_name));
        }
        require_arity(e, path, 1, e.args.size());
        const Expr& arg = e.args.front();
        std::optional<Type> explicit_type;
        if (is_explicit) {
            if (e.path_generic->args.size() != 1)
                fail(e.pos, "E_TYPE", std::string(type_name) + " expects one type argument");
            explicit_type = resolve_type(e.path_generic->args[0], e.pos);
        }
        const Type* expected = explicit_type ? &*explicit_type
            : (expect && match_expect(*expect)) ? &extract_expect(*expect) : nullptr;
        const Type actual = expected ? check_expected(arg, scope, *expected) : check_expr(arg, scope);
        if (actual.kind == Kind::Never) return record(e, actual);
        if (actual.is_borrowed_value())
            fail(arg.pos, "E_BORROW", std::string(type_name) + "::new needs an owned value");
        if (expected) require_signature_type(*expected, actual, arg.pos, std::string(type_name) + " payload");
        require_storable_text(actual, arg.pos);
        const Type& payload = expected ? *expected : actual;
        info.builtin = builtin_kind;
        info.type = struct_type((this->*make_type)(payload, arg.pos));
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    };
    const auto arc_expected_payload = [](const Type& t) -> const Type& { return t.structure->fields.front(); };
    if (const auto res = check_wrapper_new("Arc", Builtin::ArcNew, &is_arc, arc_expected_payload, &Checker::arc_type, false))
        return *res;
    if (const auto res = check_wrapper_new("Mutex", Builtin::MutexNew, &is_mutex, &sync_payload, &Checker::mutex_type, true))
        return *res;
    if (const auto res = check_wrapper_new("RwLock", Builtin::RwLockNew, &is_rwlock, &sync_payload, &Checker::rwlock_type, true))
        return *res;
    const auto is_user_type_declared = [&](std::string_view type_name) {
        const std::string name_str(type_name);
        if (local_types_ && local_types_->find(name_str) != nullptr) return true;
        if (analysis_.structures.contains(scoped_name(e.pos.file, name_str))) return true;
        return selected_type(name_str, e.pos) != nullptr;
    };
    if (!is_user_type_declared("Box")) {
        if (const auto res = check_wrapper_new("Box", Builtin::BoxNew, &is_box, arc_expected_payload, &Checker::box_type, false))
            return *res;
    }
    const bool is_secret_explicit = !owner && e.path_generic &&
        e.path_generic->base == "Secret" && e.path_generic->rest == "::new" &&
        !imported_module("Secret", path, e.pos) && !is_user_type_declared("Secret");
    if ((is_secret_explicit || (path == "Secret::new" && !owner && !imported_module("Secret", path, e.pos) &&
                                !is_user_type_declared("Secret")))) {
        if (in_phi_map_)
            fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot create Secret [CL-72]");
        if (in_contract_)
            fail(e.pos, "E_TYPE", "a contract predicate cannot create Secret");
        require_arity(e, path, 1, e.args.size());
        const Expr& arg = e.args.front();
        std::optional<Type> explicit_t;
        if (is_secret_explicit) {
            if (e.path_generic->args.size() != 1)
                fail(e.pos, "E_TYPE", "Secret expects one type argument");
            const TypeExpr& aexpr = e.path_generic->args[0];
            Type inner = ((aexpr.kind == TypeExpr::Kind::Named && aexpr.base == "str") || aexpr.is_str_ref())
                ? simple_type(Kind::Text)
                : resolve_type(aexpr, e.pos);
            if (inner.is_owned_text()) inner = simple_type(Kind::Text);
            if (!is_allowed_secret_payload(inner)) {
                fail(e.pos, "E_TYPE",
                     "Secret<T> supports str, Bytes, integer scalars, and [u8; N], got `" + type_text(inner) + "`");
            }
            explicit_t = std::move(inner);
        }
        std::optional<Type> expected_inner;
        if (explicit_t) {
            expected_inner = *explicit_t;
        } else if (expect && expect->kind == Kind::Secret) {
            expected_inner = secret_inner(*expect);
        }
        Type actual = expected_inner ? check_expected(arg, scope, *expected_inner) : check_expr(arg, scope);
        actual = materialize_default(actual, arg.pos);
        if (actual.kind == Kind::Never) return record(e, actual);
        if (actual.is_borrowed_value())
            fail(arg.pos, "E_BORROW", "Secret::new needs an owned value or str");
        if (is_protected(actual)) {
            fail(arg.pos, "E_PHI", "Secret::new cannot wrap protected `" + type_text(actual) + "` [CL-43]");
        }
        if (expected_inner) {
            require_assignable(*expected_inner, actual, arg.pos, "Secret payload");
        }
        Type payload = expected_inner ? *expected_inner : actual;
        if (payload.is_owned_text() || payload.is_str_ref()) payload = simple_type(Kind::Text);
        if (!is_allowed_secret_payload(payload)) {
            fail(arg.pos, "E_TYPE",
                 "Secret<T> supports str, Bytes, integer scalars, and [u8; N], got `" + type_text(payload) + "`");
        }
        info.builtin = Builtin::SecretNew;
        info.type = secret_type(std::move(payload));
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }
    if (!owner && !imported_module("PatientId", path, e.pos) && !is_user_type_declared("PatientId")) {
        if (path == "PatientId::new") {
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot call `PatientId::new`");
            require_arity(e, path, 1, e.args.size());
            const Type actual = check_expected(e.args[0], scope, simple_type(Kind::Text));
            if (actual.kind == Kind::Never) return record(e, actual);
            require_assignable(simple_type(Kind::Text), actual, e.args[0].pos, "argument of `PatientId::new`");
            info.builtin = Builtin::PatientIdNew;
            info.type = simple_type(Kind::PatientId);
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        if (path == "PatientId::from_phi") {
            if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot call `PatientId::from_phi`");
            require_arity(e, path, 1, e.args.size());
            const Type actual = check_shared_structure_argument(e.args[0], scope);
            if (actual.kind == Kind::Never) return record(e, actual);
            const Type expected_phi = ref_type(simple_type(Kind::Phi), Mutability::Shared);
            require_assignable(expected_phi, actual, e.args[0].pos, "argument of `PatientId::from_phi`");
            info.builtin = Builtin::PatientIdFromPhi;
            info.type = simple_type(Kind::PatientId);
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
    }
    if (!owner && !imported_module("Phi", path, e.pos)) {
        const bool is_agg_count = path == "Phi::aggregate_count" ||
            (e.path_generic && e.path_generic->base == "Phi" && e.path_generic->rest == "::aggregate_count");
        const bool is_agg_sum = path == "Phi::aggregate_sum_i32";
        if (is_agg_count || is_agg_sum) {
            if (in_phi_map_)
                fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call `" + path + "` [CL-72]");
            if (in_contract_)
                fail(e.pos, "E_TYPE", "a contract predicate cannot call `" + path + "`");
            require_arity(e, path, 2, e.args.size());
            std::optional<Type> explicit_elem;
            if (is_agg_count && e.path_generic) {
                if (e.path_generic->args.size() != 1)
                    fail(e.pos, "E_TYPE", "`Phi::aggregate_count` expects one type argument");
                explicit_elem = resolve_type(e.path_generic->args[0], e.pos);
            }
            const Expr& slice_arg = e.args[0];
            std::optional<Type> slice_expect;
            if (is_agg_sum) {
                slice_expect = slice_type(phi_type(simple_type(Kind::Int32)), false);
            } else if (explicit_elem) {
                slice_expect = slice_type(phi_type(*explicit_elem), false);
            }
            const Type cohort = slice_expect ? check_expected(slice_arg, scope, *slice_expect)
                                             : check_expr(slice_arg, scope);
            const Type i32_t = simple_type(Kind::Int32);
            const Type min_t = check_expected(e.args[1], scope, i32_t);
            if (cohort.kind == Kind::Never || min_t.kind == Kind::Never) return record(e, simple_type(Kind::Never));
            if (cohort.kind != Kind::Slice || !cohort.element || cohort.element->kind != Kind::Phi) {
                fail(slice_arg.pos, "E_TYPE",
                     "`" + path + "` requires a `&[Phi<T>]` slice argument, got `" + display_type(cohort) + "`");
            }
            if (is_agg_sum) {
                const Type inner = phi_inner(*cohort.element);
                if (inner.kind != Kind::Int32 || inner.quantity) {
                    fail(slice_arg.pos, "E_TYPE",
                         "`Phi::aggregate_sum_i32` requires `&[Phi<i32>]`, got `" + display_type(cohort) + "`");
                }
            } else if (explicit_elem) {
                require_assignable(phi_type(*explicit_elem), *cohort.element, slice_arg.pos,
                                   "slice element of `Phi::aggregate_count`");
            }
            require_assignable(i32_t, min_t, e.args[1].pos, "minimum cohort size of `" + path + "`");
            info.builtin = is_agg_sum ? Builtin::PhiAggregateSumI32 : Builtin::PhiAggregateCount;
            info.type = struct_type(option_type(i32_t, e.pos));
            return record(e, std::move(info));
        }
    }

    if (path == "u8::try_from" && !imported_module("u8", path, e.pos)) {
        require_arity(e, path, 1, e.args.size());
        const auto input = simple_type(Kind::Int32);
        require_assignable(input, check_expected(e.args[0], scope, input), e.args[0].pos, path);
        info.type = checked_result_type(true);
        info.builtin = Builtin::TryFromU8;
        return record(e, std::move(info));
    }

    if (path == "assert") {
        if (in_phi_map_) {
            fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot invoke `assert` [CL-72]");
        }
        require_arity(e, path, 1, e.args.size());
        check_predicate(e.args[0], scope);
        if (current_function_) assertion_effects_.insert(current_function_);
        info.builtin = Builtin::Assert;
        const Expr& test = e.args.front();
        info.type = test.kind == Expr::Kind::Boolean && test.text == "false" ? simple_type(Kind::Never) : void_type();
        return record(e, std::move(info));
    }
    if (path == "io::println" || path == "log::info" || path == "trace::audit") {
        require_arity(e, path, 1, e.args.size());
        const Type t = check_expr(e.args[0], scope);
        require_value(t, e.args[0].pos, "`" + path + "`");
        if (is_protected(t)) {
            fail(e.args[0].pos, "E_PHI",
                 "`" + path + "` would output protected " + type_text(t) +
                     "; remove the protected value from the output");
        }
        if (path == "trace::audit") {
            require_assignable(simple_type(Kind::Text), t, e.args[0].pos, "audit event label");
            info.builtin = Builtin::TraceAudit;
        } else {
            require_displayable(t, e.args[0].pos, "`" + path + "`");
            info.builtin = path == "io::println" ? Builtin::Println : Builtin::LogInfo;
        }
        if (in_phi_map_) fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot write output [CL-72]");
        if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot write output");
        writes_output_.insert(current_function_);
        info.type = void_type();
        return record(e, std::move(info));
    }

    if (path == "dev::breakpoint_if" || path == "dev::trace") {
        require_arity(e, path, 1, e.args.size());
        if (in_phi_map_) fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call `" + path + "` [CL-72]");
        if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot call `" + path + "`");
        const bool allowed = in_test_context(e.pos.file);
        if (!allowed) {
            fail(e.pos, "E_PROFILE",
                 "`" + path + "` is only allowed in `#[test]` functions or dev/test modules; remove development hooks from product modules");
        }
        if (path == "dev::breakpoint_if") {
            const Type t = check_expected(e.args[0], scope, simple_type(Kind::Bool));
            require_assignable(simple_type(Kind::Bool), t, e.args[0].pos, "condition of `dev::breakpoint_if`");
            info.builtin = Builtin::DevBreakpointIf;
        } else {
            const Type t = check_expr(e.args[0], scope);
            require_value(t, e.args[0].pos, "`dev::trace`");
            if (is_protected(t)) {
                fail(e.args[0].pos, "E_PHI",
                     "`dev::trace` would output protected " + type_text(t) +
                         "; remove the protected value from the trace");
            }
            require_assignable(simple_type(Kind::Text), t, e.args[0].pos, "message of `dev::trace`");
            info.builtin = Builtin::DevTrace;
        }
        if (current_function_) debug_hook_effects_.insert(current_function_);
        info.type = void_type();
        return record(e, std::move(info));
    }

    if (path == "task::supervise") {
        require_arity(e, path, 4, e.args.size());
        if (immediate_ != &e) {
            fail(e.pos, "E_TYPE",
                 "`task::supervise(...)` must be awaited directly in an async function: write "
                 "`task::supervise(max_restarts, within_ticks, child(...), on_failure).await`");
        }
        require_task_context(e.pos, "`task::supervise`");
        const Type i32 = simple_type(Kind::Int32);
        const Type max_t = check_expected(e.args[0], scope, i32);
        require_assignable(i32, max_t, e.args[0].pos, "max_restarts of `task::supervise`");
        const Type win_t = check_expected(e.args[1], scope, i32);
        require_assignable(i32, win_t, e.args[1].pos, "within_ticks of `task::supervise`");

        const Expr& child = e.args[2];
        if (child.kind != Expr::Kind::Call) {
            fail(child.pos, "E_TYPE",
                 "`task::supervise` needs a direct call of an async function returning void as its 3rd argument");
        }
        check_operand(child, scope);
        const ExprInfo& child_info = analysis_.exprs.at(&child);
        if (!child_info.callee || !child_info.callee->is_async) {
            fail(child.pos, "E_TYPE",
                 "`task::supervise` child must be an async function; `" + compact(child.text) + "` is not async");
        }
        const Signature& child_sig = analysis_.signatures.at(child_info.callee);
        if (child_sig.result.kind != Kind::Void) {
            fail(child.pos, "E_TYPE",
                 "a supervised child task must return void, but `" + child_info.callee->name + "` returns " +
                     type_text(child_sig.result));
        }
        for (std::size_t idx = 0; idx < child_sig.params.size(); ++idx) {
            const Type& pt = child_sig.params[idx];
            if (is_protected(pt)) {
                fail(child.pos, "E_PHI",
                     "cannot pass protected " + type_text(pt) +
                         " to a supervised child task; protected data could leak via supervisor panic recovery [CL-72]");
            }
            if (is_owned(pt) && !is_arc(pt)) {
                fail(child.pos, "E_MOVE",
                     "cannot pass move-only " + type_text(pt) +
                         " to a supervised child task; supervised tasks must be restartable with copyable arguments");
            }
            if (!is_send_type(pt)) {
                const std::string ty = pt.is_str_ref() ? "&str" : type_text(pt);
                fail(child.pos, "E_TYPE",
                     "cannot send non-Send type `" + ty + "` to a supervised child task");
            }
        }
        note_call(*child_info.callee, child.pos, "supervised child task");
        supervised_children_.push_back({child.pos, child_info.callee, child_info.callee->name});

        const Expr& handler = e.args[3];
        if (handler.kind != Expr::Kind::Name) {
            fail(handler.pos, "E_TYPE",
                 "`task::supervise` 4th argument must be a failure handler function name `fn(i32)`");
        }
        const Function* on_fail = module_callee(handler, handler.text, nullptr);
        if (!on_fail) {
            auto fit = analysis_.functions.find(scoped_name(handler.pos.file, handler.text));
            if (fit != analysis_.functions.end() && fit->second->associated_type.empty()) on_fail = fit->second;
        }
        if (!on_fail || on_fail->is_async) {
            fail(handler.pos, "E_TYPE",
                 "`task::supervise` failure handler must be a synchronous function `fn(i32)`");
        }
        if (on_fail->type_parameter) {
            fail(handler.pos, "E_TYPE",
                 "`task::supervise` failure handler cannot be a generic function; provide a non-generic `fn(i32)`");
        }
        const Signature& fail_sig = analysis_.signatures.at(on_fail);
        if (fail_sig.params.size() != 1 || fail_sig.params[0].kind != Kind::Int32 || fail_sig.params[0].quantity ||
            fail_sig.result.kind != Kind::Void) {
            fail(handler.pos, "E_TYPE",
                 "`task::supervise` failure handler must have signature `fn(i32)` returning void");
        }
        note_call(*on_fail, handler.pos, "supervisor failure handler");
        supervised_children_.push_back({handler.pos, on_fail, on_fail->name});
        note_task_effect();
        ExprInfo handler_info;
        handler_info.type = void_type();
        record(handler, std::move(handler_info));

        info.builtin = Builtin::TaskSupervise;
        info.callee = child_info.callee;
        info.secondary_callee = on_fail;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }

    const bool is_chan_fn_explicit = e.path_generic &&
        e.path_generic->base == "channel::bounded" && e.path_generic->rest.empty();
    const bool is_chan_ty_explicit = e.path_generic &&
        e.path_generic->base == "Channel" && e.path_generic->rest == "::bounded";
    if (!owner && (path == "channel::bounded" || path == "Channel::bounded" || is_chan_fn_explicit || is_chan_ty_explicit) &&
        !imported_module(path.starts_with("channel") ? "channel" : "Channel", path, e.pos)) {
        require_arity(e, path, 1, e.args.size());
        const Type i32 = simple_type(Kind::Int32);
        const Type t = check_expected(e.args[0], scope, i32);
        require_assignable(i32, t, e.args[0].pos, "capacity of `channel::bounded`");
        // 용량의 유효성은 평가할 때 검사한다.
        if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot create a channel");
        Type element = simple_type(Kind::Int32);
        if (is_chan_fn_explicit || is_chan_ty_explicit) {
            if (e.path_generic->args.size() != 1)
                fail(e.pos, "E_TYPE", "`Channel` needs its element type; write Channel<i32>");
            element = resolve_type(e.path_generic->args[0], e.pos);
        } else if (expect && expect->kind == Kind::Channel) {
            element = channel_element(*expect);
        }
        if (!is_storable_element(element))
            fail(e.pos, "E_TYPE", "unsupported channel element type `" + type_text(element) + "`");
        note_task_effect();
        info.builtin = Builtin::ChannelBounded;
        info.type = channel_type(std::move(element));
        return record(e, std::move(info));
    }

    if (path == "time::sleep_until") {
        require_arity(e, path, 1, e.args.size());
        if (immediate_ != &e) {
            fail(e.pos, "E_TYPE",
                 "`time::sleep_until(...)` must be awaited directly in an async function: write "
                 "`time::sleep_until(deadline).await`; a sleep is not a value and cannot be stored, "
                 "passed or spawned");
        }
        if (in_contract_) fail(e.pos, "E_TYPE", "a contract or assert predicate cannot sleep");
        const Type i32 = simple_type(Kind::Int32);
        const Type t = check_expected(e.args[0], scope, i32);
        require_assignable(i32, t, e.args[0].pos, "deadline of `time::sleep_until`");
        // 음수 마감 시각은 평가할 때 보고한다.
        note_task_effect();
        info.builtin = Builtin::SleepUntil;
        info.type = void_type();
        return record(e, std::move(info));
    }

    if (path == "time::now") {
        require_arity(e, path, 0, e.args.size());
        // 시계 읽기는 절대 일시 중단하지 않지만 스케줄러를 관찰한다.
        if (in_contract_) {
            fail(e.pos, "E_TYPE",
                 "a contract or assert predicate cannot read the clock with `time::now()`");
        }
        note_task_effect();
        info.builtin = Builtin::ClockNow;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }

    if (path == "io::read_line") {
        require_arity(e, path, 0, e.args.size());
        if (in_contract_) {
            fail(e.pos, "E_TYPE",
                 "a contract or assert predicate cannot read input with `io::read_line()`");
        }
        reads_input_.insert(current_function_);
        info.builtin = Builtin::ReadLine;
        info.type = simple_type(Kind::Text);
        return record(e, std::move(info));
    }

    if (auto live = check_live_call(e, path, scope)) return *live;
    if (text_observer(path)) {
        return check_text_call(e, path, scope);
    }

    if (path == "AtomicI32::new") {
        require_arity(e, path, 1, e.args.size());
        const Type i32 = simple_type(Kind::Int32);
        const Type t = check_expected(e.args[0], scope, i32);
        require_assignable(i32, t, e.args[0].pos, "initial value of `AtomicI32::new`");
        note_atomic_effect(e.pos, "create an AtomicI32");
        info.builtin = Builtin::AtomicNew;
        info.type = simple_type(Kind::Atomic);
        return record(e, std::move(info));
    }
    if (path == "Cel::from_absolute" || path == "DegF::from_absolute") {
        return check_from_absolute(e, path, scope);
    }
    if (path == "loinc::parse" || path == "snomed::parse" || path == "kcd8::parse" || path == "kcd9::parse") {
        require_arity(e, path, 1, e.args.size());
        const Type actual = check_expected(e.args.front(), scope, simple_type(Kind::Text));
        require_assignable(simple_type(Kind::Text), actual, e.args.front().pos, "argument of `" + path + "`");
        const Kind code_kind = path == "loinc::parse"    ? Kind::LoincCode
                               : path == "snomed::parse" ? Kind::SnomedCode
                               : path == "kcd8::parse"   ? Kind::Kcd8Code
                                                         : Kind::Kcd9Code;
        ExprInfo info;
        info.builtin = Builtin::CodeParse;
        info.type = actual.kind == Kind::Never
                        ? actual
                        : struct_type(*explicit_result(simple_type(code_kind), parse_error_type(), e.pos));
        return record(e, std::move(info));
    }
    if (path == "Phi::new") {
        std::optional<Type> expected_inner;
        if (expect && expect->kind == Kind::Phi) expected_inner = phi_inner(*expect);
        Type inner = check_protect_constructor(e, path, scope, expected_inner ? &*expected_inner : nullptr);
        info.builtin = Builtin::PhiNew;
        info.type = inner.kind == Kind::Never ? inner : phi_type(std::move(inner));
        return record(e, std::move(info));
    }

    if (e.path_generic && e.path_generic->base == "Vec" && e.path_generic->rest == "::new") {
        require_arity(e, path, 0, e.args.size());
        if (e.path_generic->args.size() != 1)
            fail(e.pos, "E_TYPE", "Vec expects one type argument");
        info.type = struct_type(*vector_type_of(resolve_type(e.path_generic->args[0], e.pos), e.pos));
        info.builtin = Builtin::VecNew;
        return record(e, std::move(info));
    }
    const auto raw_ptr_fn_match = [&](std::string_view fn_name) -> bool {
        if (owner) return false;
        const auto sep = fn_name.find("::");
        const std::string_view mod = fn_name.substr(0, sep);
        if (imported_module(std::string(mod), std::string(fn_name), e.pos)) return false;
        if (e.path_generic) return e.path_generic->base == fn_name && e.path_generic->rest.empty();
        return path == fn_name;
    };
    const auto check_raw_ptr_pointee = [&](const Type& pointee, Position pos) {
        if (leaf_type(pointee).kind == Kind::Slice) {
            fail(pos, "E_TYPE", "a raw pointer cannot point to a slice type `" + type_text(pointee) + "`");
        }
        if (is_protected(pointee)) {
            fail(pos, "E_PHI", "protected type `" + type_text(pointee) + "` cannot be used behind a raw pointer");
        }
    };
    if (raw_ptr_fn_match("ptr::from_ref") || raw_ptr_fn_match("ptr::from_mut")) {
        const bool is_mut = raw_ptr_fn_match("ptr::from_mut");
        const std::string fn_label = is_mut ? "ptr::from_mut" : "ptr::from_ref";
        require_arity(e, fn_label, 1, e.args.size());
        std::optional<Type> explicit_t;
        if (e.path_generic) {
            if (e.path_generic->args.size() != 1)
                fail(e.pos, "E_TYPE", "`" + fn_label + "` expects one type argument");
            explicit_t = resolve_type(e.path_generic->args[0], e.pos);
            check_raw_ptr_pointee(*explicit_t, e.pos);
        }
        const Expr& arg = e.args.front();
        std::optional<Type> arg_expect;
        if (explicit_t) {
            arg_expect = ref_type(*explicit_t, is_mut ? Mutability::Mutable : Mutability::Shared);
        } else if (expect && expect->kind == Kind::RawPtr && expect->element) {
            arg_expect = ref_type(*expect->element, is_mut ? Mutability::Mutable : Mutability::Shared);
        }
        const Type arg_t = (arg.kind == Expr::Kind::Name && shared_structure_place(arg, scope))
            ? check_name(arg, scope, true)
            : (arg_expect ? check_expected(arg, scope, *arg_expect) : check_expr(arg, scope));
        if (arg_t.kind == Kind::Never) return record(e, arg_t);
        if (!arg_t.is_ref() || !arg_t.is_borrowed_value() || arg_t.is_str_ref()) {
            fail(arg.pos, "E_TYPE",
                 "`" + fn_label + "` requires a `" + (is_mut ? "&mut T" : "&T") + "` reference, got `" +
                     display_type(arg_t) + "`");
        }
        if (is_mut && !arg_t.is_exclusive_borrow()) {
            fail(arg.pos, "E_BORROW",
                 "`ptr::from_mut` requires an exclusive `&mut T` reference, got `" + display_type(arg_t) + "`");
        }
        Type inner = resolve_type_vars(strip_borrow(arg_t));
        if (explicit_t) {
            require_assignable(ref_type(*explicit_t, is_mut ? Mutability::Mutable : Mutability::Shared), arg_t,
                               arg.pos, fn_label + " argument");
            inner = resolve_type_vars(*explicit_t);
        }
        check_raw_ptr_pointee(inner, arg.pos);
        info.builtin = is_mut ? Builtin::PtrFromMut : Builtin::PtrFromRef;
        info.type = raw_ptr_type(std::move(inner), is_mut);
        return record(e, std::move(info));
    }
    if (raw_ptr_fn_match("ptr::null") || raw_ptr_fn_match("ptr::null_mut")) {
        const bool is_mut = raw_ptr_fn_match("ptr::null_mut");
        const std::string fn_label = is_mut ? "ptr::null_mut" : "ptr::null";
        require_arity(e, fn_label, 0, e.args.size());
        std::optional<Type> target_t;
        if (e.path_generic) {
            if (e.path_generic->args.size() != 1)
                fail(e.pos, "E_TYPE", "`" + fn_label + "` expects one type argument");
            target_t = resolve_type(e.path_generic->args[0], e.pos);
        } else if (expect && expect->kind == Kind::RawPtr && expect->element) {
            target_t = *expect->element;
        } else {
            fail(e.pos, "E_TYPE",
                 "`" + fn_label + "` needs a pointee type; write `" + fn_label +
                     "::<T>()` or annotate a `*" + (is_mut ? "mut" : "const") + " T` binding");
        }
        check_raw_ptr_pointee(*target_t, e.pos);
        info.builtin = is_mut ? Builtin::PtrNullMut : Builtin::PtrNull;
        info.type = raw_ptr_type(std::move(*target_t), is_mut);
        return record(e, std::move(info));
    }
    if (raw_ptr_fn_match("slice::from_raw_parts") || raw_ptr_fn_match("slice::from_raw_parts_mut")) {
        const bool is_mut = raw_ptr_fn_match("slice::from_raw_parts_mut");
        const std::string fn_label = is_mut ? "slice::from_raw_parts_mut" : "slice::from_raw_parts";
        if (in_phi_map_) {
            fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call `" + fn_label + "` [CL-72]");
        }
        if (in_contract_) {
            fail(e.pos, "E_TYPE", "a contract predicate cannot call `" + fn_label + "`");
        }
        if (unsafe_depth_ == 0) {
            fail(e.pos, "E_TYPE",
                 "`" + fn_label + "` can only be called inside a #[safety(\"...\")] unsafe block");
        }
        require_arity(e, fn_label, 2, e.args.size());
        std::optional<Type> explicit_t;
        if (e.path_generic) {
            if (e.path_generic->args.size() != 1)
                fail(e.pos, "E_TYPE", "`" + fn_label + "` expects one type argument");
            explicit_t = resolve_type(e.path_generic->args[0], e.pos);
        }
        std::optional<Type> ptr_expect;
        if (explicit_t) {
            ptr_expect = raw_ptr_type(*explicit_t, is_mut);
        } else if (expect && expect->kind == Kind::Slice && expect->element) {
            ptr_expect = raw_ptr_type(*expect->element, is_mut);
        }
        const Type ptr_t = resolve_type_vars(
            ptr_expect ? check_expected(e.args[0], scope, *ptr_expect) : check_expr(e.args[0], scope));
        const Type usize_t = simple_type(Kind::USize);
        const Type len_t = resolve_type_vars(check_expected(e.args[1], scope, usize_t));
        if (ptr_t.kind == Kind::Never || len_t.kind == Kind::Never) return record(e, simple_type(Kind::Never));
        if (ptr_t.kind != Kind::RawPtr || !ptr_t.element) {
            fail(e.args[0].pos, "E_TYPE",
                 "`" + fn_label + "` expects a `" + (is_mut ? "*mut T" : "*const T") + "` pointer, got `" +
                     display_type(ptr_t) + "`");
        }
        if (is_mut && !ptr_t.is_mutable_ptr()) {
            fail(e.args[0].pos, "E_BORROW",
                 "`slice::from_raw_parts_mut` requires a `*mut T` pointer, got `" + display_type(ptr_t) + "`");
        }
        Type elem = explicit_t ? resolve_type_vars(*explicit_t) : resolve_type_vars(*ptr_t.element);
        if (elem.kind == Kind::Void) {
            fail(e.pos, "E_TYPE", "`" + fn_label + "` cannot construct a slice of `void`; cast pointer first");
        }
        check_raw_ptr_pointee(elem, e.pos);
        if (!is_raw_ptr_data_type(elem)) {
            fail(e.pos, is_copy_type(elem) ? "E_TYPE" : "E_BORROW",
                 "`" + fn_label + "` requires a Copy FFI-safe element type, got `" + type_text(elem) + "`");
        }
        if (explicit_t) {
            require_assignable(raw_ptr_type(elem, is_mut), ptr_t, e.args[0].pos,
                               "pointer argument of `" + fn_label + "`");
        }
        require_assignable(usize_t, len_t, e.args[1].pos, "length argument of `" + fn_label + "`");
        info.builtin = is_mut ? Builtin::SliceFromRawPartsMut : Builtin::SliceFromRawParts;
        info.type = slice_type(std::move(elem), is_mut);
        return record(e, std::move(info));
    }
    const bool is_cell_explicit = !owner && e.path_generic &&
        e.path_generic->base == "Cell" && e.path_generic->rest == "::new" &&
        !imported_module("Cell", path, e.pos);
    if (e.path_generic && !is_cell_explicit) {
        const auto& pg = *e.path_generic;
        if (pg.base == "Phi" && pg.rest == "::new" && pg.args.size() == 1) {
            const TypeExpr& arg_expr = pg.args[0];
            if ((arg_expr.kind == TypeExpr::Kind::Named && arg_expr.base == "str") || arg_expr.is_str_ref()) {
                const Type str_t = simple_type(Kind::Text);
                check_protect_constructor(e, path, scope, &str_t);
                info.builtin = Builtin::PhiNew;
                info.type = simple_type(Kind::Phi);
                return record(e, std::move(info));
            }
            Type target = resolve_type(arg_expr, e.pos);
            if (target.kind == Kind::Void) fail(e.pos, "E_TYPE", "Phi<T> cannot wrap void");
            if (target.kind == Kind::Phi) fail(e.pos, "E_TYPE", "nested Phi<Phi<...>> is not allowed");
            if (contains_secret(target))
                fail(e.pos, "E_PHI", "Phi<T> cannot wrap Secret<T>; keep secrets inside Secret<T> [CL-43]");
            if (target.is_borrowed_value())
                fail(e.pos, "E_TYPE", "Phi<T> cannot wrap a borrowed or slice type");
            check_protect_constructor(e, path, scope, &target);
            info.builtin = Builtin::PhiNew;
            info.type = phi_type(std::move(target));
            return record(e, std::move(info));
        }
        if (pg.base == "Point3" && pg.rest == "::new" && pg.args.size() == 1 &&
            pg.args[0].kind == TypeExpr::Kind::Named) {
            const Frame frame = parse_frame(pg.args[0].base, e.pos, named_type());
            require_arity(e, path, 3, e.args.size());
            const Type mm = number_type(mm_, true);
            static const char* const axis[] = {"x", "y", "z"};
            for (std::size_t i = 0; i < 3; ++i) {
                const Type t = check_expr(e.args[i], scope);
                require_assignable(mm, t, e.args[i].pos,
                                   std::string("coordinate ") + axis[i] + " of `" + path + "`");
            }
            info.builtin = Builtin::PointNew;
            info.type = point_type(frame);
            return record(e, std::move(info));
        }
        if (pg.base == "Affine" && pg.rest == "::flip_xy" && pg.args.size() == 2 &&
            pg.args[0].kind == TypeExpr::Kind::Named && pg.args[1].kind == TypeExpr::Kind::Named) {
            const Frame from = parse_frame(pg.args[0].base, e.pos, named_type());
            const Frame to = parse_frame(pg.args[1].base, e.pos, named_type());
            require_builtin_affine(from, to, e.pos);
            if (from == to) {
                fail(e.pos, "E_SPACE",
                     "`" + path +
                         "` would map a frame onto itself; flip_xy converts between different "
                         "frames, e.g. Affine::<Ras,Lps>::flip_xy() or Affine::<Lps,Ras>::flip_xy()");
            }
            require_arity(e, path, 0, e.args.size());
            info.builtin = Builtin::AffineFlip;
            info.type = affine_type(from, to);
            return record(e, std::move(info));
        }
        if (pg.rest.empty() && !pg.args.empty()) {
            if (const Function* imported = module_callee(e, pg.base, owner)) {
                if (imported->type_parameter) {
                    const Function& target = specialize_explicit_free(*imported, pg.args, e.pos);
                    return check_user_call(e, target, path, scope);
                }
            }
            const auto gen_it = analysis_.functions.find(scoped_name(e.pos.file, pg.base));
            if (gen_it != analysis_.functions.end() && gen_it->second->associated_type.empty() &&
                gen_it->second->type_parameter) {
                const Function& target = specialize_explicit_free(*gen_it->second, pg.args, e.pos);
                return check_user_call(e, target, path, scope);
            }
        }
        fail(e.pos, "E_NAME",
             "unknown function `" + path +
                 "`; available generic builtins are Phi::<str>::new, Point3::<Frame>::new and "
                 "Affine::<From,To>::flip_xy");
    }

    if (path == "Point3::new") {
        fail(e.pos, "E_TYPE",
             "`Point3::new` needs an explicit frame; write `Point3::<Lps>::new(...)` or "
             "`Point3::<Ras>::new(...)`");
    }

    if (const Function* imported = module_callee(e, path, owner)) {
        const Function& target = imported->type_parameter
            ? specialize_quantity_function(*imported, e, scope)
            : *imported;
        return check_user_call(e, target, path, scope);
    }
    auto it = analysis_.functions.find(scoped_name(e.pos.file, path));
    if (it != analysis_.functions.end() && !it->second->associated_type.empty()) it = analysis_.functions.end();
    if (it == analysis_.functions.end() && !owner && path == "String::from") {
        require_arity(e, path, 1, e.args.size());
        const Type input = check_expr(e.args.front(), scope);
        require_assignable(simple_type(Kind::Text), input, e.args.front().pos, "String::from argument");
        return check_owned_text_copy(e, input);
    }
    if (it == analysis_.functions.end() && !owner && (path == "Cell::new" || is_cell_explicit) &&
        !imported_module("Cell", path, e.pos)) {
        require_arity(e, path, 1, e.args.size());
        const Expr& arg = e.args[0];
        std::optional<Type> expected_storage;
        if (is_cell_explicit) {
            if (e.path_generic->args.size() != 1)
                fail(e.pos, "E_TYPE", "`Cell` needs its element type; write Cell<i32>");
            expected_storage = resolve_type(e.path_generic->args[0], e.pos);
        } else if (expect && expect->kind == Kind::Cell) {
            expected_storage = cell_element(*expect);
        }
        const Type* expected = expected_storage ? &*expected_storage : nullptr;
        const Type actual = expected ? check_expected(arg, scope, *expected) : check_expr(arg, scope);
        if (actual.kind == Kind::Never) return record(e, actual);
        if (actual.is_borrowed_value())
            fail(arg.pos, "E_BORROW", "Cell::new needs an owned value");
        if (expected) require_signature_type(*expected, actual, arg.pos, "initial value of `Cell::new`");
        require_storable_text(actual, arg.pos);
        const Type& payload = expected ? *expected : actual;
        if (!is_storable_element(payload))
            fail(arg.pos, "E_TYPE", "unsupported cell element type `" + display_type(payload) + "`");
        info.builtin = Builtin::CellNew;
        info.type = cell_type(payload);
        note_drops(info.type, e.pos);
        return record(e, std::move(info));
    }
    if (it == analysis_.functions.end()) {
        if (owner) fail(e.pos, "E_NAME", "unknown enum variant `" + path + "`");
        if (bare_result_variant(path) || path == "Some") {
            if (const auto* local = scope.find(path))
                fail(e.pos, "E_TYPE", "binding `" + path + "` of type " + type_text(*local) + " is not callable");
            return path == "Some" ? check_some(e, scope, expect, path) :
                check_result_constructor(e, scope, expect, path);
        }
        if (const std::string hint = enum_path_hint(path, e.pos); !hint.empty())
            fail(e.pos, "E_NAME", "unknown enum variant `" + path + "`" + hint);
        if (const auto sep = path.find("::"); sep != std::string::npos) {
            const std::string qualifier = path.substr(0, sep);
            // 다른 소스가 가져온 모듈인지는 알리지 않는다. 이 소스에서 보이는 이름만으로 설명한다.
            if (!is_builtin_namespace(qualifier) && path.find('<') == std::string::npos) {
                fail(e.pos, "E_NAME",
                     "unknown function `" + path + "`; `" + qualifier +
                         "` is not a built-in namespace, an enum of this file or the qualifier of a module "
                         "imported by this file; a call into another module needs " + direct_import_hint(qualifier, e.pos));
            }
            fail(e.pos, "E_NAME",
                 "unknown function `" + path +
                     "`; available builtins include io::println, io::read_line, text::field, text::field_count, "
                     "text::byte_len, text::contains_only, log::info, Phi::new, "
                     "Point3::<Frame>::new, Affine::<From,To>::flip_xy, channel::bounded, "
                     "AtomicI32::new, time::now, time::sleep_until, Cel::from_absolute and "
                     "DegF::from_absolute");
        }
        fail(e.pos, "E_NAME",
             "unknown function `" + path + "`; define it with `fn " + path +
                 "(...)` or check the spelling" + imported_hint(e.pos.file, path));
    }
    const Function& target = it->second->type_parameter
        ? specialize_quantity_function(*it->second, e, scope)
        : *it->second;
    return check_user_call(e, target, path, scope);
}

const StructInfo* Checker::bounded_range_owner(const std::string& path, Position at) const {
    const auto last = path.rfind("::");
    if (last == path.npos) return nullptr;
    const std::string_view member = std::string_view(path).substr(last + 2);
    if (member != "new" && member != "of" && member != "from_str") return nullptr;
    const std::string name = path.substr(0, last);
    const auto first = name.find("::");
    const StructInfo* owner;
    if (first == name.npos) {
        if (!is_identifier(name)) return nullptr;
        if (const auto* local = local_types_ ? local_types_->find(name) : nullptr) {
            owner = *local;
        } else if (const auto found = analysis_.structures.find(scoped_name(at.file, name));
                   found != analysis_.structures.end()) {
            owner = &found->second;
        } else {
            owner = selected_type(name, at);
        }
    } else {
        const auto qualifier = name.substr(0, first);
        const auto type = name.substr(first + 2);
        if (!is_identifier(qualifier) || !is_identifier(type)) return nullptr;
        owner = foreign_type(qualifier, type, path, at);
    }
    owner = unwrap_alias_struct(check_test_only_type(owner, at), at);
    return owner && owner->bounded_range() ? owner : nullptr;
}

Type Checker::check_bounded_range_constructor(const Expr& e, const std::string& path, const Scope& scope,
                                         const StructInfo& range) {
    require_arity(e, path, 1, e.args.size());
    const Expr& arg = e.args.front();
    const auto& underlying = range.bounded_range()->base;
    if (path.ends_with("::new")) {
        if (checking_constant_value_ || (current_function_ && current_function_->is_constexpr))
            fail(e.pos, "E_TYPE", "constant range values must use `of`");
        const auto actual = check_expected(arg, scope, underlying);
        require_signature_type(underlying, actual, arg.pos, "argument of `" + path + "`");
        ExprInfo info;
        info.builtin = Builtin::BoundedRangeNew;
        info.type = actual.kind == Kind::Never ? actual :
            struct_type(*explicit_result(struct_type(range), checked_error_type(), e.pos));
        return record(e, std::move(info));
    }
    if (path.ends_with("::from_str")) {
        if (checking_constant_value_ || (current_function_ && current_function_->is_constexpr))
            fail(e.pos, "E_TYPE", "constant range values must use `of`");
        const auto actual = check_expected(arg, scope, simple_type(Kind::Text));
        require_signature_type(simple_type(Kind::Text), actual, arg.pos, "argument of `" + path + "`");
        ExprInfo info;
        info.builtin = Builtin::BoundedRangeFromStr;
        info.type = actual.kind == Kind::Never ? actual :
            struct_type(*explicit_result(struct_type(range), parse_error_type(), e.pos));
        return record(e, std::move(info));
    }

    ExprInfo value;
    if (is_unsigned_integer(underlying.kind)) {
        value.unsigned_literal = check_const_unsigned(arg, underlying, &scope);
    } else {
        require_constant_expression(arg, &scope);
        require_signature_type(underlying, check_constant_value(arg, scope, underlying), arg.pos,
                               "argument of `" + path + "`");
        value = fold_constant(arg);
    }
    const auto reject = [&](std::string lower, std::string upper, bool inclusive) {
        fail(arg.pos, "E_TYPE", "constant is outside `" + type_text(struct_type(range)) + "` range " +
             lower + (inclusive ? "..=" : "..") + upper);
    };
    ExprInfo result;
    if (const auto* bounds = std::get_if<RangeBounds<float>>(&range.bounded_range()->bounds)) {
        const auto bounded = std::get<float>(value.constant_scalar);
        if (!bounds->contains(bounded))
            reject(format_float32(bounds->lower), format_float32(bounds->upper), bounds->inclusive);
        result.f32_literal = bounded;
    } else {
        const auto& integers = std::get<RangeBounds<std::int64_t>>(range.bounded_range()->bounds);
        const auto bounded = value.unsigned_literal ? static_cast<std::int64_t>(*value.unsigned_literal) :
            value.i64_literal ? *value.i64_literal :
            value.i16_literal ? static_cast<std::int64_t>(*value.i16_literal) :
            value.i8_literal ? static_cast<std::int64_t>(*value.i8_literal) :
            static_cast<std::int64_t>(*value.i32_literal);
        if (!integers.contains(bounded))
            reject(std::to_string(integers.lower), std::to_string(integers.upper), integers.inclusive);
    }
    result.type = struct_type(range);
    result.i8_literal = value.i8_literal;
    result.i16_literal = value.i16_literal;
    result.i32_literal = value.i32_literal;
    result.i64_literal = value.i64_literal;
    result.unsigned_literal = value.unsigned_literal;
    return record(e, std::move(result));
}

Type Checker::check_duration_conversion(const Expr& e, const std::string& path, const Scope& scope) {
    static const Function signature = [] {
        Function fn{};
        fn.params.resize(2);
        fn.params[0].name = "seconds";
        fn.params[1].name = "round";
        return fn;
    }();
    if (e.argument_labels.empty())
        fail(e.pos, "E_TYPE", "`Duration::from_secs_f64` requires explicit `round: Nearest`");
    ExprInfo info;
    bind_arguments(e, signature, path, 0, info, false);
    const auto seconds_slot = info.argument_slot(0) == 0 ? 0 : 1;
    const auto mode_slot = 1 - seconds_slot;
    const Expr& mode = e.args[mode_slot];
    if (e.argument_labels[mode_slot].name != "round" || mode.kind != Expr::Kind::Name ||
        mode.text != "Nearest" || scope.find(mode.text) || named_constant(mode))
        fail(mode.pos, "E_TYPE", "the rounding mode must be explicitly written as `round: Nearest`");
    record(mode, void_type()); // 모드는 런타임에 평가하는 값이 아니다.
    const Expr& seconds = e.args[seconds_slot];
    const Type input = check_expr(seconds, scope);
    const Type expected = number_type(Unit{}, false);
    require_signature_type(expected, input, seconds.pos, "seconds");
    if (input.quantity)
        fail(seconds.pos, "E_UNIT", "seconds must be an f64 without a unit");
    info.type = input.kind == Kind::Never ? input : duration_type();
    info.builtin = Builtin::DurationFromSeconds;
    return record(e, std::move(info));
}

void Checker::bind_arguments(const Expr& e, const Function& fn, const std::string& path,
                        std::size_t hidden, ExprInfo& info, bool resolve_defaults) {
    const std::size_t count = fn.params.size() - hidden;
    const bool named = !e.argument_labels.empty();
    // 멈춘 네이티브 셀을 리로드에서 다시 검사할 때에는 해당 호출에 이미
    // 컴파일된 상수도 포함해야 한다.
    const ExprInfo* frozen = nullptr;
    if (resolve_defaults && compiled_cell_) {
        const auto old = compiled_cell_->exprs.find(&e);
        if (old != compiled_cell_->exprs.end() && !old->second.default_arguments.empty()) frozen = &old->second;
    }
    if (!named && ((!frozen && fn.defaults.empty()) || e.args.size() >= count)) {
        const std::size_t receiver = fn.has_receiver() ? 1 : 0;
        require_arity(e, path, count - receiver, e.args.size() - receiver);
        return;
    }
    const auto first = fn.params.begin() + static_cast<std::ptrdiff_t>(hidden);
    std::vector<bool> supplied(count);
    if (named) info.argument_slots.reserve(e.args.size());
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        const FieldName* label = named && !e.argument_labels[i].name.empty() ? &e.argument_labels[i] : nullptr;
        std::size_t slot = i;
        if (label) {
            const auto parameter = std::find_if(first, fn.params.end(), [&](const Parameter& item) {
                return item.name == label->name;
            });
            if (parameter == fn.params.end())
                fail(label->pos, "E_NAME", "`" + path + "` has no parameter named `" + label->name + "`");
            slot = static_cast<std::size_t>(parameter - first);
            if (supplied[slot])
                fail(label->pos, "E_TYPE", "argument for parameter `" + label->name +
                     "` of `" + path + "` is supplied more than once");
        } else if (slot >= count) {
            fail(e.args[i].pos, "E_TYPE", "`" + path + "` has no parameter for this positional argument");
        }
        supplied[slot] = true;
        if (named) info.argument_slots.push_back(slot);
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (supplied[i]) continue;
        if (frozen) {
            const auto old = std::ranges::find_if(frozen->default_arguments, [&](const auto& arg) { return arg.first == i; });
            if (old != frozen->default_arguments.end()) {
                check_default(*old->second, fn, hidden + i, e.pos);
                uses_frozen_defaults_ = true;
                info.default_arguments.push_back(*old);
                continue;
            }
        }
        if (fn.defaults.empty() || !fn.defaults[hidden + i])
            fail(e.pos, "E_TYPE", "missing argument for parameter `" + fn.params[hidden + i].name +
                 "` of `" + path + "`");
        const auto& value = *fn.defaults[hidden + i];
        if (resolve_defaults && current_function_->parameter_default) check_default(value, fn, hidden + i, e.pos);
        info.default_arguments.emplace_back(i, &value);
    }
}

Type Checker::check_user_call(const Expr& e, const Function& fn, const std::string& path, const Scope& scope,
                         const ClosureInfo* closure, const Type* checked_receiver) {
    if (!in_cell_ && fn.is_test && (!current_function_ || !current_function_->is_test))
        fail(e.pos, "E_PROFILE", "cannot call #[test] function `" + fn.name + "` from non-test code");
    if (fn.is_test_only && !in_test_context(e.pos.file))
        fail(e.pos, "E_PROFILE", "cannot call #[test_only] function `" + fn.name + "` from product code [CL-20]");
    const bool constant_call = checking_constant_value_ || (current_function_ && current_function_->is_constexpr);
    if (constant_call && !fn.is_constexpr)
        fail(e.pos, "E_TYPE", "a constant expression can only call a constexpr fn");
    ExprInfo info;
    const std::size_t hidden = closure ? closure->captures.size() : 0;
    const Signature& sig = analysis_.signatures.at(&fn);
    // 공유 구조체를 빌리는 퓨처는 수신자와 같이 그 자리에서 기다려야 하며 폐기하거나 태스크로 보낼 수 없다.
    const bool borrows = fn.borrowed_receiver() ||
        std::ranges::any_of(sig.params, [](const Type& t) { return t.is_borrowed_value(); });
    info.discarded_async_call = fn.is_async && discarded_call_ == &e && !borrows && hidden == 0;
    if (fn.is_async && immediate_ != &e && !info.discarded_async_call) {
        if (fn.mutable_receiver()) {
            fail(e.pos, "E_BORROW",
                 "`" + path + "` is an async `&mut self` method; await the call directly (`" + path +
                     "(...).await`) instead of storing, returning or spawning the future");
        }
        fail(e.pos, "E_TYPE",
             "`" + path + "` is an async " + (closure ? "closure" : "function") + "; await the call directly (`" + path +
                 "(...).await`)" + ((fn.has_receiver() || closure || borrows) ? "" : " or spawn it in a task scope") +
                 ", this call does not produce a storable future");
    }
    bind_arguments(e, fn, path, hidden, info);
    if (analysis_.inferred_results.contains(&fn)) {
        infer_result(fn, e.pos);
        if (fn.pos.file != e.pos.file) require_visible(sig.result, e.pos, "the result of `" + path + "`");
    }
    struct BorrowedPlace {
        const BindingType* root;
        std::vector<std::string> path;
        bool exclusive;
    };
    auto extract_field_path = [](const Expr& place) {
        std::vector<std::string> segments;
        const Expr* cur = &place;
        while (cur->kind == Expr::Kind::Field && !cur->args.empty()) {
            segments.push_back(cur->text);
            cur = &cur->args.front();
        }
        std::reverse(segments.begin(), segments.end());
        return std::pair{cur, std::move(segments)};
    };
    auto paths_overlap = [](const std::vector<std::string>& a, const std::vector<std::string>& b) {
        const std::size_t n = std::min(a.size(), b.size());
        for (std::size_t k = 0; k < n; ++k) {
            if (a[k] != b[k]) return false;
        }
        return true;
    };
    std::vector<std::pair<std::size_t, std::vector<TextLoan>>> borrowed_text;
    std::vector<BorrowedPlace> borrowed_places;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        const std::size_t param = hidden + info.argument_slot(i);
        const Type& expected = sig.params[param];
        const Type t = e.closure_invocation && e.params[i].type.name.empty()
            ? analysis_.exprs.at(&e.args[i]).type
            : i == 0 && checked_receiver ? *checked_receiver :
            expected.referent().kind == Kind::Closure ? check_callback_argument(e.args[i], scope) :
            expected.kind == Kind::Slice ? check_expected(e.args[i], scope, expected) :
            expected.is_exclusive_borrow() ? check_exclusive_structure_argument(e.args[i], scope) :
            expected.is_borrowed_value() ? check_shared_structure_argument(e.args[i], scope) :
            expected.is_cell_ref() ? check_cell_reference(e.args[i], scope)
                                   : check_expected(e.args[i], scope, expected);
        if (expected.is_exclusive_borrow() && !(i == 0 && checked_receiver)) {
            info.exclusive_structure_args.resize(e.args.size());
            info.exclusive_structure_args[i] = true;
            if (in_contract_) {
                const Expr& stripped = (cell_address(e.args[i]) || is_mut_borrow(e.args[i]))
                    ? e.args[i].args.front() : e.args[i];
                const Expr& base = (stripped.kind == Expr::Kind::Index && stripped.args.size() == 2 &&
                                    stripped.args[1].kind == Expr::Kind::Range)
                    ? stripped.args[0] : stripped;
                const Expr& root = place_root(base);
                const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
                if (!binding || (predicate_outer_ && predicate_outer_->find(root.text) == binding)) {
                    fail(e.args[i].pos, "E_TYPE",
                         "a contract or assert predicate cannot pass a mutable borrow of an enclosing binding");
                }
            }
        }
        if (expected.is_borrowed_value() && !(i == 0 && checked_receiver)) {
            const Expr& stripped = (cell_address(e.args[i]) || is_mut_borrow(e.args[i]))
                ? e.args[i].args.front()
                : e.args[i];
            const Expr& place = (stripped.kind == Expr::Kind::Index && stripped.args.size() == 2 &&
                                 stripped.args[1].kind == Expr::Kind::Range)
                ? stripped.args[0]
                : stripped;
            const auto [root_ptr, field_path] = extract_field_path(place);
            if (root_ptr->kind == Expr::Kind::Name) {
                if (const auto* root_binding = scope.find(root_ptr->text)) {
                    for (const auto& prev : borrowed_places) {
                        if (prev.root == root_binding && paths_overlap(prev.path, field_path) &&
                            (prev.exclusive || expected.is_exclusive_borrow())) {
                            fail(e.args[i].pos, "E_BORROW",
                                 "cannot borrow `" + root_ptr->text +
                                     "` as mutable while it is already borrowed in the same call");
                        }
                    }
                    borrowed_places.push_back({root_binding, field_path, expected.is_exclusive_borrow()});
                }
            }
        }
        const bool method = fn.has_receiver();
        const std::string argument = method && i == 0 ? "receiver" :
            "argument " + std::to_string(i + 1 - (method ? 1 : 0)) + " (`" + fn.params[param].name + "`)";
        require_signature_type(expected, t, e.args[i].pos, argument + " of `" + path + "`");
        if (!t.text_loans.empty()) {
            if (closure && fn.local)
                fail(e.args[i].pos, "E_BORROW", "a borrowed string cannot be passed to a closure");
            if (fn.is_async || closure || fn.params[param].type.name != "&str")
                fail(e.args[i].pos, "E_BORROW", "a borrowed string can only be passed to a synchronous &str parameter");
            borrowed_text.emplace_back(param, t.text_loans);
        }
    }
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        const auto slot = hidden + info.argument_slot(i);
        if (is_live_handle(sig.params[slot].kind) && fn.params[slot].type.is_live_handle_borrow()) {
            check_live_borrow(e.args[i]);
            info.borrowed_args.resize(e.args.size());
            info.borrowed_args[i] = true;
        }
    }
    if (constant_call) check_constant_call(fn, e.pos);
    info.callee = &fn;
    info.closure = closure;
    info.predicate_call = in_contract_;
    for (const auto& argument : info.default_arguments) note_call(*argument.second, e.pos);
    if (info.discarded_async_call) {
        for (const auto& param : sig.params) note_drops(param, e.pos);
        return record(e, std::move(info)); // 호출 프레임 없이 인자 임시값을 문장이 정리한다.
    }
    note_call(fn, e.pos, closure ? path : std::string{});
    info.type = sig.result;
    // 반환한 형식 매개변수의 출처를 현재 호출의 실제 인자 출처로 바꾼다. 출처를
    // 확정하지 못하면 모든 대여 인자를 남긴다. 제외한 슬롯은 리로드 검사에 기록한다.
    if (info.type.is_text() && !borrowed_text.empty()) {
        check_function_body(fn);
        for (const auto& [param, loans] : borrowed_text) {
            if (!text_bodies_.at(&fn) || std::ranges::any_of(sig.returned_text, [&](const TextLoan& loan) {
                return loan.origin == TextLoan::Origin::Parameter && loan.index == param;
            })) {
                merge_text_loans(info.type.text_loans, loans);
            } else {
                info.excluded_text_sources.push_back(param);
            }
        }
        if (!info.type.text_loans.empty() && info.type.is_owned_text()) info.type.owned_text = false;
    }
    if (info.type.kind == Kind::Slice && !closure) {
        bool any_borrowed = false;
        bool all_param = true;
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            const std::size_t param = hidden + info.argument_slot(i);
            if (param < sig.params.size() && sig.params[param].is_borrowed_value()) {
                any_borrowed = true;
                const auto it = analysis_.exprs.find(&e.args[i]);
                if (it == analysis_.exprs.end() || (!it->second.param_borrow && it->second.type.kind != Kind::Never)) {
                    all_param = false;
                }
            }
        }
        info.param_borrow = any_borrowed && all_param;
    }
    return record(e, std::move(info));
}

const Function* Checker::module_callee(const Expr& e, const std::string& path, const StructInfo* owner) const {
    const auto sep = path.find("::");
    if (owner) return nullptr;
    if (sep == std::string::npos) {
        const auto* selected = modules::selected_member(program_.modules, e.pos.file, path);
        if (!selected || selected->kind != LinkedExport::Kind::Function) return nullptr;
        const Function& fn = *analysis_.functions.at(scoped_name(selected->owner, selected->member));
        require_imported_signature(fn, e.pos, path);
        return &fn;
    }
    const std::string qualifier = path.substr(0, sep), member = path.substr(sep + 2);
    const auto target = imported_module(qualifier, path, e.pos);
    if (!target) return nullptr;
    const LinkedModule& module = program_.modules.at(*target);
    const auto it = member.find(':') == std::string::npos
        ? analysis_.functions.find(member_key(*target, member, LinkedExport::Kind::Function)) : analysis_.functions.end();
    if (it == analysis_.functions.end())
        fail(e.pos, "E_NAME", "module `" + module.name + "` has no function `" + member + "`");
    const Function& fn = *it->second;
    if (!fn.exported) {
        fail(e.pos, "E_MODULE_PRIVATE",
             "`" + member + "` is private to module `" + module.name + "`; declare it `export fn " + member +
                 "` to call it from another module");
    }
    // 공개 함수의 서명은 호출하는 쪽에 값의 타입을 드러낸다. 비공개 타입이 있는 공개 함수는 선언해도 되지만,
    // 다른 모듈에서 부를 수는 없다. 공개 타입의 값은 호출하는 쪽이 그 타입의 모듈을 가져오지 않아도 받는다.
    require_imported_signature(fn, e.pos, path);
    return &fn;
}

std::optional<Type> Checker::check_live_call(const Expr& e, const std::string& path, const Scope& scope) {
    if (const auto sep = path.find("::"); sep != std::string::npos &&
        imported_module(path.substr(0, sep), path, e.pos))
        return std::nullopt;
    using enum Kind;
    using L = live_io::Op;
    struct LiveCall {
        std::string_view name;
        L op;
        Kind result;
        std::initializer_list<Kind> params;
        bool consumes = false;
    };
    static const LiveCall calls[] = {
        {"bytes::new", L::BytesNew, Bytes, {Int32}},
        {"bytes::from_text", L::BytesFromText, Bytes, {Text, Int32}},
        {"bytes::to_text", L::BytesToText, Text, {Bytes}},
        {"bytes::is_valid_utf8", L::BytesIsValidUtf8, Int32, {Bytes}},
        {"file::read", L::FileRead, Int32, {Text, Bytes}},
        {"file::publish_new", L::FilePublishNew, Int32, {Text, Bytes}},
        {"file::write", L::FileWrite, Int32, {Text, Bytes}},
        {"file::append", L::FileAppend, Int32, {Text, Bytes}},
        {"file::exists", L::FileExists, Int32, {Text}},
        {"file::size", L::FileSize, Int64, {Text}},
        {"file::remove", L::FileRemove, Int32, {Text}},
        {"fs::mkdir_all", L::FsMkdirAll, Int32, {Text}},
        {"fs::list_dir", L::FsListDir, Text, {Text}},
        {"bytes::len", L::BytesLen, Int32, {Bytes}},
        {"bytes::get", L::BytesGet, Int32, {Bytes, Int32}},
        {"bytes::push", L::BytesPush, Void, {Bytes, Int32}},
        {"bytes::clear", L::BytesClear, Void, {Bytes}},
        {"bytes::drop", L::BytesClear, Void, {Bytes}, true},
        {"tcp::listen_loopback_plaintext", L::Listen, TcpListener, {Int32}},
        {"tcp::listen_addr", L::ListenAddr, TcpListener, {Text, Int32}},
        {"tcp::port", L::Port, Int32, {TcpListener}},
        {"tcp::accept", L::Accept, TcpStream, {TcpListener, Int32}},
        {"tcp::connect_loopback_plaintext", L::Connect, TcpStream, {Int32, Int32}},
        {"tcp::try_connect_loopback_plaintext", L::TryConnect, TcpStream, {Int32, Int32}},
        {"tcp::connect_addr", L::ConnectAddr, TcpStream, {Text, Int32, Int32}},
        {"tcp::try_connect_addr", L::TryConnectAddr, TcpStream, {Text, Int32, Int32}},
        {"tcp::connect_status", L::ConnectStatus, Int32, {TcpStream}},
        {"tcp::read", L::Read, Int32, {TcpStream, Bytes, Int32, Int32}},
        {"tcp::write", L::Write, Int32, {TcpStream, Bytes, Int32}},
        {"tcp::close_stream", L::Write, Void, {TcpStream}, true},
        {"tcp::close_listener", L::Listen, Void, {TcpListener}, true},
        {"term::is_tty", L::TermIsTty, Int32, {}},
        {"term::open", L::TermOpen, Terminal, {}},
        {"term::close", L::TermOpen, Void, {Terminal}, true},
        {"term::cols", L::TermCols, Int32, {Terminal}},
        {"term::rows", L::TermRows, Int32, {Terminal}},
        {"term::write", L::TermWrite, Int32, {Terminal, Bytes}},
        {"term::read_event", L::TermReadEvent, Int32, {Terminal, Int32}},
        {"env::arg_count", L::EnvArgCount, Int32, {}},
        {"env::arg", L::EnvArg, Text, {Int32}},
        {"env::has", L::EnvHas, Int32, {Text}},
        {"env::get", L::EnvGet, Text, {Text}},
        {"io::eprintln", L::IoEprintln, Void, {Text}},
        {"time::now_unix_ms", L::TimeNowUnixMs, Int64, {}},
        {"time::monotonic_ms", L::TimeMonotonicMs, Int64, {}},
        {"map::new", L::MapNew, StrMap, {}},
        {"map::set", L::MapSet, Void, {StrMap, Text, Text}},
        {"map::get", L::MapGet, Text, {StrMap, Text}},
        {"map::has", L::MapHas, Int32, {StrMap, Text}},
        {"map::remove", L::MapRemove, Int32, {StrMap, Text}},
        {"map::len", L::MapLen, Int32, {StrMap}},
        {"map::keys", L::MapKeys, Text, {StrMap}},
        {"map::drop", L::MapLen, Void, {StrMap}, true},
        {"json::valid", L::JsonValid, Int32, {Text}},
        {"json::has", L::JsonHas, Int32, {Text, Text}},
        {"json::get_str", L::JsonGetStr, Text, {Text, Text}},
        {"json::get_i64", L::JsonGetI64, Int64, {Text, Text}},
        {"json::escape", L::JsonEscape, Text, {Text}},
        {"json::is_str", L::JsonIsStr, Int32, {Text, Text}},
        {"json::is_i64", L::JsonIsI64, Int32, {Text, Text}},
        {"json::array_len", L::JsonArrayLen, Int32, {Text, Text}},
        {"json::get_num_str", L::JsonGetNumStr, Text, {Text, Text}},
    };
    const auto call = std::find_if(std::begin(calls), std::end(calls),
                                   [&](const LiveCall& candidate) { return path == candidate.name; });
    if (call == std::end(calls)) return std::nullopt;
    if (in_contract_ || in_cell_)
        fail(e.pos, "E_TYPE", "binary I/O is unavailable in a contract, assert predicate or REPL");
    require_arity(e, path, call->params.size(), e.args.size());
    ExprInfo info;
    std::size_t i = 0;
    for (const auto kind : call->params) {
        const Type expected = simple_type(kind);
        const auto& arg = e.args[i++];
        const bool borrowed = !call->consumes && is_live_handle(kind);
        require_assignable(expected, check_expected(arg, scope, expected), arg.pos,
                           "argument " + std::to_string(i) + " of `" + path + "`");
        if (borrowed) check_live_borrow(arg);
        info.borrowed_args.push_back(borrowed);
    }
    live_io_effects_.insert(current_function_);
    if (!current_function_->parameter_default) analysis_.live_io = true;
    info.builtin = call->consumes ? Builtin::LiveDrop : Builtin::LiveIo;
    info.live_op = call->op;
    info.type = simple_type(call->result);
    return record(e, std::move(info));
}

Type Checker::check_text_call(const Expr& e, const std::string& path, const Scope& scope) {
    const Type str = simple_type(Kind::Text);
    const Type i32 = simple_type(Kind::Int32);
    ExprInfo info;
    std::vector<Type> params;
    if (path == "text::field") {
        params = {str, str, i32};
        info.builtin = Builtin::TextField;
        info.type = str;
    } else if (path == "text::field_count") {
        params = {str, str};
        info.builtin = Builtin::TextFieldCount;
        info.type = i32;
    } else if (path == "text::byte_len") {
        params = {str};
        info.builtin = Builtin::TextByteLen;
        info.type = i32;
    } else if (path == "text::trim") {
        params = {str};
        info.builtin = Builtin::TextTrim;
        info.type = str;
    } else if (path == "text::contains") {
        params = {str, str};
        info.builtin = Builtin::TextContains;
        info.type = simple_type(Kind::Bool);
    } else if (path == "text::starts_with") {
        params = {str, str};
        info.builtin = Builtin::TextStartsWith;
        info.type = simple_type(Kind::Bool);
    } else if (path == "text::ends_with") {
        params = {str, str};
        info.builtin = Builtin::TextEndsWith;
        info.type = simple_type(Kind::Bool);
    } else if (path == "text::replace") {
        params = {str, str, str};
        info.builtin = Builtin::TextReplace;
        info.type = str;
    } else if (path == "text::byte_at") {
        params = {str, i32};
        info.builtin = Builtin::TextByteAt;
        info.type = i32;
    } else if (path == "text::slice") {
        params = {str, i32, i32};
        info.builtin = Builtin::TextSlice;
        info.type = str;
    } else if (path == "text::index_of") {
        params = {str, str};
        info.builtin = Builtin::TextIndexOf;
        info.type = i32;
    } else if (path == "text::parse_i32_ok") {
        params = {str};
        info.builtin = Builtin::TextParseI32Ok;
        info.type = simple_type(Kind::Bool);
    } else if (path == "text::parse_i32") {
        params = {str};
        info.builtin = Builtin::TextParseI32;
        info.type = i32;
    } else if (path == "text::parse_i64_ok") {
        params = {str};
        info.builtin = Builtin::TextParseI64Ok;
        info.type = simple_type(Kind::Bool);
    } else if (path == "text::parse_i64") {
        params = {str};
        info.builtin = Builtin::TextParseI64;
        info.type = simple_type(Kind::Int64);
    } else {
        params = {str, str};
        info.builtin = Builtin::TextContainsOnly;
        info.type = simple_type(Kind::Bool);
    }
    require_arity(e, path, params.size(), e.args.size());
    for (std::size_t i = 0; i < params.size(); ++i) {
        const Type t = check_expected(e.args[i], scope, params[i]);
        require_assignable(params[i], t, e.args[i].pos,
                           "argument " + std::to_string(i + 1) + " of `" + path + "`");
    }
    return record(e, std::move(info));
}

Type Checker::check_from_absolute(const Expr& e, const std::string& path, const Scope& scope) {
    require_arity(e, path, 1, e.args.size());
    const Expr& arg = e.args[0];
    Type t = check_expr(arg, scope);
    if (t.is_numeric_var()) {
        if (t.quantity && infer_ctx_ && !infer_ctx_->vars[find_var(t.infer_var)].int_only) {
            (void)try_unify(number_type(t.unit, true), t, arg.pos);
            t = resolve_type_vars(t);
        } else {
            t = materialize_default(t, arg.pos);
        }
    }
    require_value(t, arg.pos, "`" + path + "`");
    ExprInfo info;
    info.builtin = Builtin::FromAbsolute;
    info.type = number_type(parse_unit(path == "Cel::from_absolute" ? "Cel" : "[degF]", e.pos), true);
    if (t.kind == Kind::Never) return record(e, std::move(info));
    if (is_protected(t)) {
        fail(arg.pos, "E_PHI",
             "`" + path + "` expects an unprotected ratio temperature but receives protected " +
                 type_text(t) + "; patient data must stay opaque");
    }
    if (t.kind != Kind::Number) {
        fail(arg.pos, "E_TYPE",
             "`" + path + "` expects a ratio temperature quantity such as f64[K] but receives " +
                 type_text(t));
    }
    if (!t.quantity) {
        fail(arg.pos, "E_UNIT",
             "`" + path + "` expects a ratio temperature quantity but receives a bare f64 without a unit; "
             "write the value with its unit, e.g. 310.15[K]");
    }
    const UnitConversion conversion = unit_conversion(t.unit, info.type.unit, arg.pos, true);
    info.number = conversion.scale;
    info.offset = conversion.offset;
    return record(e, std::move(info));
}

Type Checker::check_atomic_method(const Expr& e, const Scope& scope) {
    const std::string& name = e.text;
    ExprInfo info;
    if (name == "load") {
        require_arity(e, ".load", 0, e.args.size() - 1);
        note_atomic_effect(e.pos, "load an AtomicI32");
        info.method = Method::AtomicLoad;
        info.type = simple_type(Kind::Int32);
    } else {
        require_arity(e, ".store", 1, e.args.size() - 1);
        const Type i32 = simple_type(Kind::Int32);
        const Type t = check_expected(e.args[1], scope, i32);
        require_assignable(i32, t, e.args[1].pos, "value stored in AtomicI32");
        note_atomic_effect(e.pos, "store an AtomicI32");
        info.method = Method::AtomicStore;
        info.type = void_type();
    }
    return record(e, std::move(info));
}

Type Checker::check_cell_method(const Expr& e, const Scope& scope) {
    const Expr& receiver = e.args.front();
    if (receiver.kind != Expr::Kind::Name || !scope.find(receiver.text))
        fail(receiver.pos, "E_TYPE", "Cell methods require a named local or parameter");
    const Type recv_type = analysis_.exprs.at(&receiver).type;
    const Type element = cell_element(recv_type);
    const bool setter = e.text == "set";
    const bool replacer = e.text == "replace";
    const bool into_inner = e.text == "into_inner";
    if (into_inner && recv_type.is_cell_ref())
        fail(e.pos, "E_TYPE", "cannot move out of a shared Cell reference with .into_inner()");
    require_arity(e, "." + e.text, (setter || replacer) ? 1 : 0, e.args.size() - 1);
    ExprInfo info;
    if (setter || replacer) {
        if (in_phi_map_) fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot modify a Cell [CL-72]");
        if (in_contract_) fail(e.pos, "E_TYPE", "a contract or assert predicate cannot modify a Cell");
        cell_writes_.insert(current_function_);
        const Type t = check_expected(e.args[1], scope, element);
        require_storable_text(t, e.args[1].pos);
        require_signature_type(element, t, e.args[1].pos, "value stored in Cell");
        note_drops(element, e.pos);
        info.method = replacer ? Method::CellReplace : Method::CellSet;
        info.type = replacer ? element : void_type();
    } else if (into_inner) {
        note_drops(element, e.pos);
        info.method = Method::CellIntoInner;
        info.type = element;
    } else {
        if (is_owned(element)) {
            fail(e.pos, "E_MOVE",
                 "cannot copy move-only " + type_text(element) + " from a Cell; use .replace(...) or .into_inner()");
        }
        info.method = Method::CellGet;
        info.type = element;
    }
    return record(e, std::move(info));
}

Type Checker::check_protect_constructor(const Expr& e, const std::string& path, const Scope& scope,
                                   const Type* expected) {
    require_arity(e, path, 1, e.args.size());
    const Type t = expected ? check_expected(e.args[0], scope, *expected) : check_expr(e.args[0], scope);
    if (is_protected(t)) {
        fail(e.args[0].pos, "E_TYPE",
             "`" + path + "` expects unprotected data but receives already protected " + type_text(t) +
                 "; use `.clone()` to copy a protected value");
    }
    if (t.kind == Kind::Never) return t;
    require_value(t, e.args[0].pos, "`" + path + "`");
    if (t.is_borrowed_value()) {
        fail(e.args[0].pos, "E_TYPE",
             "`" + path + "` cannot wrap a borrowed or slice type `" + type_text(t) + "`");
    }
    if (expected) {
        require_assignable(*expected, t, e.args[0].pos, "`" + path + "`");
        return *expected;
    }
    return t;
}

Type Checker::check_float_method(const Expr& e, const Scope& scope, const Type& receiver) {
    const std::string path = "." + e.text + "()";
    const bool finite = e.text == "is_finite";
    const bool observe = finite || e.text == "is_nan";
    require_arity(e, path, observe ? 0 : 1, e.args.size() - 1);
    if (receiver.quantity && !finite)
        fail(e.args.front().pos, "E_UNIT", path + " requires a receiver of f64 without a unit");
    if (!observe) {
        const Expr& argument = e.args[1];
        const Type actual = check_expected(argument, scope, receiver);
        if (actual.quantity)
            fail(argument.pos, "E_UNIT", path + " requires an argument of f64 without a unit");
        require_signature_type(receiver, actual, argument.pos, "argument of `" + path + "`");
    }
    ExprInfo info;
    info.type = observe ? simple_type(Kind::Bool) : receiver;
    info.method = finite ? Method::FloatIsFinite :
        observe ? Method::FloatIsNan : e.text == "min" ? Method::FloatMin : Method::FloatMax;
    return record(e, std::move(info));
}

Type Checker::check_method(const Expr& e, const Scope& scope, const Type* expect) {
    if (e.args.empty()) {
        fail(e.pos, "E_TYPE", "malformed method call without a receiver");
    }
    // 스코프 메서드는 자신의 어휘적 바인더를 직접 빌린다.
    const Expr& target = e.args[0];
    if (target.kind == Expr::Kind::Name) capture_contextual_none(target, scope);
    const auto* bound = target.kind == Expr::Kind::Name ? scope.find(target.text) : nullptr;
    if (bound && bound->kind == Kind::TaskScope) {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "a task scope method does not take a type argument");
        return check_scope_method(e, scope, *bound);
    }
    Type receiver;
    if (target.kind == Expr::Kind::Unary && compact(target.text) == "*") {
        const Expr& inner = target.args.front();
        const Type ref_t = inner.kind == Expr::Kind::Name && shared_structure_place(inner, scope)
            ? check_name(inner, scope, true)
            : check_expr(inner, scope);
        if (ref_t.kind == Kind::Never) return record(e, ref_t);
        if ((!ref_t.is_ref() || !ref_t.is_borrowed_value()) && !is_box(ref_t)) {
            fail(target.pos, "E_TYPE",
                 "cannot dereference a value of type " + display_type(ref_t) + " that is not a reference");
        }
        Type inner_t = ref_t.is_ref() ? strip_borrow(ref_t) : box_payload(ref_t);
        record(target, inner_t);
        receiver = ref_t.is_ref() ? ref_t : std::move(inner_t);
    } else {
        receiver = bound && (bound->is_cell_ref() || bound->is_borrowed_value())
            ? check_name(target, scope, true)
            : check_expr(target, scope);
    }
    require_value(receiver, e.args[0].pos, "method `." + e.text + "()`");
    const std::string& name = e.text;
    if (is_box(receiver.referent()) && name == "clone" && !e.method_type_argument) {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(box_payload(receiver.referent()), e.pos);
        ExprInfo info;
        info.method = Method::BoxClone;
        info.type = struct_type(*receiver.referent().structure);
        return record(e, std::move(info));
    }
    if (const bool arc_init = is_arc(receiver); arc_init && name == "clone" && !e.method_type_argument) {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::ArcClone;
        info.type = struct_type(*receiver.struct_info());
        return record(e, std::move(info));
    }
    std::size_t box_deref_depth = 0;
    if (!is_arc(receiver)) {
        while (is_box(receiver.referent())) {
            const Type inner = box_payload(receiver.referent());
            receiver = receiver.is_ref() && receiver.is_borrowed_value()
                ? ref_type(inner, receiver.is_exclusive_borrow() ? Mutability::Mutable : Mutability::Shared)
                : inner;
            ++box_deref_depth;
        }
    }
    const bool shared_owner = is_arc(receiver);
    const Type result = [&]() -> Type {
    const Type& target_type = arc_receiver_type(receiver);
    Type recv_val = resolve_type_vars(receiver.referent());
    if (recv_val.kind == Kind::RawPtr) {
        if (name == "is_null") {
            if (e.method_type_argument)
                fail(e.method_type_argument->pos, "E_TYPE", "method `.is_null()` does not take a type argument");
            require_arity(e, ".is_null", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::PtrIsNull;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "cast") {
            require_arity(e, ".cast", 0, e.args.size() - 1);
            if (!e.method_type_argument || !e.extra_method_type_arguments.empty()) {
                fail(e.pos, "E_TYPE", "`.cast` requires one target type argument, e.g. `p.cast::<i32>()`");
            }
            Type target_elem = resolve_type(*e.method_type_argument, e.method_type_argument->pos);
            if (leaf_type(target_elem).kind == Kind::Slice) {
                fail(e.method_type_argument->pos, "E_TYPE",
                     "a raw pointer cannot point to a slice type `" + type_text(target_elem) + "`");
            }
            if (is_protected(target_elem)) {
                fail(e.method_type_argument->pos, "E_PHI",
                     "protected type `" + type_text(target_elem) + "` cannot be used behind a raw pointer");
            }
            ExprInfo info;
            info.method = Method::PtrCast;
            info.type = raw_ptr_type(std::move(target_elem), recv_val.is_mutable_ptr());
            return record(e, std::move(info));
        }
        if (name == "add" || name == "sub" || name == "offset" || name == "wrapping_add" ||
            name == "wrapping_sub" || name == "wrapping_offset" || name == "byte_add" ||
            name == "byte_sub" || name == "byte_offset") {
            fail(e.pos, "E_TYPE",
                 "pointer arithmetic method `." + name + "()` on `" + display_type(receiver) +
                     "` is not supported [CL-25]");
        }
        fail(e.pos, "E_NAME", display_type(receiver) + " has no method `." + name + "()`");
    }
    if (recv_val.is_numeric_var() && recv_val.quantity && e.method_type_argument &&
        (name == "checked_convert" || name == "round_convert") &&
        infer_ctx_ && !infer_ctx_->vars[find_var(recv_val.infer_var)].float_var) {
        const Type target = resolve_type(*e.method_type_argument);
        if (target.kind == Kind::Int32 || target.kind == Kind::Int64) {
            Type int_qty = number_type(recv_val.unit, true);
            int_qty.kind = target.kind;
            (void)try_unify(int_qty, recv_val, e.args[0].pos);
            recv_val = resolve_type_vars(recv_val);
        }
    }
    if ((recv_val.kind == Kind::Int32 || recv_val.kind == Kind::Int64) &&
        (name == "checked_convert" || name == "round_convert"))
        return check_integer_unit_convert(e, scope, recv_val);
    const Function* selected = receiver_method(target_type, name);
    if (e.method_type_argument && !selected)
        fail(e.pos, "E_NAME", display_type(receiver) + " has no generic method `." + name + "()`");
    if (recv_val.is_numeric_var() && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite")) {
        if (infer_ctx_ && !infer_ctx_->vars[find_var(recv_val.infer_var)].int_only) {
            (void)try_unify(number_type(recv_val.unit, recv_val.quantity), recv_val, e.args[0].pos);
            recv_val = resolve_type_vars(recv_val);
        } else {
            recv_val = materialize_default(recv_val, e.args[0].pos);
        }
    }
    if (recv_val.kind == Kind::Number && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite"))
        return check_float_method(e, scope, recv_val);
    if (recv_val.kind == Kind::Slice)
        return check_slice_method(e, scope, recv_val);
    if (recv_val.kind == Kind::Struct && recv_val.structure->is_vector() &&
        (name == "len" || name == "is_empty" || name == "push" || name == "pop" || name == "clear" ||
         name == "remove" || name == "swap_remove" || name == "retain" || name == "map" || name == "filter" ||
         name == "fold" || name == "any" || name == "all" || name == "clone"))
        return check_vector_method(e, scope, recv_val);
    if (recv_val.kind == Kind::Channel && (name == "send" || name == "recv")) {
        return check_channel_method(e, scope);
    }
    if (recv_val.kind == Kind::Atomic && (name == "load" || name == "store")) {
        return check_atomic_method(e, scope);
    }
    if (recv_val.kind == Kind::Cell) {
        if (name == "get" || name == "set" || name == "replace" || name == "into_inner")
            return check_cell_method(e, scope);
        if (receiver.is_cell_ref())
            fail(e.pos, "E_TYPE", "a shared Cell reference supports only .get(), .set() and .replace()");
    }
    if (target_type.kind == Kind::Struct && target_type.structure->is_sync()) {
        return check_sync_method(e, scope, receiver, target_type, shared_owner);
    }
    if (selected) {
        const auto& decl = *target_type.structure->decl;
        const bool is_concept_impl = analysis_.concept_impl_methods.contains(selected);
        if (decl.pos.file != e.pos.file) {
            if (!decl.exported || (!selected->exported && !is_concept_impl))
                fail(e.pos, "E_MODULE_PRIVATE", "method `." + name + "()` is private to its defining module");
        } else if (selected->pos.file != e.pos.file && !selected->exported && !is_concept_impl) {
            fail(e.pos, "E_MODULE_PRIVATE", "method `." + name + "()` is private to its defining module");
        }
        const bool fn_callback = is_fn_callback_bound(*selected);
        if (fn_callback && e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "a Fn method infers the callback type from its argument");
        if (selected->uses_receiver_type_parameter && e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "this method uses the receiver's type argument");
        if (selected->type_parameter && !fn_callback && !selected->uses_receiver_type_parameter && !e.method_type_argument)
            fail(e.pos, "E_TYPE", "generic method `." + name + "` requires an explicit type argument");
        if (!selected->type_parameter && e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `." + name + "()` does not take a type argument");
        if (selected->type_parameter && in_cell_)
            fail(e.pos, "E_TYPE", "call a generic method from a function in the loaded module");
        std::vector<Type> receiver_type_args;
        if (selected->uses_receiver_type_parameter) {
            if (const auto impl_it = analysis_.impl_method_decl.find(selected);
                impl_it != analysis_.impl_method_decl.end()) {
                if (!match_impl_type_args(*impl_it->second, *target_type.structure, receiver_type_args)) {
                    fail(e.pos, "E_TYPE",
                         "method `." + name + "()` does not match receiver `" + type_text(target_type) + "`");
                }
            } else {
                receiver_type_args = target_type.structure->all_type_arguments();
            }
        }
        const Function& method = fn_callback ? specialize_callback_method(*selected, e, scope) :
            selected->uses_receiver_type_parameter ? specialize_method(*selected, std::move(receiver_type_args), e.pos) :
            e.method_type_argument ? specialize_explicit_method(*selected, *e.method_type_argument, e.extra_method_type_arguments, e.pos) : *selected;
        if (decl.pos.file != e.pos.file)
            require_imported_signature(method, e.pos, "." + name);
        if (shared_owner && (!method.borrowed_receiver() || method.mutable_receiver()))
            fail(e.pos, "E_BORROW", "an Arc payload supports only shared receiver methods");
        const auto invoke = [&](const Type& value) {
            const Type result = check_user_call(e, method, "." + name, scope, nullptr, &value);
            auto& checked = analysis_.exprs.at(&e);
            checked.arc_receiver = shared_owner;
            if (selected->type_parameter) checked.method_template = selected;
            if (shared_owner && (result.is_borrowed() || !result.text_loans.empty()))
                fail(e.pos, "E_BORROW", "a borrow may not escape an Arc receiver method");
            return result;
        };
        if (!method.borrowed_receiver()) {
            if (target.kind == Expr::Kind::Unary && compact(target.text) == "*") {
                if (receiver.is_ref() && !is_copy_type(receiver.referent())) {
                    fail(e.pos, "E_BORROW",
                         "cannot move non-Copy value out of dereference `*" + target.args.front().text +
                             "` to call `." + name + "()`");
                }
                return invoke(receiver.is_ref() ? receiver.referent() : receiver);
            }
            return invoke(receiver);
        }
        Type reference = with_borrow(target_type, method.mutable_receiver() ? Mutability::Mutable : Mutability::Shared);
        if (reference.is_exclusive_borrow()) {
            const Expr& root = place_root(target);
            const auto* owner = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
            if (!owner || !(owner->is_mutable || owner->is_exclusive_borrow()))
                fail(target.pos, "E_BORROW", "a mutable method receiver requires a named var or a mutable receiver field");
            if (in_contract_ && predicate_outer_->find(root.text) == owner)
                fail(target.pos, "E_TYPE", "a contract or assert predicate cannot call a mutable method on an enclosing binding");
        }
        return invoke(reference);
    }
    if (!selected && target_type.kind == Kind::Struct && target_type.structure) {
        const auto& st = *target_type.structure;
        if (const auto fi = st.field_indices.find(field_key(name)); fi != st.field_indices.end()) {
            const Type& fty = st.fields[fi->second];
            if (fty.kind == Kind::FnPtr && fty.fn_sig) {
                if (st.decl->pos.file != e.pos.file) {
                    const std::string what = "field `" + name + "` of `" + spelled(st, e.pos.file) + "`";
                    if (!st.decl->fields.at(fi->second).exported) {
                        fail(e.pos, "E_MODULE_PRIVATE",
                             what + " is private to its module; the module must declare it `export " + name +
                                 ": ...` to let other modules read it");
                    }
                    require_visible(fty, e.pos, what);
                }
                ExprInfo info;
                info.indirect_call = true;
                info.ref_field_call = true;
                info.field_index = fi->second;
                check_fn_ptr_call_args(e, scope, *fty.fn_sig, 1, info);
                info.type = resolve_type_vars(fty.fn_sig->result);
                return record(e, std::move(info));
            }
        }
    }
    if (name == "len" && recv_val.kind == Kind::Array) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::Len;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    if (is_option(receiver) && (name == "is_some" || name == "is_none")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_some" ? Method::OptionIsSome : Method::OptionIsNone;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && (name == "is_ok" || name == "is_err")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_ok" ? Method::ResultIsOk : Method::ResultIsErr;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(option_payload(*receiver.struct_info()), e.pos);
        ExprInfo info;
        info.method = Method::OptionClone;
        info.type = struct_type(*receiver.struct_info());
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::Phi && name == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(phi_inner(recv_val), e.pos, true);
        ExprInfo info;
        info.method = Method::PhiClone;
        info.type = recv_val;
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::Secret) {
        if (e.method_type_argument) {
            fail(e.method_type_argument->pos, "E_TYPE",
                 "method `." + name + "()` on `" + type_text(recv_val) + "` does not take a type argument");
        }
        if (name == "ct_eq") {
            require_arity(e, ".ct_eq", 1, e.args.size() - 1);
            const Type other = check_shared_structure_argument(e.args[1], scope);
            if (other.kind == Kind::Never) return record(e, other);
            require_assignable(ref_type(recv_val, Mutability::Shared), other, e.args[1].pos,
                               "argument of `.ct_eq()`");
            ExprInfo info;
            info.method = Method::SecretCtEq;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "byte_len") {
            require_arity(e, ".byte_len", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::SecretByteLen;
            info.type = simple_type(Kind::Int32);
            return record(e, std::move(info));
        }
        if (name == "is_empty") {
            require_arity(e, ".is_empty", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::SecretIsEmpty;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "try_mlock") {
            if (in_phi_map_)
                fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call `.try_mlock()` [CL-72]");
            if (in_contract_)
                fail(e.pos, "E_TYPE", "a contract predicate cannot call `.try_mlock()`");
            require_arity(e, ".try_mlock", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::SecretTryMlock;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "clone") {
            fail(e.pos, "E_PHI", "Secret<T> cannot be cloned [CL-43]");
        }
        if (name == "reveal" || name == "map") {
            fail(e.pos, "E_PHI",
                 type_text(recv_val) + " cannot be revealed or mapped as plaintext [CL-43]");
        }
        fail(e.pos, "E_PHI",
             type_text(recv_val) + " has no method `." + name +
                 "()`; pinned secrets only support `.ct_eq(&other)`, `.byte_len()`, `.is_empty()`, and `.try_mlock()` [CL-43]");
    }
    if (recv_val.kind == Kind::PatientId && name == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::Clone;
        info.type = simple_type(Kind::PatientId);
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::PatientId && name == "matches") {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `.matches()` does not take a type argument");
        require_arity(e, ".matches", 1, e.args.size() - 1);
        const Type other = check_shared_structure_argument(e.args[1], scope);
        if (other.kind == Kind::Never) return record(e, other);
        require_assignable(ref_type(simple_type(Kind::PatientId), Mutability::Shared), other, e.args[1].pos,
                           "argument of `.matches()`");
        ExprInfo info;
        info.method = Method::PatientIdMatches;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::PatientId && name == "is_empty") {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `.is_empty()` does not take a type argument");
        require_arity(e, ".is_empty", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::PatientIdIsEmpty;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_terminology_code(recv_val.kind) && name == "as_str") {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `.as_str()` does not take a type argument");
        require_arity(e, ".as_str", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::CodeAsStr;
        info.type = simple_type(Kind::Text);
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::Phi && receiver.is_borrowed_value() && (name == "reveal" || name == "map")) {
        fail(e.pos, "E_MOVE",
             "cannot move borrowed " + type_text(receiver) + " into `." + name + "()`; call `.clone()` first");
    }
    if (receiver.is_borrowed_value())
        fail(e.pos, "E_NAME", type_text(receiver) + " has no shared method `." + name + "()`");
    // 명시한 같은 문서용 픽스처에서 가져온 명목 타입과 선택한 함수만 대상이다.
    // 일반 메서드와 지역 타입은 기존 경로로 해석한다.
    if (program_.doc_prelude && receiver.kind == Kind::Struct &&
        receiver.structure->decl->pos.file == *program_.doc_prelude) {
        const auto* selected = modules::selected_member(program_.modules, e.pos.file, name);
        if (selected && selected->kind == LinkedExport::Kind::Function && selected->owner == *program_.doc_prelude) {
            const auto* fn = module_callee(e, name, nullptr);
            return check_user_call(e, *fn, "." + name, scope, nullptr, &receiver);
        }
    }
    if (is_option(receiver) && (name == "is_some" || name == "is_none")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_some" ? Method::OptionIsSome : Method::OptionIsNone;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "unwrap_or") {
        require_arity(e, ".unwrap_or", 1, e.args.size() - 1);
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type fallback = check_expected(e.args[1], scope, inner);
        require_signature_type(inner, fallback, e.args[1].pos, "Option.unwrap_or fallback");
        ExprInfo info;
        info.method = Method::OptionUnwrapOr;
        info.type = inner;
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "and_then") {
        require_arity(e, ".and_then", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Option.and_then requires a synchronous closure with one parameter");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_type = analysis_.signatures.at(&mapper.body).result;
        if (!is_option(out_type))
            fail(argument.pos, "E_TYPE", "Option.and_then closure must return an Option, got " + type_text(out_type));
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::OptionAndThen;
        info.closure = &mapper;
        info.type = out_type;
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && (name == "is_ok" || name == "is_err")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_ok" ? Method::ResultIsOk : Method::ResultIsErr;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "unwrap_or") {
        require_arity(e, ".unwrap_or", 1, e.args.size() - 1);
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.unwrap_or is not supported");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type fallback = check_expected(e.args[1], scope, inner);
        require_signature_type(inner, fallback, e.args[1].pos, "Result.unwrap_or fallback");
        ExprInfo info;
        info.method = Method::ResultUnwrapOr;
        info.type = inner;
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "and_then") {
        require_arity(e, ".and_then", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.and_then requires a synchronous closure with one parameter");
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.and_then is not supported; use match instead");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type& err_type = receiver.structure->variants.at(1).fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_type = analysis_.signatures.at(&mapper.body).result;
        if (!is_checked_result(out_type))
            fail(argument.pos, "E_TYPE", "Result.and_then closure must return a Result, got " + type_text(out_type));
        require_signature_type(err_type, result_error_type(*out_type.structure), argument.pos,
                               "Result.and_then error type");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultAndThen;
        info.closure = &mapper;
        info.type = out_type;
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "map_err") {
        require_arity(e, ".map_err", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.map_err requires a synchronous closure with one parameter");
        const Type ok_type = receiver.structure->variants.front().fields.empty()
            ? void_type() : receiver.structure->variants.front().fields.front();
        const Type& err_type = receiver.structure->variants.at(1).fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &err_type, false);
        const Type& out_err = analysis_.signatures.at(&mapper.body).result;
        if (out_err.kind == Kind::Void || out_err.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Result.map_err closure must return a value");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultMapErr;
        info.closure = &mapper;
        info.type = struct_type(*explicit_result(ok_type, out_err, e.pos));
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "map") {
        require_arity(e, ".map", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Option.map requires a synchronous closure with one parameter");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_inner = analysis_.signatures.at(&mapper.body).result;
        if (!storable_option_payload(out_inner))
            fail(argument.pos, "E_TYPE", "Option.map closure must return a storable value");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::OptionMap;
        info.closure = &mapper;
        info.type = struct_type(option_type(out_inner, e.pos));
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "map") {
        require_arity(e, ".map", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.map requires a synchronous closure with one parameter");
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.map is not supported; use match instead");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type& err_type = receiver.structure->variants.at(1).fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_inner = analysis_.signatures.at(&mapper.body).result;
        if (out_inner.kind == Kind::Void || out_inner.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Result.map closure must return a value");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultMap;
        info.closure = &mapper;
        info.type = struct_type(*explicit_result(out_inner, err_type, e.pos));
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "map_or") {
        require_arity(e, ".map_or", 2, e.args.size() - 1);
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.map_or is not supported; use match instead");
        const auto& argument = e.args[2];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.map_or requires a synchronous closure with one parameter");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_type = analysis_.signatures.at(&mapper.body).result;
        if (out_type.kind == Kind::Void || out_type.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Result.map_or closure must return a value");
        const Type fallback = check_expected(e.args[1], scope, out_type);
        require_signature_type(out_type, fallback, e.args[1].pos, "Result.map_or default");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultMapOr;
        info.closure = &mapper;
        info.type = out_type;
        info.predicate_call = in_contract_;
        return record(e, std::move(info));
    }
    if (receiver.kind == Kind::Phi && name == "map") {
        require_arity(e, ".map", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if (argument.kind != Expr::Kind::Closure || argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Phi.map requires a synchronous closure with one parameter");
        const Type inner = phi_inner(receiver);
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, true);
        const Type& out_inner = analysis_.signatures.at(&mapper.body).result;
        if (out_inner.kind == Kind::Void || out_inner.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Phi.map closure must return a value");
        if (out_inner.kind == Kind::Phi)
            fail(argument.pos, "E_TYPE", "nested Phi<Phi<...>> is not allowed");
        if (contains_secret(out_inner))
            fail(argument.pos, "E_PHI", "Phi.map closure cannot wrap Secret<T> inside Phi [CL-43]");
        if (leaf_type(out_inner).kind == Kind::Closure)
            fail(argument.pos, "E_TYPE", "Phi.map closure cannot return a closure");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        if (current_function_) phi_map_effects_.insert(current_function_);
        ExprInfo info;
        info.method = Method::PhiMap;
        info.closure = &mapper;
        info.type = phi_type(out_inner);
        return record(e, std::move(info));
    }
    std::vector<Type> args;
    args.reserve(e.args.size() - 1);
    bool recovered_async_borrow = false;
    for (std::size_t i = 1; i < e.args.size(); ++i) {
        const Expr& arg = e.args[i];
        try {
            args.push_back(check_expr(arg, scope));
        } catch (const Diagnostic& d) {
            if (arg.kind == Expr::Kind::Closure && arg.closure_async && d.code == "E_BORROW" &&
                prefix_diagnostics_.size() < local_body_recovery_limit_) {
                prefix_diagnostics_.push_back(d);
                sort_body_diagnostics_ = true;
                const Type never = simple_type(Kind::Never);
                record(arg, never);
                args.push_back(never);
                recovered_async_borrow = true;
                continue;
            }
            throw;
        }
    }
    if (recovered_async_borrow) return record(e, simple_type(Kind::Never));
    ExprInfo info;

    if (receiver.kind == Kind::Never) return record(e, receiver);
    if (name == "clone") {
        require_arity(e, "." + name, 0, args.size());
        if (receiver.kind == Kind::Text && receiver.owned_text)
            return check_owned_text_copy(e, receiver);
        if (is_owned(receiver)) fail(e.pos, "E_MOVE", "cannot clone move-only " + type_text(receiver));
        info.method = Method::Clone;
        info.type = receiver;
        return record(e, std::move(info));
    }

    if (name == "len" && receiver.kind == Kind::Array) {
        // 길이만 보고하므로 보호된 원소에도 허용된다.
        require_arity(e, "." + name, 0, args.size());
        info.method = Method::Len;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }

    if (name == "distance" && receiver.kind == Kind::Point) {
        require_arity(e, "." + name, 1, args.size());
        const Type& other = args[0];
        if (other.kind == Kind::Point && other.frame != receiver.frame) {
            fail(e.args[1].pos, "E_SPACE",
                 "cannot measure distance between " + type_text(receiver) + " and " +
                     type_text(other) + frame_change(other.frame, receiver.frame,
                         "; transform one point explicitly first", ", e.g. "));
        }
        require_assignable(receiver, other, e.args[1].pos, "argument of `.distance()`");
        info.method = Method::Distance;
        info.type = number_type(mm_, true);
        return record(e, std::move(info));
    }

    if (receiver.kind == Kind::Phi && name == "reveal") {
        if (in_phi_map_) fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call `.reveal()` [CL-72]");
        if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot call `.reveal()`");
        require_arity(e, ".reveal", 1, args.size());
        require_assignable(simple_type(Kind::Text), args[0], e.args[1].pos, "audit reason for `.reveal()`");
        if (e.args.size() > 1 && e.args[1].kind == Expr::Kind::String) {
            if (const char* err = salus::validate_phi_reveal_reason(e.args[1].text)) {
                fail(e.args[1].pos, "E_PHI", err);
            }
        }
        if (current_function_) phi_reveal_effects_.insert(current_function_);
        info.method = Method::PhiReveal;
        info.type = phi_inner(receiver);
        return record(e, std::move(info));
    }

    if (is_protected(receiver)) {
        fail(e.pos, "E_PHI",
             type_text(receiver) + " has no method `." + name +
                 "()`; protected patient data cannot be extracted or inspected, only cloned");
    }
    if (name == "into") {
        require_arity(e, ".into", 0, args.size());
        if (receiver.is_text() && !receiver.is_owned_text()) {
            if (!expect || !expect->is_owned_text())
                fail(e.pos, "E_TYPE", ".into() on str needs an expected String type");
            return check_owned_text_copy(e, receiver);
        }
        if (!expect || expect->kind != Kind::Int64 || expect->quantity)
            fail(e.pos, "E_TYPE", ".into() needs an expected i64 type");
        const Type concrete_recv = materialize_default(receiver, e.args[0].pos);
        if (!widens_to_i64(concrete_recv.kind) || concrete_recv.quantity)
            fail(e.pos, "E_TYPE", "cannot convert " + type_text(concrete_recv) + " to i64 with .into() without losing values");
        info.type = *expect;
        info.method = Method::Into;
        return record(e, std::move(info));
    }
    fail(e.pos, "E_NAME", display_type(receiver) + " has no method `." + name + "()`");
    }();
    if (box_deref_depth > 0) {
        const auto it = analysis_.exprs.find(&e);
        if (it != analysis_.exprs.end()) it->second.box_deref_depth = box_deref_depth;
    }
    return result;
}

void Checker::check_cloneable_type(const Type& t, Position pos, bool phi_context,
                                    std::unordered_set<const StructInfo*>* seen) {
    if (t.kind == Kind::Secret || contains_secret(t)) {
        fail(pos, "E_PHI", "cannot clone `" + type_text(t) + "` because `Secret<T>` is non-cloneable [CL-43]");
    }
    if (t.kind == Kind::PatientId) return;
    if (t.kind == Kind::Phi) {
        check_cloneable_type(phi_inner(t), pos, true, seen);
        return;
    }
    if (!is_owned(t) || (t.kind == Kind::Text && t.owned_text) || is_arc(t)) return;
    if (t.kind == Kind::Array && t.element) {
        check_cloneable_type(*t.element, pos, phi_context, seen);
        return;
    }
    if (t.kind == Kind::Struct && t.structure) {
        std::unordered_set<const StructInfo*> local_seen;
        if (!seen) seen = &local_seen;
        if (!seen->insert(t.structure).second) return;
        struct SeenPop {
            std::unordered_set<const StructInfo*>& set;
            const StructInfo* key;
            ~SeenPop() { set.erase(key); }
        } pop_guard{*seen, t.structure};
        if (t.structure->is_box()) {
            check_cloneable_type(box_payload(t), pos, phi_context, seen);
            return;
        }
        if (const Type* vec_elem = t.structure->vector_element()) {
            check_cloneable_type(*vec_elem, pos, phi_context, seen);
            return;
        }
        if (is_option(t)) {
            check_cloneable_type(option_payload(*t.structure), pos, phi_context, seen);
            return;
        }
        if (is_checked_result(t)) {
            check_cloneable_type(result_success_type(*t.structure), pos, phi_context, seen);
            check_cloneable_type(result_error_type(*t.structure), pos, phi_context, seen);
            return;
        }
        if (t.structure->is_tuple()) {
            for (const Type& f : t.structure->fields) {
                check_cloneable_type(f, pos, phi_context, seen);
            }
            return;
        }
        const Function* clone_fn = receiver_method(t, "clone");
        if (!clone_fn || !clone_fn->borrowed_receiver() || clone_fn->mutable_receiver() ||
            clone_fn->params.size() != 1) {
            fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
        }
        if (clone_fn->is_async) {
            fail(pos, "E_TYPE", "`.clone()` on `" + type_text(t) + "` cannot be `async`");
        }
        const bool is_concept_impl = analysis_.concept_impl_methods.contains(clone_fn);
        const bool foreign_decl_private =
            t.structure->decl->pos.file != pos.file &&
            (!t.structure->decl->exported || (!clone_fn->exported && !is_concept_impl));
        const bool foreign_method_private =
            t.structure->decl->pos.file == pos.file &&
            clone_fn->pos.file != pos.file && !clone_fn->exported && !is_concept_impl;
        if (foreign_decl_private || foreign_method_private) {
            fail(pos, "E_MODULE_PRIVATE",
                 "method `.clone()` on `" + type_text(t) + "` is private to its defining module");
        }
        const Function* chosen = clone_fn;
        if (clone_fn->type_parameter) {
            if (!clone_fn->uses_receiver_type_parameter) {
                fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
            }
            std::vector<Type> type_args;
            if (const auto impl_it = analysis_.impl_method_decl.find(clone_fn);
                impl_it != analysis_.impl_method_decl.end()) {
                if (!match_impl_type_args(*impl_it->second, *t.structure, type_args)) {
                    fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
                }
            } else {
                type_args = t.structure->all_type_arguments();
            }
            chosen = &specialize_method(*clone_fn, std::move(type_args), pos);
        }
        const auto sig_it = analysis_.signatures.find(chosen);
        if (sig_it == analysis_.signatures.end() || !same_type(sig_it->second.result, t)) {
            fail(pos, "E_MOVE", "`.clone()` on `" + type_text(t) + "` must return `" + type_text(t) + "`");
        }
        if (phi_context) {
            restricted_calls_.push_back({pos, chosen, "Phi.clone", chosen->name});
        }
        note_call(*chosen, pos);
        analysis_.element_clone_methods[t.structure] = chosen;
        return;
    }
    fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
}

Type Checker::check_slice_method(const Expr& e, const Scope& scope, const Type& slice) {
    if (!slice.element) fail(e.pos, "E_TYPE", "malformed slice type");
    const Type& element = *slice.element;
    ExprInfo info;
    if (e.text == "len") {
        require_arity(e, ".len", 0, e.args.size() - 1);
        info.method = Method::SliceLen;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    if (e.text == "is_empty") {
        require_arity(e, ".is_empty", 0, e.args.size() - 1);
        info.method = Method::SliceIsEmpty;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (e.text == "get") {
        require_arity(e, ".get", 1, e.args.size() - 1);
        if (is_owned(element))
            fail(e.pos, "E_TYPE", "slice `.get()` requires a Copy element type; use `slice[i]` for non-Copy elements");
        const Type idx = check_expected(e.args[1], scope, simple_type(Kind::Int32));
        require_assignable(simple_type(Kind::Int32), idx, e.args[1].pos, "slice index");
        info.method = Method::SliceGet;
        info.type = idx.kind == Kind::Never ? simple_type(Kind::Never)
                                            : struct_type(option_type(element, e.pos));
        return record(e, std::move(info));
    }
    if (e.text == "first" || e.text == "last") {
        require_arity(e, "." + e.text, 0, e.args.size() - 1);
        if (is_owned(element))
            fail(e.pos, "E_TYPE", "slice `." + e.text + "()` requires a Copy element type; use `slice[i]` for non-Copy elements");
        info.method = e.text == "first" ? Method::SliceFirst : Method::SliceLast;
        info.type = struct_type(option_type(element, e.pos));
        return record(e, std::move(info));
    }
    fail(e.pos, "E_NAME",
         type_text(slice) + " has no method `." + e.text +
             "()`; slice methods are .len(), .is_empty(), .get(index), .first(), and .last()");
}

Type Checker::check_vector_method(const Expr& e, const Scope& scope, const Type& vector) {
    ExprInfo info;
    if (e.text == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(*vector.structure->vector_element(), e.pos);
        info.method = Method::VecClone;
        info.type = struct_type(*vector.structure);
        return record(e, std::move(info));
    }
    if (e.text == "len") {
        require_arity(e, ".len", 0, e.args.size() - 1);
        info.method = Method::VecLen;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    if (e.text == "is_empty") {
        require_arity(e, ".is_empty", 0, e.args.size() - 1);
        info.method = Method::VecIsEmpty;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (e.text == "any" || e.text == "all") {
        require_arity(e, "." + e.text, 1, e.args.size() - 1);
        const Type& element = *vector.structure->vector_element();
        if (is_owned(element))
            fail(e.pos, "E_MOVE", "Vec." + e.text + " currently requires a Copy element type");
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Vec." + e.text + " requires a synchronous closure with one parameter");
        const ClosureInfo& cb = check_closure(argument, scope, &element);
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &cb;
        closure_info.closure = &cb;
        record(argument, std::move(closure_info));
        note_call(cb.body, e.pos);
        info.method = e.text == "any" ? Method::VecAny : Method::VecAll;
        info.closure = &cb;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (e.text == "fold") {
        require_arity(e, ".fold", 2, e.args.size() - 1);
        const Type& element = *vector.structure->vector_element();
        if (is_owned(element))
            fail(e.pos, "E_MOVE", "Vec.fold currently requires a Copy element type");
        const Type init_type = check_expr(e.args[1], scope);
        if (init_type.kind == Kind::Void || init_type.kind == Kind::Never)
            fail(e.args[1].pos, "E_TYPE", "Vec.fold initial accumulator must be a value");
        if (is_owned(init_type))
            fail(e.args[1].pos, "E_MOVE", "Vec.fold accumulator currently requires a Copy type");
        const auto& argument = e.args[2];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 2)
            fail(argument.pos, "E_TYPE", "Vec.fold requires a synchronous closure with two parameters (acc, elem)");
        const ClosureInfo& cb = check_closure(argument, scope, nullptr, &init_type, false, &element);
        const Type out_type = resolve_type_vars(analysis_.signatures.at(&cb.body).result);
        const Type resolved_init = resolve_type_vars(init_type);
        require_signature_type(resolved_init, out_type, argument.pos, "Vec.fold accumulator");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &cb;
        closure_info.closure = &cb;
        record(argument, std::move(closure_info));
        note_call(cb.body, e.pos);
        info.method = Method::VecFold;
        info.closure = &cb;
        info.type = resolve_type_vars(resolved_init);
        return record(e, std::move(info));
    }
    if (e.text == "map" || e.text == "filter") {
        const bool is_filter = e.text == "filter";
        require_arity(e, "." + e.text, 1, e.args.size() - 1);
        const Type& element = *vector.structure->vector_element();
        if (is_owned(element))
            fail(e.pos, "E_MOVE", "Vec." + e.text + " currently requires a Copy element type");
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Vec." + e.text + " requires a synchronous closure with one parameter");
        const ClosureInfo& cb = is_filter
            ? check_closure(argument, scope, &element)
            : check_closure(argument, scope, nullptr, &element, false);
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &cb;
        closure_info.closure = &cb;
        record(argument, std::move(closure_info));
        note_call(cb.body, e.pos);
        info.method = is_filter ? Method::VecFilter : Method::VecMap;
        info.closure = &cb;
        if (is_filter) {
            info.type = struct_type(*vector.structure);
        } else {
            const Type& out_inner = analysis_.signatures.at(&cb.body).result;
            if (out_inner.kind == Kind::Void || out_inner.kind == Kind::Never)
                fail(argument.pos, "E_TYPE", "Vec.map closure must return a value");
            info.type = struct_type(*vector_type_of(out_inner, e.pos));
        }
        return record(e, std::move(info));
    }
    const bool remove = e.text == "remove";
    const bool swap_remove = e.text == "swap_remove";
    const bool pop = e.text == "pop";
    const bool clear = e.text == "clear";
    require_arity(e, "." + e.text, (pop || clear) ? 0 : 1, e.args.size() - 1);
    const Expr& target = e.args.front();
    const Expr& root = place_root(target);
    const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
    if (vector_loan_) {
        const VectorLoan place = vector_place(target, scope);
        for (auto* loan = vector_loan_; loan; loan = loan->outer) {
            if (place.root == loan->root && place.fields == loan->fields)
                fail(target.pos, "E_BORROW", "cannot change a Vec while it is borrowed for iteration");
        }
    }
    if (binding && binding->is_borrowed_value() && !binding->is_exclusive_borrow()) {
        if (e.text == "retain")
            fail(target.pos, "E_BORROW", "cannot retain Vec elements through a shared structure reference");
        if (remove || swap_remove)
            fail(target.pos, "E_BORROW", "cannot remove from a Vec through a shared structure reference");
        if (e.text == "push")
            fail(target.pos, "E_BORROW", "cannot push into a Vec through a shared structure parameter");
        fail(target.pos, "E_BORROW", "cannot mutate a Vec through a shared structure reference");
    }
    if (!binding || !(binding->is_mutable || binding->is_exclusive_borrow()))
        fail(target.pos, "E_TYPE", "Vec." + e.text + " requires a named var or a field of a named var");
    if (in_contract_ && predicate_outer_->find(root.text) == binding)
        fail(target.pos, "E_TYPE", "a contract or assert predicate cannot change an enclosing Vec");
    const Type& element = *vector.structure->vector_element();
    note_drops(element, e.pos);
    if (pop) {
        if (!storable_option_payload(element))
            fail(e.pos, "E_TYPE", "Vec.pop requires an Option-storable element type");
        info.method = Method::VecPop;
        info.type = struct_type(option_type(element, e.pos));
        return record(e, std::move(info));
    }
    if (clear) {
        info.method = Method::VecClear;
        info.type = void_type();
        return record(e, std::move(info));
    }
    const auto& argument = e.args[1];
    if (e.text == "retain") {
        if (argument.kind != Expr::Kind::Closure || argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Vec.retain requires a non-capturing closure with one parameter");
        const ClosureInfo& predicate = check_closure(argument, scope, &element);
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &predicate;
        closure_info.closure = &predicate;
        record(argument, std::move(closure_info));
        note_call(predicate.body, e.pos);
        info.method = Method::VecRetain;
        info.closure = &predicate;
        info.predicate_call = in_contract_;
        return record(e, std::move(info));
    }
    if (remove || swap_remove) {
        const Type index = simple_type(Kind::Int32);
        require_signature_type(index, check_expected(argument, scope, index), argument.pos, "Vec." + e.text + " index");
        info.method = swap_remove ? Method::VecSwapRemove : Method::VecRemove;
        info.type = element;
        return record(e, std::move(info));
    }
    const Type value = check_expected(argument, scope, element);
    require_storable_text(value, argument.pos);
    require_signature_type(element, value, argument.pos, "argument of `.push()`");
    if (element.kind == Kind::Number && value.quantity && !element.quantity)
        fail(argument.pos, "E_UNIT", "Vec element type must retain its dimensionless unit; declare Vec<f64[1]>");
    info.method = Method::VecPush;
    return record(e, std::move(info));
}

void Checker::require_task_context(Position pos, const std::string& what) {
    if (in_contract_) {
        fail(pos, "E_TYPE", "a contract or assert predicate cannot use " + what);
    }
    const Function& fn = *current_function_;
    if (fn.parameter_default)
        fail(pos, "E_TYPE", "a parameter default expression cannot use " + what);
    if (!fn.name.empty() && fn.name.front() == '~') {
        fail(pos, "E_TYPE", "a destructor cannot use " + what);
    }
    if (!fn.is_async) {
        fail(pos, "E_TYPE",
             what + " is only available in an async function; declare `async fn " + fn.name + "`");
    }
    note_task_effect();
}

Type Checker::check_await(const Expr& e, const Scope& scope) {
    if (e.args.size() != 1) fail(e.pos, "E_TYPE", "malformed `.await` expression");
    require_task_context(e.pos, "`.await`");
    const Expr& operand = e.args[0];
    const Type t = check_operand(operand, scope);
    if (t.kind == Kind::Struct && t.structure->owned_future()) {
        ExprInfo awaited;
        awaited.closure = t.structure->owned_future();
        awaited.callee = &awaited.closure->body;
        awaited.type = analysis_.signatures.at(awaited.callee).result;
        note_call(*awaited.callee, e.pos, "awaited async move block");
        return record(e, std::move(awaited));
    }
    if (t.kind != Kind::Never) {
        const ExprInfo& inner = analysis_.exprs.at(&operand);
        const bool awaitable =
            ((operand.kind == Expr::Kind::Call || operand.kind == Expr::Kind::Method) &&
             inner.callee != nullptr && inner.callee->is_async) ||
            (operand.kind == Expr::Kind::Call &&
             (inner.builtin == Builtin::SleepUntil || inner.builtin == Builtin::TaskSupervise)) ||
            (operand.kind == Expr::Kind::Method &&
             (inner.method == Method::ChannelSend || inner.method == Method::ChannelRecv ||
              inner.method == Method::NextJob)) ||
            operand.kind == Expr::Kind::Scope || operand.kind == Expr::Kind::Timeout;
        if (!awaitable && operand.kind == Expr::Kind::Call && inner.builtin == Builtin::ClockNow) {
            fail(e.pos, "E_TYPE",
                 "`time::now()` reads the clock immediately and returns i32; remove the `.await`");
        }
        if (!awaitable) {
            fail(e.pos, "E_TYPE",
                 "`.await` applies only to an owned future, a call of an async function or method, a channel `.send(value)` or "
                 "`.recv()`, a scope's `.join_next()`, `time::sleep_until(deadline)`, `task::scope(...)` or "
                 "`task::timeout_at(...)`");
        }
    }
    return record(e, t);
}

Type Checker::check_scope(const Expr& e, const Scope& scope) {
    if (immediate_ != &e) {
        fail(e.pos, "E_TYPE",
             "`task::scope(...)` must be awaited directly: write `task::scope(async |" + e.text +
                 "| { ... }).await`");
    }
    require_task_context(e.pos, "`task::scope`");
    if (e.args.size() != 1 || e.args[0].kind != Expr::Kind::Block) {
        fail(e.pos, "E_TYPE", "malformed `task::scope` expression");
    }
    check_scope_body(e, e.args[0], scope, "task::scope");
    return record(e, void_type());
}

void Checker::check_scope_body(const Expr& e, const Expr& block, const Scope& scope, const char* what) {
    const LoopTarget boundary(loop_break_, nullptr);
    Scope binder{&scope, {}};
    binder.locals.emplace(e.text, simple_type(Kind::TaskScope));
    ++scope_depth_;
    const Type body = check_expr(block, binder);
    --scope_depth_;
    if (body.kind != Kind::Void && body.kind != Kind::Never) {
        const Position at = !block.body.empty() && block.body.back().kind == Statement::Kind::Tail
                                ? single_value(block.body.back()).pos
                                : block.pos;
        fail(at, "E_TYPE",
             std::string("a `") + what + "` body returns void but this produces " + type_text(body) +
                 "; end the final expression with `;`");
    }
}

Type Checker::check_timeout(const Expr& e, const Scope& scope) {
    if (immediate_ != &e) {
        fail(e.pos, "E_TYPE",
             "`task::timeout_at(...)` must be awaited directly: write `task::timeout_at(deadline, "
             "async |" + e.text + "| { ... }).await`, which yields a bool");
    }
    require_task_context(e.pos, "`task::timeout_at`");
    if (e.args.size() != 2 || e.args[1].kind != Expr::Kind::Block) {
        fail(e.pos, "E_TYPE", "malformed `task::timeout_at` expression");
    }
    const Expr& deadline = e.args[0];
    const Type i32 = simple_type(Kind::Int32);
    const Type when = check_expected(deadline, scope, i32);
    require_assignable(i32, when, deadline.pos, "deadline of `task::timeout_at`");
    check_scope_body(e, e.args[1], scope, "task::timeout_at");
    return record(e, when.kind == Kind::Never ? when : simple_type(Kind::Bool));
}

Type Checker::check_sync_method(const Expr& e, const Scope& scope, const Type& receiver,
                                    const Type& target_type, bool shared_owner) {
    const std::string& name = e.text;
    const auto sk = target_type.structure->sync_kind();
    const Type& payload = *target_type.structure->sync_payload();
    ExprInfo info;
    info.arc_receiver = shared_owner;
    const auto reject_pure_lock = [&](const char* what) {
        if (in_phi_map_) fail(e.pos, "E_PHI", std::string("Phi.map closure must be pure and cannot ") + what + " [CL-72]");
        if (in_contract_) fail(e.pos, "E_TYPE", std::string("a contract or assert predicate cannot ") + what);
        if (current_function_) cell_writes_.insert(current_function_);
    };
    if (sk == SyncKind::Mutex || sk == SyncKind::RwLock) {
        const bool is_mtx = sk == SyncKind::Mutex;
        if (name == "is_poisoned" || name == "clear_poison" || name == "into_inner") {
            require_arity(e, "." + name, 0, e.args.size() - 1);
            if (name == "is_poisoned") {
                info.method = is_mtx ? Method::MutexIsPoisoned : Method::RwLockIsPoisoned;
                info.type = simple_type(Kind::Bool);
                return record(e, std::move(info));
            }
            if (name == "clear_poison") {
                reject_pure_lock(is_mtx ? "modify a Mutex" : "modify an RwLock");
                info.method = is_mtx ? Method::MutexClearPoison : Method::RwLockClearPoison;
                info.type = void_type();
                return record(e, std::move(info));
            }
            if (shared_owner || receiver.is_borrowed_value())
                fail(e.pos, "E_BORROW", "cannot move out of a shared lock handle with .into_inner()");
            info.method = is_mtx ? Method::MutexIntoInner : Method::RwLockIntoInner;
            info.type = struct_type(*explicit_result(payload, lock_error_type(), e.pos));
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        if (is_mtx && (name == "lock" || name == "try_lock")) {
            require_arity(e, "." + name, 0, e.args.size() - 1);
            reject_pure_lock("lock a Mutex");
            info.method = name == "lock" ? Method::MutexLock : Method::MutexTryLock;
            info.type = struct_type(*explicit_result(struct_type(mutex_guard_type(payload, e.pos)),
                                                     lock_error_type(), e.pos));
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        if (!is_mtx && (name == "read" || name == "try_read" || name == "write" || name == "try_write")) {
            require_arity(e, "." + name, 0, e.args.size() - 1);
            reject_pure_lock("lock an RwLock");
            const bool write = name == "write" || name == "try_write";
            info.method = name == "read" ? Method::RwLockRead :
                          name == "try_read" ? Method::RwLockTryRead :
                          name == "write" ? Method::RwLockWrite : Method::RwLockTryWrite;
            const StructInfo& guard = write ? rwlock_write_guard_type(payload, e.pos)
                                            : rwlock_read_guard_type(payload, e.pos);
            info.type = struct_type(*explicit_result(struct_type(guard), lock_error_type(), e.pos));
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        fail(e.pos, "E_NAME", type_text(target_type) + " has no method `." + name + "()`");
    }
    if (shared_owner) fail(e.pos, "E_BORROW", "Arc cannot wrap a lock guard");
    if (name == "get") {
        require_arity(e, ".get", 0, e.args.size() - 1);
        if (is_owned(payload)) {
            fail(e.pos, "E_MOVE",
                 sk == SyncKind::RwLockReadGuard
                     ? "cannot copy move-only " + type_text(payload) + " out of RwLockReadGuard"
                     : "cannot copy move-only " + type_text(payload) + " from a lock guard; use .replace(...)");
        }
        info.method = Method::GuardGet;
        info.type = payload;
        return record(e, std::move(info));
    }
    if (name == "set" || name == "replace") {
        if (sk == SyncKind::RwLockReadGuard)
            fail(e.pos, "E_BORROW", "cannot mutate through an RwLockReadGuard");
        require_arity(e, "." + name, 1, e.args.size() - 1);
        reject_pure_lock("modify a lock guard");
        const Type t = check_expected(e.args[1], scope, payload);
        require_storable_text(t, e.args[1].pos);
        require_signature_type(payload, t, e.args[1].pos, "value stored in lock guard");
        note_drops(payload, e.pos);
        info.method = name == "replace" ? Method::GuardReplace : Method::GuardSet;
        info.type = name == "replace" ? payload : void_type();
        return record(e, std::move(info));
    }
    fail(e.pos, "E_NAME", type_text(target_type) + " has no method `." + name + "()`");
}

Type Checker::check_channel_method(const Expr& e, const Scope& scope) {
    const std::string& name = e.text;
    const Type recv_type = analysis_.exprs.at(&e.args.front()).type;
    const Type element = channel_element(recv_type);
    if (immediate_ != &e) {
        fail(e.pos, "E_TYPE",
             "channel `." + name + "(...)` must be awaited directly, e.g. `channel." + name +
                 (name == "send" ? "(value)" : "()") + ".await`");
    }
    ExprInfo info;
    if (name == "send") {
        require_arity(e, ".send", 1, e.args.size() - 1);
        const Type t = check_expected(e.args[1], scope, element);
        require_storable_text(t, e.args[1].pos);
        require_signature_type(element, t, e.args[1].pos, "value sent on " + type_text(recv_type));
        note_drops(element, e.pos);
        info.method = Method::ChannelSend;
        info.type = void_type();
    } else {
        require_arity(e, ".recv", 0, e.args.size() - 1);
        note_drops(element, e.pos);
        info.method = Method::ChannelRecv;
        info.type = element;
    }
    note_task_effect();
    return record(e, std::move(info));
}

Type Checker::check_scope_method(const Expr& e, const Scope& scope, const Type& binder) {
    const std::string& scope_name = e.args[0].text;
    record(e.args[0], binder);
    if (e.text == "join_next") {
        require_task_context(e.pos, "`.join_next()`");
        require_arity(e, ".join_next", 0, e.args.size() - 1);
        if (immediate_ != &e)
            fail(e.pos, "E_TYPE", "collect a CPU job with `" + scope_name + ".join_next().await`");
        ExprInfo info;
        info.method = Method::NextJob;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    const bool job = e.text == "spawn_parallel";
    if (e.text != "spawn" && !job) {
        fail(e.pos, "E_TYPE",
             "task scope `" + scope_name + "` has no method `." + e.text +
                 "()`; use `.spawn(...)`, `.spawn_parallel(...)` or `.join_next().await`");
    }
    require_task_context(e.pos, "`." + e.text + "(...)`");
    require_positional(e, "." + e.text);
    if (job && e.args.size() > 3)
        fail(e.pos, "E_TYPE", "`.spawn_parallel` accepts a CPU job and one optional task::Priority");
    if (!job || e.args.size() != 3) require_arity(e, "." + e.text, 1, e.args.size() - 1);
    const Expr& task = e.args[1];
    if (task.kind != Expr::Kind::Call) {
        if (!job && task.kind == Expr::Kind::Method && !task.args.empty()) {
            struct ResetImmediate {
                const Expr*& slot;
                const Expr* saved;
                explicit ResetImmediate(const Expr*& s) : slot(s), saved(s) { slot = nullptr; }
                ~ResetImmediate() { slot = saved; }
            } reset_immediate{immediate_};
            try { check_expr(task, scope); }
            catch (const Diagnostic& d) {
                if (d.code == "E_BORROW") throw;
            }
        }
        if (job) fail(task.pos, "E_TYPE", "a CPU job needs a direct call of a synchronous function returning i32");
        fail(task.pos, "E_TYPE",
             "`.spawn` needs a direct call of an async function returning void, e.g. `" + scope_name +
                 ".spawn(worker(channel))`");
    }
    check_operand(task, scope);
    const ExprInfo& inner = analysis_.exprs.at(&task);
    if (inner.closure) fail(task.pos, "E_TYPE", inner.closure->body.local
                           ? "a local closure cannot be submitted as a task"
                           : "a local move closure cannot be submitted as a task");
    if (job) {
        if (!inner.callee || inner.callee->is_async || inner.type.kind != Kind::Int32 || inner.type.quantity)
            fail(task.pos, "E_TYPE", "a CPU job needs a synchronous Salus function returning i32");
        restricted_calls_.push_back({task.pos, inner.callee, "CPU job submission"});
    } else if (inner.callee == nullptr || !inner.callee->is_async) {
        fail(task.pos, "E_TYPE",
             "`.spawn` needs a call of an async function; `" + compact(task.text) + "` is not async");
    }
    const Signature& sig = analysis_.signatures.at(inner.callee);
    if (!job && sig.result.kind != Kind::Void) {
        fail(task.pos, "E_TYPE",
             "a spawned task must return void, but `" + inner.callee->name + "` returns " +
                 type_text(sig.result) + "; await it directly instead");
    }
    // 명시했거나 기본값으로 채운 슬롯에 같은 태스크 전달 규칙을 적용한다.
    const auto check_argument = [&](std::size_t param, Position at) {
        const Type& param_type = sig.params[param];
        const Kind leaf = leaf_type(param_type).kind;
        if (param_type.is_borrowed_value()) {
            if (job && !is_sync_type(param_type))
                fail(at, "E_TYPE",
                     "a CPU job cannot share non-Sync type `" + type_text(param_type) + "` across threads");
            fail(at, "E_BORROW", "a child task cannot capture a shared structure reference");
        }
        if (job && param_type.is_cell_ref())
            fail(at, "E_TYPE", "a CPU job cannot capture a shared Cell reference");
        if (job && inner.callee->params[param].type.name.find('&') != std::string::npos)
            fail(at, "E_TYPE", "a CPU job requires a value parameter; use str instead of &str");
        if (job && (leaf == Kind::Channel || leaf == Kind::Atomic))
            fail(at, "E_TYPE", "a CPU job cannot capture a shared " + type_text(param_type));
        if (job && !is_send_type(param_type))
            fail(at, "E_TYPE",
                 "cannot send non-Send type `" + type_text(param_type) + "` to a CPU job across threads");
        if (is_owned(param_type) && !is_arc(param_type)) {
            fail(at, "E_MOVE",
                 "cannot pass move-only " + type_text(param_type) +
                     (job ? " to a CPU job in the reference executor" :
                            " to a spawned task; spawned tasks receive copies only"));
        }
        if (!job && !is_send_type(param_type)) {
            const std::string ty = param_type.is_str_ref() ? "&str" : type_text(param_type);
            fail(at, "E_TYPE",
                 "cannot send non-Send type `" + ty + "` to a spawned task");
        }
    };
    for (std::size_t i = 0; i < task.args.size(); ++i) check_argument(inner.argument_slot(i), task.args[i].pos);
    for (const auto& argument : inner.default_arguments) check_argument(argument.first, task.pos);
    ExprInfo info;
    if (job && e.args.size() == 3) {
        const auto priority = simple_type(Kind::JobPriority);
        const Expr& arg = e.args[2];
        require_assignable(priority, check_expected(arg, scope, priority), arg.pos, "CPU job priority");
    }
    info.method = job ? Method::SpawnJob : Method::Spawn;
    info.type = void_type();
    return record(e, std::move(info));
}

struct Checker::SendSyncMemo {
    struct Key {
        const StructInfo* structure = nullptr;
        bool want_sync = false;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const noexcept {
            return std::hash<const StructInfo*>{}(k.structure) ^
                   (static_cast<std::size_t>(k.want_sync) * 0x9e3779b97f4a7c15ULL);
        }
    };
    // Send/Sync checking is purely conjunctive over reachable nodes, so any
    // (struct, want_sync) node already entered in this query does not need re-checking.
    std::unordered_set<Key, KeyHash> visited;
};

bool Checker::eval_send_sync(const Type& t, bool want_sync, SendSyncMemo& memo) {
    if (want_sync) {
        if (t.kind == Kind::Cell || t.kind == Kind::TaskScope ||
            t.kind == Kind::Closure || t.kind == Kind::RawPtr || t.kind == Kind::Slice ||
            is_live_handle(t.kind) || is_sync_guard(t)) {
            return false;
        }
        if (t.kind == Kind::Channel) {
            return eval_send_sync(channel_element(t), false, memo);
        }
        if (t.element) {
            return eval_send_sync(*t.element, true, memo);
        }
    } else {
        if (t.is_borrowed()) return false;
        if (t.kind == Kind::TaskScope || t.kind == Kind::Closure ||
            t.kind == Kind::RawPtr || is_sync_guard(t)) {
            return false;
        }
        if (t.kind == Kind::Cell) {
            return eval_send_sync(cell_element(t), false, memo);
        }
        if (t.kind == Kind::Channel) {
            return eval_send_sync(channel_element(t), false, memo);
        }
        if (t.element) {
            return eval_send_sync(*t.element, false, memo);
        }
    }
    if (t.kind == Kind::Struct && t.structure) {
        const SendSyncMemo::Key key{t.structure, want_sync};
        if (!memo.visited.insert(key).second) {
            return true;
        }

        if (t.structure->sync_kind() == SyncKind::Mutex) {
            return eval_send_sync(*t.structure->sync_payload(), false, memo);
        }
        if (t.structure->sync_kind() == SyncKind::RwLock) {
            return eval_send_sync(*t.structure->sync_payload(), false, memo) &&
                   (!want_sync || eval_send_sync(*t.structure->sync_payload(), true, memo));
        }
        if (t.structure->is_arc()) {
            if (!t.structure->fields.empty()) {
                const Type& payload = t.structure->fields.front();
                return eval_send_sync(payload, false, memo) &&
                       eval_send_sync(payload, true, memo);
            }
            return true;
        }
        if (const Type* vec_elem = t.structure->vector_element()) {
            return eval_send_sync(*vec_elem, want_sync, memo);
        }
        for (const auto& field : t.structure->fields) {
            if (!eval_send_sync(field, want_sync, memo)) return false;
        }
        for (const auto& variant : t.structure->variants) {
            for (const auto& field : variant.fields) {
                if (!eval_send_sync(field, want_sync, memo)) return false;
            }
        }
        return true;
    }
    return true;
}

bool Checker::is_sync_type(const Type& t) {
    SendSyncMemo memo;
    return eval_send_sync(t, true, memo);
}

bool Checker::is_send_type(const Type& t) {
    SendSyncMemo memo;
    return eval_send_sync(t, false, memo);
}

Type Checker::check_integer_unit_convert(const Expr& e, const Scope& scope, const Type& receiver) {
    const bool round = e.text == "round_convert";
    const std::string path = "." + e.text;
    require_arity(e, path, round ? 1 : 0, e.args.size() - 1);
    if (!e.method_type_argument) {
        fail(e.pos, "E_TYPE",
             "generic method `" + path + "` requires an explicit target unit type argument, e.g. `." +
                 e.text + "::<i32[s]>" + (round ? "(RoundingMode::HalfEven)`" : "()`"));
    }
    if (!e.extra_method_type_arguments.empty()) {
        fail(e.extra_method_type_arguments.front().pos, "E_TYPE",
             "method `" + path + "` takes a single target type argument");
    }
    if (!receiver.quantity) {
        fail(e.args.front().pos, "E_UNIT",
             "method `" + path + "` requires an integer quantity with a unit (i32[unit] or i64[unit])");
    }
    const Type target = resolve_type(*e.method_type_argument);
    const std::string_view expected_shape = receiver.kind == Kind::Int64 ? "i64[unit]" : "i32[unit]";
    if (target.kind == Kind::Int32 || target.kind == Kind::Int64) {
        if (!target.quantity) {
            fail(e.method_type_argument->pos, "E_UNIT",
                 "target of `" + path + "` must have a unit (" + std::string(expected_shape) + ")");
        }
        if (target.kind != receiver.kind) {
            fail(e.method_type_argument->pos, "E_TYPE",
                 "cannot use `" + path + "` between " + type_text(receiver) + " and " + type_text(target) +
                     "; receiver and target integer widths must match");
        }
    } else {
        fail(e.method_type_argument->pos, "E_TYPE",
             "target of `" + path + "` must be " + std::string(expected_shape) + ", got " + type_text(target));
    }
    if (round) {
        const Expr& mode_expr = e.args[1];
        const Type mode_type = check_expected(mode_expr, scope, simple_type(Kind::RoundingMode));
        require_signature_type(simple_type(Kind::RoundingMode), mode_type, mode_expr.pos,
                               "rounding mode argument of `.round_convert()`");
    }
    const IntegerUnitRatio ratio = receiver.kind == Kind::Int64
        ? i64_unit_ratio(receiver.unit, target.unit, e.pos)
        : i32_unit_ratio(receiver.unit, target.unit, e.pos);
    ExprInfo info;
    info.type = struct_type(option_type(target, e.pos));
    info.method = round ? Method::RoundConvert : Method::CheckedConvert;
    info.unit_ratio_num = ratio.num;
    info.unit_ratio_den = ratio.den;
    info.unit_ratio_overflow = ratio.overflow;
    return record(e, std::move(info));
}

} // namespace salus::engine_detail
