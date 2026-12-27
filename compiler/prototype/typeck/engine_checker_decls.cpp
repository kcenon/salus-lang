#include "engine_checker.hpp"

namespace salus::engine_detail {

void Checker::check_module(ModuleCheck mode, Callers* callers,
                      std::vector<Diagnostic>* diagnostics, std::size_t limit, Effects* effects) {
    doc_omissions_ = mode == ModuleCheck::DocLibrary;
    if (!doc_omissions_) {
        for (const Function& fn : program_.functions)
            if (fn.omitted_body)
                fail(*fn.omitted_body, "E_SYNTAX", "an omitted function body is only allowed during documentation checks");
        for (const Structure& structure : program_.structures)
            if (structure.omitted_body)
                fail(*structure.omitted_body, "E_SYNTAX", "an omitted struct body is only allowed during documentation checks");
    }
    if (mode != ModuleCheck::Editor && (program_.modules.empty() || program_.standard_geometry_only)) {
        for (const auto& imported : program_.imports) {
            if (imported.name == standard_geometry_module && program_.standard_geometry) continue;
            if (!imported.reexports.empty())
                fail(imported.pos, "E_MODULE_UNSUPPORTED", "this command does not load local module re-exports");
            if (imported.selective())
                fail(imported.pos, "E_MODULE_UNSUPPORTED", "this command does not resolve selected imports");
        }
    }
    collect_declarations();
    const auto independent = [&](auto inspect) {
        prefix_diagnostics_.clear();
        // 뒤의 오류 하나를 보고할 자리를 남긴다. 분석·실행 경로에서는 즉시 중단한다.
        local_body_recovery_limit_ = diagnostics && diagnostics->size() < limit ? limit - diagnostics->size() - 1 : 0;
        sort_body_diagnostics_ = false;
        diagnostic_origin_ = nullptr;
        try { inspect(); }
        catch (const Diagnostic& diagnostic) {
            if (diagnostics) {
                prefix_diagnostics_.push_back(diagnostic);
            } else if (mode != ModuleCheck::Editor) {
                if (!prefix_diagnostics_.empty()) throw prefix_diagnostics_.front();
                throw;
            }
        }
        if (!diagnostics) return;
        if (sort_body_diagnostics_) {
            // 지역 본문, 바인딩 사용 검사, 이동 검사는 서로 다른 시점에 진단한다.
            const auto location = [](const Diagnostic& diagnostic) {
                const auto& p = diagnostic.pos;
                return std::tuple{p.file, p.line, p.column};
            };
            std::ranges::stable_sort(prefix_diagnostics_, {}, location);
        }
        for (auto& diagnostic : prefix_diagnostics_) {
            if (diagnostics->size() == limit) break;
            diagnostics->push_back(std::move(diagnostic));
        }
    };
    const auto full = [&] { return diagnostics && diagnostics->size() >= limit; };
    if (mode == ModuleCheck::Program ||
        ((mode == ModuleCheck::Library || mode == ModuleCheck::DocLibrary) && analysis_.functions.contains("main")))
        independent([&] { check_main(); });
    std::unordered_set<const Function*> failed_bodies;
    for (const Function& fn : program_.functions) {
        if (full()) return;
        if (fn.type_parameter) continue;
        independent([&] {
            try {
                if (!analysis_.inferred_results.contains(&fn)) check_function_body(fn);
                else if (!inference_.contains(&fn)) infer_result(fn, fn.result.pos);
                if (!prefix_diagnostics_.empty()) failed_bodies.insert(&fn);
            } catch (const Diagnostic&) {
                failed_bodies.insert(&fn);
                throw;
            }
        });
    }
    for (const Structure& structure : program_.structures) {
        if (full()) return;
        if (structure.destructor && !structure.type_parameter) independent([&] { check_body(*structure.destructor); });
    }
    // 모든 본문을 검사한 뒤에야 어떤 제네릭 메서드가 한 번도 특수화되지 않았는지 안다.
    if (mode != ModuleCheck::Editor) {
        for (std::size_t fn_idx = 0; fn_idx < program_.functions.size(); ++fn_idx) {
            if (full()) return;
            const Function& fn = program_.functions[fn_idx];
            if (has_bounded_generic_for_probe(fn)) {
                independent([&] { check_bounded_generic_definition(fn_idx); });
            } else if (unspecialized_generic_method(fn)) {
                independent([&] { check_generic_definition(fn); });
            }
        }
    } else {
        std::vector<const StructInfo*> candidates;
        auto push_candidate = [&](const StructInfo* st) {
            if (!st || !st->decl || st->state != StructInfo::State::Ready || st->decl->variants ||
                st->decl->type_alias || st->decl->range_type || st->decl->marker || !st->is_nominal()) {
                return;
            }
            candidates.push_back(st);
        };
        for (const auto& entry : analysis_.structures) {
            if (!entry.second.decl || entry.second.decl->type_parameter) continue;
            push_candidate(&entry.second);
        }
        for (const auto& outer : analysis_.structure_instances) {
            for (const auto& entry : outer.second) {
                push_candidate(&entry.second);
            }
        }
        for (const StructInfo* st : candidates) {
            prefix_diagnostics_.clear();
            local_body_recovery_limit_ = 0;
            sort_body_diagnostics_ = false;
            diagnostic_origin_ = nullptr;
            try {
                Type t;
                t.kind = Kind::Struct;
                t.structure = st;
                const Function* clone_fn = receiver_method(t, "clone");
                if (!clone_fn || !clone_fn->borrowed_receiver() || clone_fn->mutable_receiver() ||
                    clone_fn->params.size() != 1 || clone_fn->is_async) {
                    continue;
                }
                const bool is_concept_impl = analysis_.concept_impl_methods.contains(clone_fn);
                const bool foreign_decl_private =
                    st->decl->pos.file != 0 && (!st->decl->exported || (!clone_fn->exported && !is_concept_impl));
                const bool foreign_method_private =
                    st->decl->pos.file == 0 && clone_fn->pos.file != 0 && !clone_fn->exported && !is_concept_impl;
                if (foreign_decl_private || foreign_method_private) continue;
                const Function* chosen = clone_fn;
                if (clone_fn->type_parameter) {
                    if (!clone_fn->uses_receiver_type_parameter) continue;
                    std::vector<Type> type_args;
                    if (const auto impl_it = analysis_.impl_method_decl.find(clone_fn);
                        impl_it != analysis_.impl_method_decl.end()) {
                        if (!match_impl_type_args(*impl_it->second, *st, type_args)) continue;
                    } else {
                        type_args = st->all_type_arguments();
                    }
                    if (type_args.empty()) continue;
                    chosen = &specialize_method(*clone_fn, std::move(type_args), clone_fn->pos);
                } else if (!analysis_.signatures.contains(chosen) || failed_bodies.contains(chosen)) {
                    continue;
                }
                const auto sig_it = analysis_.signatures.find(chosen);
                if (sig_it == analysis_.signatures.end() || !same_type(sig_it->second.result, t)) continue;
                analysis_.editor_clone_methods[st] = chosen;
            } catch (const Diagnostic&) {
            }
        }
    }
    if (!analysis_.live_io && !live_io_effects_.empty()) {
        const auto reached = reaching_callers(callers_, live_io_effects_);
        analysis_.live_io = std::ranges::any_of(reached, [](const Function* fn) { return !fn->parameter_default; });
    }
    // 함수 간 효과를 분석하려면 검사된 본문 전체 집합이 필요하다.
    const bool check_module_effects = mode != ModuleCheck::Editor && (!diagnostics || diagnostics->empty());
    if (check_module_effects || effects || mode == ModuleCheck::Editor) {
        auto checked = module_effects();
        for (const auto* category :
             {&checked.live_io, &checked.output, &checked.input, &checked.cell_writes, &checked.tasks, &checked.ffi,
              &checked.phi_reveals, &checked.assertions, &checked.debug_hooks, &checked.unsafe_blocks}) {
            for (const Function* fn : *category) {
                if (!fn->parameter_default) analysis_.phi_impure_functions.insert(fn);
            }
        }
        if (check_module_effects) {
            check_effects(&checked);
            for (const auto* category : {&checked.output, &checked.input, &checked.tasks, &checked.live_io, &checked.cell_writes, &checked.ffi})
                for (const Function* fn : *category)
                    if ((!fn->local || fn->name.starts_with('~')) && !fn->parameter_default)
                        analysis_.effectful_functions.emplace(fn->pos.file, fn->name);
        }
        if (effects) {
            *effects = std::move(checked);
            effects->predicate_targets = restricted_targets();
            add_callees(effects->callees);
        }
    }
    if (callers) *callers = callers_;
}

Type Checker::check_cell(const Statement& st, Bindings<BindingType>& scope, const Function& console,
                    const Effects* loaded_effects) {
    struct CheckingCellScope {
        bool& flag;
        bool previous;
        explicit CheckingCellScope(bool& f) : flag(f), previous(std::exchange(f, true)) {}
        ~CheckingCellScope() { flag = previous; }
    } cell_scope(checking_cell_);
    local_declarations_.clear();
    binding_uses_.clear();
    checked_vars_.clear();
    current_function_ = &console;
    in_cell_ = true;
    in_contract_ = false;
    immediate_ = nullptr;
    discarded_call_ = nullptr;
    scope_depth_ = 0;
    restricted_calls_.clear();
    supervised_children_.clear();
    if (st.kind == Statement::Kind::Return) fail(st.pos, "E_TYPE", "return requires a function");
    InferScope infer_scope(*this);
    const Type result = st.kind == Statement::Kind::Let ? check_let(st, scope) :
                        st.kind == Statement::Kind::LetElse ? check_pattern_let(st, scope) :
                        st.kind == Statement::Kind::Expression ? check_effect_statement(single_value(st), scope) :
                        check_expr(single_value(st), scope);
    finalize_inference(&scope);
    check_effects(loaded_effects);
    return st.kind == Statement::Kind::Let ? resolve_type_vars(scope.locals.at(st.name)) : resolve_type_vars(result);
}

namespace {

bool contains_sync_guard(const Type& t, std::unordered_set<const StructInfo*>& seen) {
    if (is_sync_guard(t)) return true;
    if (t.element) return contains_sync_guard(*t.element, seen);
    if (t.kind == Kind::Struct && t.structure) {
        if (!seen.insert(t.structure).second) return false;
        if (const Type* vec_elem = t.structure->vector_element(); vec_elem && contains_sync_guard(*vec_elem, seen)) return true;
        for (const Type& f : t.structure->fields)
            if (contains_sync_guard(f, seen)) return true;
        for (const VariantInfo& v : t.structure->variants)
            for (const Type& f : v.fields)
                if (contains_sync_guard(f, seen)) return true;
    }
    return false;
}

} // namespace

MoveQueries Checker::move_queries() const {
    MoveQueries queries{
        [this](const Expr& expr) { return move_facts(expr); },
        [this](const Pattern& pattern) { return analysis_.pattern_variant(pattern) != nullptr; },
        [this](const Expr& update) {
            const auto& base = analysis_.exprs.at(&update.args.back()).type.referent();
            std::vector<MoveQueries::UpdateField> fields;
            if (base.kind == Kind::Struct) {
                for (const auto index : analysis_.exprs.at(&update).inherited_fields)
                    fields.push_back({base.structure->decl->fields.at(index).name,
                                      is_owned(base.structure->fields.at(index))});
            }
            return fields;
        },
    };
    queries.pattern_binding_holds_sync_guard = [this](const Pattern& root, std::string_view name) {
        const auto pit = analysis_.patterns.find(&root);
        if (pit == analysis_.patterns.end()) return false;
        for (const PatternBinding& b : pit->second.bindings) {
            if (b.name == name) {
                std::unordered_set<const StructInfo*> seen;
                return contains_sync_guard(b.type, seen);
            }
        }
        return false;
    };
    queries.param_holds_sync_guard = [this](const Function& fn, std::size_t index) {
        const auto sit = analysis_.signatures.find(&fn);
        if (sit == analysis_.signatures.end() || index >= sit->second.params.size()) return false;
        std::unordered_set<const StructInfo*> seen;
        return contains_sync_guard(sit->second.params[index], seen);
    };
    queries.checked_binding = [this](const Statement& st) {
        const auto found = checked_vars_.find(&st);
        return found == checked_vars_.end() ? MoveQueries::CheckedValue::None : found->second;
    };
    return queries;
}

MoveFacts Checker::move_facts(const Expr& expr) const {
    if (expr.kind == Expr::Kind::Number) {
        const auto it = analysis_.exprs.find(&expr);
        return {false, false, false, it != analysis_.exprs.end() && it->second.pattern_exhaustive};
    }
    const auto& info = analysis_.exprs.at(&expr);
    const auto& t = info.type;
    std::optional<std::int64_t> iterations;
    if (t.kind == Kind::Array) iterations = t.length;
    if (t.kind == Kind::Range && expr.kind == Expr::Kind::Range &&
        !expr.range_open_start && !expr.range_open_end && expr.args.size() == 2) {
        const auto first = analysis_.exprs.at(&expr.args[0]).i32_literal;
        const auto end = analysis_.exprs.at(&expr.args[1]).i32_literal;
        if (first && end) iterations = I32Range::bounded(*first, *end, is_inclusive_range(expr.text)).count();
    }
    const bool writes_vector = info.method == Method::VecPush || info.method == Method::VecRemove ||
                               info.method == Method::VecSwapRemove ||
                               info.method == Method::VecRetain || info.method == Method::VecPop ||
                               info.method == Method::VecClear;
    const bool mutates_cell = (info.method == Method::CellSet || info.method == Method::CellReplace) &&
        !expr.args.empty() && analysis_.exprs.at(&expr.args.front()).type.kind == Kind::Cell;
    const bool mutates_guard_place = (info.method == Method::GuardSet || info.method == Method::GuardReplace) &&
        !expr.args.empty() &&
        (expr.args.front().kind == Expr::Kind::Name || expr.args.front().kind == Expr::Kind::Field ||
         expr.args.front().kind == Expr::Kind::Index);
    const bool acquires_lock_guard = !info.arc_receiver &&
        (info.method == Method::MutexLock || info.method == Method::MutexTryLock ||
         info.method == Method::RwLockRead || info.method == Method::RwLockTryRead ||
         info.method == Method::RwLockWrite || info.method == Method::RwLockTryWrite);
    std::unordered_set<const StructInfo*> guard_seen;
    const bool returns_sync_guard = contains_sync_guard(t, guard_seen);
    std::unordered_set<const StructInfo*> err_seen;
    const bool err_variant_lock_free =
        is_checked_result(t) && !contains_sync_guard(result_error_type(*t.struct_info()), err_seen);
    const Type& raw_val = t.referent();
    const bool has_destructor = raw_val.kind == Kind::Struct && raw_val.structure &&
                                raw_val.structure->decl->destructor.has_value();
    const Expr* inner_box_operand =
        (expr.kind == Expr::Kind::Unary && expr.text == "*" && !expr.args.empty()) ? &expr.args.front() : nullptr;
    const auto inner_box_it = inner_box_operand ? analysis_.exprs.find(inner_box_operand) : analysis_.exprs.end();
    const bool box_deref_move = inner_box_it != analysis_.exprs.end() &&
                                !inner_box_it->second.type.is_borrowed_value() &&
                                is_box(inner_box_it->second.type) && !is_copy_type(t);
    MoveFacts facts;
    facts.owned = is_owned(t);
    facts.has_destructor = has_destructor;
    facts.diverges = t.kind == Kind::Never;
    facts.pattern_exhaustive = info.pattern_exhaustive;
    facts.borrowed_args = &info.borrowed_args;
    facts.captures = (expr.kind == Expr::Kind::MoveClosure || expr.kind == Expr::Kind::AsyncMove)
        ? &info.closure->captures : nullptr;
    facts.assertion = info.builtin == Builtin::Assert;
    facts.shared_cell_reference = t.is_cell_ref();
    facts.holds_receiver = writes_vector || mutates_cell || mutates_guard_place;
    facts.iterations = iterations;
    facts.user_method = expr.kind == Expr::Kind::Method && info.callee != nullptr;
    facts.text_loans = &t.text_loans;
    facts.reads_text = info.builtin == Builtin::StringFrom || info.builtin == Builtin::TextField ||
                       info.builtin == Builtin::TextFieldCount || info.builtin == Builtin::TextByteLen ||
                       info.builtin == Builtin::TextContainsOnly ||
                       info.builtin == Builtin::TextTrim || info.builtin == Builtin::TextContains ||
                       info.builtin == Builtin::TextStartsWith || info.builtin == Builtin::TextEndsWith ||
                       info.builtin == Builtin::TextReplace ||
                       info.builtin == Builtin::TextSlice ||
                       info.builtin == Builtin::TextParseI32Ok || info.builtin == Builtin::TextParseI32 ||
                       info.builtin == Builtin::TextParseI64Ok || info.builtin == Builtin::TextParseI64 ||
                       info.builtin == Builtin::BoundedRangeFromStr ||
                       info.builtin == Builtin::PatientIdNew ||
                       info.builtin == Builtin::Println ||
                       info.builtin == Builtin::LogInfo || info.builtin == Builtin::TraceAudit;
    facts.borrow_kind = t.is_borrowed_value() ? t.borrow_kind() : BorrowKind::None;
    facts.borrowed_receiver = info.callee && info.callee->borrowed_receiver();
    facts.writes_owned_receiver = writes_vector;
    facts.exclusive_receiver = info.callee && info.callee->mutable_receiver();
    facts.awaited_async_call = info.callee && info.callee->is_async;
    facts.constructs_variant = info.variant != nullptr;
    facts.propagates_error = info.propagation_result != nullptr;
    facts.compares_option = expr.kind == Expr::Kind::Binary && is_comparison(expr.text) && [&] {
        const Type& lhs_type = analysis_.exprs.at(&expr.args.front()).type;
        return is_option(lhs_type) || is_checked_result(lhs_type) || is_unit_enum(lhs_type);
    }();
    facts.constant_value = info.constant != nullptr;
    facts.closure_call = expr.kind == Expr::Kind::Call && info.closure ? info.closure->access : CaptureAccess::Read;
    facts.consumes_receiver =
        info.method == Method::OptionMap || info.method == Method::OptionUnwrapOr ||
        info.method == Method::OptionAndThen || info.method == Method::ResultMap ||
        (info.method == Method::ResultMapOr &&
         is_owned(result_success_type(*analysis_.exprs.at(&expr.args.front()).type.struct_info()))) ||
        info.method == Method::ResultUnwrapOr || info.method == Method::ResultAndThen ||
        info.method == Method::ResultMapErr ||
        info.method == Method::PhiReveal || info.method == Method::PhiMap ||
        info.method == Method::CellIntoInner || info.method == Method::MutexIntoInner ||
        info.method == Method::RwLockIntoInner;
    facts.forwards_mutable_borrow = info.forwards_mutable_borrow;
    facts.exclusive_structure_args = &info.exclusive_structure_args;
    facts.acquires_lock_guard = acquires_lock_guard;
    facts.returns_sync_guard = returns_sync_guard;
    facts.err_variant_lock_free = err_variant_lock_free;
    facts.is_slice = t.is_slice();
    facts.slice_from_raw_parts =
        info.builtin == Builtin::SliceFromRawParts || info.builtin == Builtin::SliceFromRawPartsMut;
    facts.is_box = is_box(t);
    facts.box_deref_move = box_deref_move;
    return facts;
}

std::string Checker::direct_import_hint(const std::string& qualifier, Position pos) const {
    const std::string suffix = "." + qualifier;
    std::string aliases;
    const auto mention = [&](std::string_view module, std::string_view binding) {
        if (binding == qualifier || (module != qualifier && !module.ends_with(suffix))) return;
        if (!aliases.empty()) aliases += ", ";
        aliases += "`";
        aliases += binding;
        aliases += "`";
    };
    if (program_.modules.empty() || program_.standard_geometry_only) {
        for (const Import& imported : program_.imports)
            if (imported.reexports.empty() && !imported.selective() && !is_library_import(imported.name)) mention(imported.name, imported.qualifier());
    }
    if (!program_.modules.empty()) {
        for (const auto& [binding, target] : program_.modules.at(pos.file).imports)
            mention(program_.modules.at(target).name, binding);
    }
    if (aliases.empty()) return "a direct import whose last name component is `" + qualifier + "`";
    return "a direct import with qualifier `" + qualifier + "`; this file uses " + aliases +
           " for imports with that last name component";
}

const StructInfo* Checker::foreign_type(const std::string& qualifier, const std::string& name, const std::string& path,
                                   Position pos) const {
    const auto module = imported_module(qualifier, path, pos);
    if (!module) return nullptr;
    const std::string& owner = program_.modules.at(*module).name;
    const auto it = analysis_.structures.find(member_key(*module, name, LinkedExport::Kind::Type));
    if (it == analysis_.structures.end())
        fail(pos, "E_NAME", "module `" + owner + "` has no struct or enum `" + name + "`");
    const Structure& decl = *it->second.decl;
    if (!decl.exported) {
        fail(pos, "E_MODULE_PRIVATE",
             "`" + name + "` is private to module `" + owner + "`; declare it `export " +
                 (decl.range_type ? "type " : decl.variants ? "enum " : "struct ") + name + "` to use it from another module");
    }
    return &it->second;
}

const Constant* Checker::named_constant(const Expr& e) const {
    const auto sep = e.text.find("::");
    std::string key;
    if (sep == std::string::npos) {
        const auto* selected = modules::selected_member(program_.modules, e.pos.file, e.text);
        key = selected && selected->kind == LinkedExport::Kind::Constant
            ? scoped_name(selected->owner, selected->member) : scoped_name(e.pos.file, e.text);
    } else {
        if (e.text.find("::", sep + 2) != std::string::npos) return nullptr;
        const auto target = imported_module(e.text.substr(0, sep), e.text, e.pos);
        if (!target) return nullptr;
        key = member_key(*target, e.text.substr(sep + 2), LinkedExport::Kind::Constant);
    }
    const auto found = constants_.find(key);
    if (found == constants_.end()) return nullptr;
    const Constant& constant = *found->second;
    if (!constant.exported && constant.pos.file != e.pos.file)
        fail(e.pos, "E_MODULE_PRIVATE", "`" + constant.name + "` is private to module `" +
             program_.modules.at(constant.pos.file).name + "`; declare it `export const` to use it from another module");
    if (constant.is_test_only && !in_test_context(e.pos.file))
        fail(e.pos, "E_PROFILE", "cannot use #[test_only] constant `" + constant.name + "` in product code [CL-20]");
    return &constant;
}

ExprInfo Checker::evaluate_constant(const Constant& constant, Position use) {
    if (const auto it = constant_values_.find(&constant); it != constant_values_.end()) return it->second;
    if (!pending_constants_.insert(&constant).second)
        fail(use, "E_TYPE", "cyclic initializer for constant `" + constant.name + "`");
    const TestOnlyDeclScope test_scope(*this, constant.is_test_only);
    const Type type = resolve_type(constant.type);
    ExprInfo value;
    if (!constant.initializer) {
        if (!doc_omissions_)
            fail(constant.pos, "E_SYNTAX", "an omitted constant value is only allowed in a documentation module");
        if (!storable_option_payload(type))
            fail(constant.type.pos, "E_TYPE", "a documentation constant requires a storable value type");
    } else {
        const Expr& expr = *constant.initializer;
        if (is_unsigned_integer(type.kind)) {
            check_const_unsigned(expr, type);
            value = analysis_.exprs.at(&expr);
        } else {
            if (type.kind != Kind::Int8 && type.kind != Kind::Int16 &&
                type.kind != Kind::Int32 && type.kind != Kind::Int64 && type.kind != Kind::Number &&
                type.kind != Kind::Bool && type.kind != Kind::Char &&
                type.kind != Kind::Float32 && type.kind != Kind::RangeValue &&
                !is_terminology_code(type.kind) &&
                (type.kind != Kind::Text || type.owned_text))
                fail(constant.type.pos, "E_TYPE", "a module const requires a supported scalar value type");
            require_constant_expression(expr);
            const Type actual = check_constant_value(expr, Scope{}, type);
            require_signature_type(type, actual, expr.pos, "constant `" + constant.name + "`");
            if (actual.kind == Kind::Number && actual.quantity && !type.quantity)
                fail(expr.pos, "E_UNIT", "a constant cannot erase a dimensionless unit; declare f64[1]");
            value = fold_constant(expr);
        }
    }
    value.type = type;
    value.constant = &constant;
    pending_constants_.erase(&constant);
    return constant_values_.emplace(&constant, std::move(value)).first->second;
}

std::optional<double> Checker::explicit_f64_nonfinite(const Expr& expression) const {
    const Expr* value = &expression;
    bool negative = false;
    while (value->kind == Expr::Kind::Unary && value->text == "-") {
        negative = !negative;
        value = &value->args.front();
    }
    if (value->kind != Expr::Kind::Name || builtin_nonfinite(*value) != Kind::Number)
        return std::nullopt;
    const double bits = value->text == "f64::INFINITY" ? std::numeric_limits<double>::infinity() : quiet_nan;
    return negative ? -bits : bits;
}

void Checker::require_constant_expression(const Expr& e, const Scope* locals) const {
    using K = Expr::Kind;
    if (e.kind == K::Name) {
        if (const auto* local = locals ? locals->find(e.text) : nullptr) {
            if (local->constant_i8 || local->constant_i16 || local->constant_i32 ||
                local->constant_unsigned || local->constant_i64 || local->constant_char || local->constant_f32)
                return;
            fail(e.pos, "E_TYPE", "const initializer requires a compile-time scalar expression");
        }
        if (builtin_nonfinite(e)) return;
        const auto* constant = named_constant(e);
        if (!constant) fail(e.pos, "E_NAME", "unknown constant `" + e.text + "`");
        if (!constant->initializer) fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
        return;
    }
    if (e.kind == K::Number || e.kind == K::Boolean || e.kind == K::Char ||
        e.kind == K::String || e.kind == K::CodeLiteral) return;
    const bool unary = e.kind == K::Unary && (e.text == "+" || e.text == "-" || e.text == "!" || e.text == "~");
    const bool binary = e.kind == K::Binary && (constexpr_arithmetic(e.text) || is_bitwise_op(e.text) || is_short_circuit(e.text));
    const bool call = e.kind == K::Call && !e.closure_invocation;
    if (builtin_duration_constructor(e))
        fail(e.pos, "E_TYPE", "a constant expression can only call a constexpr fn");
    if (!unary && !binary && !constexpr_cast(e) && !call)
        fail(e.pos, "E_TYPE", "const initializer requires a compile-time scalar expression");
    for (const Expr& arg : e.args) require_constant_expression(arg, locals);
}

void Checker::require_constexpr_expression(const Expr& e) const {
    using K = Expr::Kind;
    switch (e.kind) {
    case K::Name: case K::Number: case K::Boolean: case K::Char:
    case K::String: case K::CodeLiteral: case K::Unit:
    case K::If: case K::Return:
        break;
    case K::Block:
        if (e.omitted_block) fail(*e.omitted_block, "E_TYPE", "an omitted block has no constexpr value");
        require_constexpr_statements(e.body);
        break;
    case K::Call:
        if (!e.closure_invocation) break;
        fail(e.pos, "E_TYPE", "constexpr fn can only call a named constexpr function");
    case K::Unary:
        if (e.text == "+" || e.text == "-" || e.text == "!" || e.text == "~") break;
        fail(e.pos, "E_TYPE", "unsupported unary operator in constexpr fn");
    case K::Binary:
        if (constexpr_arithmetic(e.text) || is_bitwise_op(e.text) || is_comparison(e.text) || is_short_circuit(e.text)) break;
        fail(e.pos, "E_TYPE", "unsupported binary operator in constexpr fn");
    case K::Cast:
        if (constexpr_cast(e)) break;
        fail(e.pos, "E_TYPE", "constexpr fn supports only integer unit casts and supported floating-point casts");
    default:
        fail(e.pos, "E_TYPE", "constexpr fn requires a pure scalar expression");
    }
    for (const auto& arg : e.args) require_constexpr_expression(arg);
}

void Checker::check_constant_call(const Function& fn, Position at) {
    constexpr std::size_t max_depth = 64;
    if (!fn.is_constexpr)
        fail(at, "E_TYPE", "a constant expression can only call a constexpr fn");
    if (fn.omitted_body)
        fail(at, "E_TYPE", "an omitted constexpr function body has no compile-time value");
    if (std::ranges::find(constexpr_active_, &fn, &ConstexprBody::function) != constexpr_active_.end())
        fail(at, "E_TYPE", "cyclic constexpr call to `" + fn.name + "`");
    if (constexpr_active_.size() == max_depth)
        fail(at, "E_TYPE", "constexpr call depth exceeds 64 functions");
    auto depth = constexpr_depth_.find(&fn);
    if (depth == constexpr_depth_.end()) {
        constexpr_active_.push_back({&fn, 1});
        try {
            {
                const FunctionBodyContext boundary(*this, fn);
                require_constexpr_statements(fn.body);
            }
            check_body(fn);
        } catch (const Diagnostic&) {
            constexpr_active_.pop_back();
            remember_diagnostic_origin(fn);
            throw;
        }
        const auto checked_depth = constexpr_active_.back().depth;
        constexpr_active_.pop_back();
        depth = constexpr_depth_.emplace(&fn, checked_depth).first;
    }
    if (constexpr_active_.size() + depth->second > max_depth)
        fail(at, "E_TYPE", "constexpr call depth exceeds 64 functions");
    if (!constexpr_active_.empty()) {
        auto& caller = constexpr_active_.back();
        caller.depth = std::max(caller.depth, 1 + depth->second);
    }
}

ExprInfo Checker::fold_constant_call(const Expr& e, const ExprInfo& info,
                                const ConstantScope& scope, std::size_t& remaining) const {
    const auto& fn = *info.callee;
    ConstantScope parameters;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        const auto slot = info.argument_slot(i);
        parameters.locals.emplace(fn.params[slot].name, fold_constant(e.args[i], scope, remaining));
    }
    ExprInfo value;
    try {
        value = fold_constant_body(fn.body, parameters, remaining);
    } catch (ConstantReturn& returned) {
        value = std::move(returned.value);
    }
    ExprInfo folded = info;
    folded.i8_literal = value.i8_literal;
    folded.i16_literal = value.i16_literal;
    folded.i32_literal = value.i32_literal;
    folded.i64_literal = value.i64_literal;
    folded.char_literal = value.char_literal;
    folded.f32_literal = value.f32_literal;
    folded.unsigned_literal = value.unsigned_literal;
    folded.constant_scalar = std::move(value.constant_scalar);
    folded.explicit_nonfinite = value.explicit_nonfinite;
    return folded;
}

ExprInfo Checker::fold_constant(const Expr& e, const ConstantScope& scope, std::size_t& remaining) const {
    using K = Expr::Kind;
    if (remaining == 0) fail(e.pos, "E_TYPE", "constexpr evaluation exceeds 100000 expressions");
    --remaining;
    ExprInfo info = analysis_.exprs.at(&e);
    info.type = resolve_type_vars(info.type);
    if (info.constant) {
        if (!info.constant->initializer)
            fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
        return info;
    }
    if (info.i8_literal || info.i16_literal || info.i32_literal || info.i64_literal ||
        info.unsigned_literal || info.char_literal || info.f32_literal || info.explicit_nonfinite)
        return info;
    if (e.kind == K::Char) { info.char_literal = e.char_value; return info; }
    if (e.kind == K::String) info.constant_scalar = e.text;
    else if (e.kind == K::CodeLiteral) info.constant_scalar = e.args.front().text;
    else if (e.kind == K::Boolean) info.constant_scalar = e.text == "true";
    else if (e.kind == K::Number) {
        if (info.type.kind == Kind::Float32) info.constant_scalar = info.number32;
        else info.constant_scalar = info.number;
    }
    else if (e.kind == K::Name) {
        if (const auto* value = scope.find(e.text)) return *value;
        fail(e.pos, "E_NAME", "unknown name in constant expression `" + e.text + "`");
    } else if (e.kind == K::Unit) {
        return info;
    } else if (e.kind == K::Call && info.callee) {
        return fold_constant_call(e, info, scope, remaining);
    } else if (e.kind == K::Block) {
        ConstantScope block{&scope, {}};
        return fold_constant_body(e.body, block, remaining);
    } else if (e.kind == K::If) {
        const auto condition = fold_constant(e.args.front(), scope, remaining);
        const std::size_t branch = std::get<bool>(condition.constant_scalar) ? 1 : 2;
        return branch < e.args.size() ? fold_constant(e.args[branch], scope, remaining) : info;
    } else if (e.kind == K::Return) {
        throw ConstantReturn{e.args.empty() ? ExprInfo{} : fold_constant(e.args.front(), scope, remaining)};
    } else if (e.kind == K::Cast && e.args.size() == 1 &&
               (info.type.kind == Kind::Never || is_constexpr_cast_target(info.type, e.args.front()))) {
        const auto input = fold_constant(e.args.front(), scope, remaining);
        if (info.type.kind == Kind::Never) return input;
        if (info.type.kind == Kind::Float32) {
            if (input.unsigned_literal) info.constant_scalar = static_cast<float>(*input.unsigned_literal);
            else if (input.i8_literal) info.constant_scalar = static_cast<float>(*input.i8_literal);
            else if (input.i16_literal) info.constant_scalar = static_cast<float>(*input.i16_literal);
            else info.constant_scalar = std::get<float>(input.constant_scalar);
            info.explicit_nonfinite = input.explicit_nonfinite;
            return info;
        }
        if (info.type.kind == Kind::Number) {
            if (input.unsigned_literal) info.constant_scalar = static_cast<double>(*input.unsigned_literal);
            else if (input.i8_literal) info.constant_scalar = static_cast<double>(*input.i8_literal);
            else if (input.i16_literal) info.constant_scalar = static_cast<double>(*input.i16_literal);
            else if (input.i32_literal) info.constant_scalar = static_cast<double>(*input.i32_literal);
            else if (input.type.kind == Kind::Float32)
                info.constant_scalar = static_cast<double>(std::get<float>(input.constant_scalar));
            else
                info.constant_scalar = convert_unit_value(std::get<double>(input.constant_scalar),
                                                          info.number, info.offset);
        } else if (info.type.kind == Kind::Char) {
            info.char_literal = input.char_literal ? *input.char_literal
                                                   : static_cast<std::uint32_t>(*input.unsigned_literal);
        } else if (is_unsigned_integer(info.type.kind)) {
            info.unsigned_literal = input.char_literal ? static_cast<std::uint64_t>(*input.char_literal)
                                                       : *input.unsigned_literal;
        } else if (info.type.kind == Kind::Int8) {
            info.i8_literal = *input.i8_literal;
        } else if (info.type.kind == Kind::Int16) {
            if (input.i16_literal) info.i16_literal = *input.i16_literal;
            else if (input.i8_literal) info.i16_literal = static_cast<std::int16_t>(*input.i8_literal);
            else info.i16_literal = static_cast<std::int16_t>(*input.unsigned_literal);
        } else if (info.type.kind == Kind::Int32 && !info.type.quantity) {
            if (input.i32_literal) info.i32_literal = *input.i32_literal;
            else if (input.i8_literal) info.i32_literal = static_cast<std::int32_t>(*input.i8_literal);
            else if (input.i16_literal) info.i32_literal = static_cast<std::int32_t>(*input.i16_literal);
            else info.i32_literal = static_cast<std::int32_t>(*input.unsigned_literal);
        } else if (info.type.kind == Kind::Int64 && !info.type.quantity) {
            if (input.i64_literal) info.i64_literal = *input.i64_literal;
            else if (input.i32_literal) info.i64_literal = static_cast<std::int64_t>(*input.i32_literal);
            else if (input.i16_literal) info.i64_literal = static_cast<std::int64_t>(*input.i16_literal);
            else if (input.i8_literal) info.i64_literal = static_cast<std::int64_t>(*input.i8_literal);
            else info.i64_literal = static_cast<std::int64_t>(*input.unsigned_literal);
        } else {
            try {
                if (info.type.kind == Kind::Int64)
                    info.i64_literal = eval_i64_scale(*input.i64_literal, info.i64_scale, e.pos);
                else
                    info.i32_literal = eval_i32_scale(*input.i32_literal, info.i32_scale, e.pos);
            } catch (const Diagnostic& diagnostic) {
                fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in constant expression");
            }
        }
    } else if (e.kind == K::Unary || e.kind == K::Binary) {
        const auto left = fold_constant(e.args.front(), scope, remaining);
        const char op = e.text.front();
        const bool unary = e.kind == K::Unary;
        const auto eval_right = [&] { return fold_constant(e.args[1], scope, remaining); };
        if (info.type.kind == Kind::Never) {
            if (!unary) (void)eval_right();
            return left;
        }
        if (!unary && is_comparison(e.text)) {
            info.constant_scalar = constant_compare(e.text, left, eval_right());
        } else if (info.type.kind == Kind::Bool) {
            const bool lhs = std::get<bool>(left.constant_scalar);
            if (unary) info.constant_scalar = !lhs;
            else if ((op == '&' && !lhs) || (op == '|' && lhs)) info.constant_scalar = lhs;
            else info.constant_scalar = std::get<bool>(eval_right().constant_scalar);
        } else if (info.type.kind == Kind::Int8) {
            try {
                const auto lhs = *left.i8_literal;
                if (!unary) {
                    const auto rhs = *eval_right().i8_literal;
                    info.i8_literal = is_bitwise_op(e.text) ? eval_i8_bit(e.text, lhs, rhs, e.pos)
                                                            : eval_i8(op, lhs, rhs, e.pos);
                } else if (op == '~') {
                    info.i8_literal = static_cast<std::int8_t>(~lhs);
                } else {
                    info.i8_literal = op == '-' ? eval_i8('-', 0, lhs, e.pos) : lhs;
                }
            } catch (const Diagnostic& diagnostic) {
                if (diagnostic.code != "E_RUNTIME") throw;
                fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in const initializer");
            }
        } else if (info.type.kind == Kind::Int16) {
            try {
                const auto lhs = *left.i16_literal;
                if (!unary) {
                    const auto rhs = *eval_right().i16_literal;
                    info.i16_literal = is_bitwise_op(e.text) ? eval_i16_bit(e.text, lhs, rhs, e.pos)
                                                             : eval_i16(op, lhs, rhs, e.pos);
                } else if (op == '~') {
                    info.i16_literal = static_cast<std::int16_t>(~lhs);
                } else {
                    info.i16_literal = op == '-' ? eval_i16('-', 0, lhs, e.pos) : lhs;
                }
            } catch (const Diagnostic& diagnostic) {
                if (diagnostic.code != "E_RUNTIME") throw;
                fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in const initializer");
            }
        } else if (info.type.kind == Kind::Int32) {
            try {
                const auto lhs = *left.i32_literal;
                if (!unary) {
                    const auto rhs = *eval_right().i32_literal;
                    info.i32_literal = is_bitwise_op(e.text) ? eval_i32_bit(e.text, lhs, rhs, e.pos)
                                                             : eval_i32(op, lhs, rhs, e.pos);
                } else if (op == '~') {
                    info.i32_literal = ~lhs;
                } else {
                    info.i32_literal = op == '-' ? eval_i32('-', 0, lhs, e.pos) : lhs;
                }
            } catch (const Diagnostic& diagnostic) {
                if (diagnostic.code != "E_RUNTIME") throw;
                fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in const initializer");
            }
        } else if (info.type.kind == Kind::Int64) {
            try {
                const auto lhs = *left.i64_literal;
                if (!unary) {
                    const auto rhs = *eval_right().i64_literal;
                    info.i64_literal = is_bitwise_op(e.text) ? eval_i64_bit(e.text, lhs, rhs, e.pos)
                                                             : eval_i64(op, lhs, rhs, e.pos);
                } else if (op == '~') {
                    info.i64_literal = ~lhs;
                } else {
                    info.i64_literal = op == '-' ? eval_i64('-', 0, lhs, e.pos) : lhs;
                }
            } catch (const Diagnostic& diagnostic) {
                if (diagnostic.code != "E_RUNTIME") throw;
                fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in const initializer");
            }
        } else if (is_unsigned_integer(info.type.kind)) {
            try {
                const auto lhs = *left.unsigned_literal;
                if (info.type.kind == Kind::UInt8) {
                    const auto l8 = static_cast<std::uint8_t>(lhs);
                    if (!unary) {
                        const auto r8 = static_cast<std::uint8_t>(*eval_right().unsigned_literal);
                        info.unsigned_literal = eval_u8_bit(e.text, l8, r8, e.pos);
                    } else if (op == '~') {
                        info.unsigned_literal = static_cast<std::uint8_t>(~l8);
                    } else {
                        info.unsigned_literal = l8;
                    }
                } else if (info.type.kind == Kind::UInt16) {
                    const auto l16 = static_cast<std::uint16_t>(lhs);
                    if (!unary) {
                        const auto r16 = static_cast<std::uint16_t>(*eval_right().unsigned_literal);
                        info.unsigned_literal = eval_u16_bit(e.text, l16, r16, e.pos);
                    } else if (op == '~') {
                        info.unsigned_literal = static_cast<std::uint16_t>(~l16);
                    } else {
                        info.unsigned_literal = l16;
                    }
                } else if (info.type.kind == Kind::UInt32) {
                    const auto l32 = static_cast<std::uint32_t>(lhs);
                    if (!unary) {
                        const auto r32 = static_cast<std::uint32_t>(*eval_right().unsigned_literal);
                        info.unsigned_literal = is_bitwise_op(e.text) ? eval_u32_bit(e.text, l32, r32, e.pos)
                                                                      : eval_u32(op, l32, r32, e.pos);
                    } else if (op == '~') {
                        info.unsigned_literal = static_cast<std::uint32_t>(~l32);
                    } else {
                        info.unsigned_literal = l32;
                    }
                } else {
                    const bool is_usize = info.type.kind == Kind::USize;
                    if (!unary) {
                        const auto rhs = *eval_right().unsigned_literal;
                        info.unsigned_literal = is_bitwise_op(e.text)
                            ? (is_usize ? eval_usize_bit(e.text, lhs, rhs, e.pos)
                                        : eval_u64_bit(e.text, lhs, rhs, e.pos))
                            : (is_usize ? eval_usize(op, lhs, rhs, e.pos)
                                        : eval_u64(op, lhs, rhs, e.pos));
                    } else if (op == '~') {
                        info.unsigned_literal = ~lhs;
                    } else {
                        info.unsigned_literal = lhs;
                    }
                }
            } catch (const Diagnostic& diagnostic) {
                if (diagnostic.code != "E_RUNTIME") throw;
                fail(diagnostic.pos, "E_TYPE", diagnostic.message + " in const initializer");
            }
        } else if (info.type.kind == Kind::Float32) {
            const auto lhs = std::get<float>(left.constant_scalar);
            if (unary) info.constant_scalar = op == '-' ? -lhs : lhs;
            else {
                const auto rhs = std::get<float>(eval_right().constant_scalar);
                if (op == '/' && rhs == 0)
                    fail(e.pos, "E_TYPE", "division by zero in const initializer");
                info.constant_scalar = float32_arithmetic(op, lhs, rhs);
            }
        } else {
            const auto lhs = std::get<double>(left.constant_scalar);
            if (unary) info.constant_scalar = op == '-' ? -lhs : lhs;
            else {
                const auto rhs = std::get<double>(eval_right().constant_scalar);
                if (op == '/' && rhs == 0)
                    fail(e.pos, "E_TYPE", "division by zero in const initializer");
                info.constant_scalar = op == '+' ? lhs + rhs : op == '-' ? lhs - rhs :
                                       op == '*' ? lhs * rhs : lhs / rhs;
            }
        }
    } else {
        fail(e.pos, "E_TYPE", "const initializer requires a compile-time scalar expression");
    }
    if (const auto* number = std::get_if<double>(&info.constant_scalar); number && !std::isfinite(*number))
        fail(e.pos, "E_TYPE", "non-finite value in const initializer");
    if (const auto* number = std::get_if<float>(&info.constant_scalar); number && !std::isfinite(*number))
        fail(e.pos, "E_TYPE", "non-finite f32 value in const initializer");
    return info;
}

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

static MethodTypeBinding make_type_binding(const std::vector<FieldName>& params, const std::vector<Type>& arguments) {
    MethodTypeBinding binding{params[0].name, arguments[0], {}};
    for (std::size_t i = 1; i < params.size() && i < arguments.size(); ++i) {
        binding.extra.emplace_back(params[i].name, arguments[i]);
    }
    return binding;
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

void Checker::require_visible(const Type& type, Position at, const std::string& what) const {
    std::unordered_set<const StructInfo*> seen;
    auto check = [&](auto& self, const Type& cur) -> void {
        const Type& leaf = leaf_type(cur);
        if ((leaf.kind == Kind::Ref || leaf.kind == Kind::RawPtr || leaf.kind == Kind::Slice) && leaf.element) {
            self(self, *leaf.element);
            return;
        }
        if (is_checked_result(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, result_success_type(*leaf.structure));
            self(self, result_error_type(*leaf.structure));
            return;
        }
        if (is_option(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, option_payload(*leaf.structure));
            return;
        }
        const auto* structure = leaf.kind == Kind::Struct || leaf.kind == Kind::RangeValue ? leaf.structure : nullptr;
        if (structure && !seen.insert(structure).second) return;
        if (structure && structure->is_tuple()) {
            for (const Type& field : structure->fields) self(self, field);
            return;
        }
        if (const Type* vec_elem = structure ? structure->vector_element() : nullptr) {
            self(self, *vec_elem);
            return;
        }
        if (structure && (structure->is_arc() || structure->is_box())) {
            if (!structure->fields.empty()) self(self, structure->fields.front());
            return;
        }
        if (structure && structure->type_argument) {
            for (const auto& arg : structure->all_type_arguments()) self(self, arg);
        }
        if (leaf.kind == Kind::Point && leaf.frame.marker) {
            const CoordinateMarker& marker = *leaf.frame.marker;
            if (marker.local) {
                if (marker.file != at.file)
                    fail(at, "E_MODULE_PRIVATE",
                         what + " exposes the block-local coordinate marker `" + marker.name + "`");
                return;
            }
            structure = &analysis_.structures.at(scoped_name(marker.file, marker.name));
        }
        if (!structure) return;
        const Structure& decl = *structure->decl;
        if (decl.exported || decl.pos.file == at.file) return;
        const std::string category = (decl.range_type || decl.type_alias) ? "type" : decl.variants ? "enum" : "struct";
        fail(at, "E_MODULE_PRIVATE",
             what + " exposes `" + type_text(type) + "`, whose " + category +
                 " is private to its module; the module must declare `export " + category + " " +
                 decl.name + "` or keep such values inside the module");
    };
    check(check, type);
}

void Checker::require_exported_alias_target_visible(const Type& type, Position at, const std::string& alias_name) const {
    std::unordered_set<const StructInfo*> seen;
    auto check = [&](auto& self, const Type& cur) -> void {
        const Type& leaf = leaf_type(cur);
        if ((leaf.kind == Kind::Ref || leaf.kind == Kind::RawPtr || leaf.kind == Kind::Slice) && leaf.element) {
            self(self, *leaf.element);
            return;
        }
        if ((leaf.kind == Kind::Cell || leaf.kind == Kind::Channel || leaf.kind == Kind::Phi) && leaf.element) {
            self(self, *leaf.element);
            return;
        }
        auto check_marker = [&](const std::shared_ptr<const CoordinateMarker>& marker_opt) {
            if (!marker_opt) return;
            const CoordinateMarker& marker = *marker_opt;
            if (marker.local)
                fail(at, "E_MODULE_PRIVATE",
                     "exported type alias `" + alias_name + "` cannot refer to local coordinate marker `" +
                         marker.name + "`");
            const auto it = analysis_.structures.find(scoped_name(marker.file, marker.name));
            if (it != analysis_.structures.end() && it->second.decl && !it->second.decl->exported) {
                fail(at, "E_MODULE_PRIVATE",
                     "exported type alias `" + alias_name + "` cannot refer to private type `" +
                         it->second.decl->name + "` of the same module; declare it `export`");
            }
        };
        if (leaf.kind == Kind::Point || leaf.kind == Kind::Affine) check_marker(leaf.frame.marker);
        if (leaf.kind == Kind::Affine) check_marker(leaf.target.marker);
        if (is_checked_result(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, result_success_type(*leaf.structure));
            self(self, result_error_type(*leaf.structure));
            return;
        }
        if (is_option(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, option_payload(*leaf.structure));
            return;
        }
        const auto* structure = (leaf.kind == Kind::Struct || leaf.kind == Kind::RangeValue) ? leaf.structure : nullptr;
        if (!structure) return;
        if (!seen.insert(structure).second) return;
        if (structure->is_tuple()) {
            for (const Type& field : structure->fields) self(self, field);
            return;
        }
        if (const Type* vec_elem = structure->vector_element()) {
            self(self, *vec_elem);
            return;
        }
        if (structure->is_arc() || structure->is_box()) {
            if (!structure->fields.empty()) self(self, structure->fields.front());
            return;
        }
        if (structure->is_sync()) {
            if (const Type* sp = structure->sync_payload()) self(self, *sp);
            return;
        }
        if (structure == checked_error_type().structure ||
            structure == parse_error_type().structure ||
            structure == lock_error_type().structure) {
            return;
        }
        if (structure->type_argument) {
            for (const auto& arg : structure->all_type_arguments()) self(self, arg);
        }
        if (!structure->decl || structure->decl->exported) return;
        const std::string category = structure->decl->range_type ? "type" : structure->decl->variants ? "enum" : "struct";
        fail(at, "E_MODULE_PRIVATE",
             "exported type alias `" + alias_name + "` cannot refer to private " + category + " `" +
                 structure->decl->name + "` of the same module; declare it `export " + category + " " +
                 structure->decl->name + "`");
    };
    check(check, type);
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

void Checker::collect_structures() {
    for (const Structure& decl : program_.structures) {
        const bool document_listener = doc_omissions_ && decl.name == "TcpListener" && !decl.variants &&
            !decl.type_parameter && !program_.modules.empty() && program_.modules.at(decl.pos.file).document_fixture &&
            program_.modules.at(decl.pos.file).name == "std.net";
        if (!document_listener) require_user_structure_name(decl.name, decl.pos);
        if (decl.type_parameter) {
            if (is_reserved_generic_struct_name(decl.name))
                fail(decl.pos, "E_NAME", "generic struct `" + decl.name + "` conflicts with a built-in type");
        }
        // 선언마다 표의 항목 하나가 타입 하나다. 다른 모듈은 `한정자::이름`으로 공개 타입만 가리킨다.
        auto [entry, inserted] = analysis_.structures.try_emplace(scoped_name(decl.pos.file, decl.name));
        if (!inserted) fail(decl.pos, "E_NAME", "type `" + decl.name + "` is declared twice");
        entry->second.decl = &decl;
        entry->second.repr_c = decl.repr_c;
        if (decl.pos.file != 0 && decl.pos.file < program_.modules.size())
            entry->second.module = program_.modules[decl.pos.file].name;
        if (program_.standard_geometry == decl.pos.file && (decl.name == "Lps" || decl.name == "Ras")) {
            entry->second.meta = FrameMarkerMeta{nullptr, decl.name == "Lps" ? Frame::Lps : Frame::Ras};
        } else if (decl.marker && !decl.type_parameter) {
            const auto& owner = decl.pos.file == 0 ? program_.module_name : entry->second.module;
            entry->second.meta = FrameMarkerMeta{
                std::make_shared<CoordinateMarker>(CoordinateMarker{owner + "::" + decl.name, decl.name, decl.pos.file}),
                std::nullopt};
        }
    }
    for (const Structure& decl : program_.structures) {
        StructInfo& info = analysis_.structures.at(scoped_name(decl.pos.file, decl.name));
        if (decl.type_parameter) {
            if (decl.repr_c)
                fail(decl.repr_pos.value_or(decl.pos), "E_TYPE", "#[repr(C)] does not support generic type parameters");
            for (const auto& tp : decl.all_type_parameters()) {
                require_user_structure_name(tp.name, tp.pos);
                check_reserved_type_parameter_name(tp, "struct");
            }
            continue;
        }
        const TestOnlyDeclScope test_scope(*this, decl.is_test_only);
        if (decl.type_alias) {
            (void)resolve_type_alias(info, decl.pos);
            continue;
        }
        if (decl.range_type) info.meta = resolve_bounded_range(*decl.range_type);
        collect_fields(info, decl.fields, decl.name);
        if (!decl.variants) continue;
        for (const EnumVariant& variant : *decl.variants) {
            const auto tag = info.variants.size();
            if (tag >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
                fail(variant.name.pos, "E_TYPE", "too many enum variants");
            if (!info.variant_indices.emplace(variant.name.name, tag).second)
                fail(variant.name.pos, "E_NAME", "duplicate variant `" + variant.name.name + "` in `" + decl.name + "`");
            VariantInfo& layout = info.variants.emplace_back();
            layout.decl = &variant;
            layout.tag = static_cast<std::int32_t>(tag);
            collect_fields(layout, variant.fields, decl.name + "::" + variant.name.name);
        }
    }
    structures_collected_ = true;
    for (auto& entry : analysis_.structures) {
        auto& info = entry.second;
        if (info.decl->type_parameter || info.decl->type_alias) continue;
        const TestOnlyDeclScope test_scope(*this, info.decl->is_test_only);
        resolve_layout(info, 0);
        if (info.repr_c) {
            if (info.decl->marker)
                fail(info.decl->repr_pos.value_or(info.decl->pos), "E_TYPE",
                     "#[repr(C)] requires a concrete struct body, not a marker struct");
            if (info.fields.empty())
                fail(info.decl->repr_pos.value_or(info.decl->pos), "E_TYPE",
                     "#[repr(C)] struct `" + info.decl->name + "` must have at least one field");
            if (const Function* dtor = info.effective_destructor())
                fail(dtor->pos, "E_TYPE",
                     "#[repr(C)] struct `" + info.decl->name + "` cannot declare a destructor");
            auto align_up = [](std::size_t value, std::size_t align) -> std::size_t {
                const std::size_t mask = align - 1u;
                if (value > std::numeric_limits<std::size_t>::max() - mask) {
                    return std::numeric_limits<std::size_t>::max();
                }
                return (value + mask) & ~mask;
            };
            auto check_repr_c_field = [&](auto& self, Position fpos, std::string_view fname, const Type& t,
                                          std::unordered_set<const StructInfo*>& seen) -> std::pair<std::size_t, std::size_t> {
                if (is_protected(t)) {
                    fail(fpos, "E_PHI",
                         "#[repr(C)] field `" + std::string(fname) + "` cannot use protected type `" + type_text(t) + "`");
                }
                switch (t.kind) {
                case Kind::Int8: case Kind::UInt8: case Kind::Bool:
                    return {1u, 1u};
                case Kind::Int16: case Kind::UInt16:
                    return {2u, 2u};
                case Kind::Int32: case Kind::UInt32: case Kind::Float32:
                    return {4u, 4u};
                case Kind::Int64: case Kind::UInt64: case Kind::USize: case Kind::Number:
                    return {8u, 8u};
                case Kind::RawPtr:
                    if (t.element && is_protected(*t.element)) {
                        fail(fpos, "E_PHI",
                             "#[repr(C)] pointer field `" + std::string(fname) + "` cannot point to protected type `" + type_text(*t.element) + "`");
                    }
                    if (t.element) {
                        std::unordered_set<const StructInfo*> char_seen;
                        if (type_contains_matching(
                                *t.element, [](const Type& ct) { return ct.kind == Kind::Char; }, char_seen)) {
                            fail(fpos, "E_TYPE",
                                 "#[repr(C)] pointer field `" + std::string(fname) +
                                     "` cannot point to Unicode scalar type `char`; use `u8` or `i8` for C `char`");
                        }
                    }
                    return {8u, 8u};
                case Kind::Array: {
                    if (t.length <= 0) {
                        fail(fpos, "E_TYPE",
                             "#[repr(C)] array field `" + std::string(fname) + "` must have positive length");
                    }
                    if (!t.element) {
                        fail(fpos, "E_TYPE",
                             "#[repr(C)] array field `" + std::string(fname) + "` has no element type");
                    }
                    const auto [esz, eal] = self(self, fpos, fname, *t.element, seen);
                    const std::size_t stride = align_up(esz, eal);
                    const std::size_t len = static_cast<std::size_t>(t.length);
                    if (stride == std::numeric_limits<std::size_t>::max() ||
                        (len > 0u && stride > 4096u / len) || (stride * len) > 4096u) {
                        fail(fpos, "E_TYPE",
                             "#[repr(C)] array field `" + std::string(fname) + "` exceeds maximum C-ABI array size of 4096 bytes");
                    }
                    return {stride * len, eal};
                }
                case Kind::Struct: {
                    if (!t.structure || !t.structure->repr_c || t.structure->is_vector() ||
                        t.structure->is_arc() || t.structure->is_box() || t.structure->is_tuple() ||
                        !t.structure->variants.empty()) {
                        fail(fpos, "E_TYPE",
                             "#[repr(C)] field `" + std::string(fname) + "` has non-C-ABI type `" + type_text(t) + "`");
                    }
                    if (!seen.insert(t.structure).second) return {1u, 1u};
                    std::size_t off = 0;
                    std::size_t max_al = 1u;
                    for (std::size_t k = 0; k < t.structure->fields.size(); ++k) {
                        const auto [fsz, fal] = self(self, fpos, t.structure->decl->fields[k].name, t.structure->fields[k], seen);
                        off = align_up(off, fal);
                        if (off > 65536u || fsz > 65536u - off) off = 65537u;
                        else off += fsz;
                        max_al = std::max(max_al, fal);
                    }
                    seen.erase(t.structure);
                    const std::size_t sub_sz = align_up(off, max_al);
                    if (sub_sz > 65536u) {
                        fail(fpos, "E_TYPE",
                             "#[repr(C)] struct `" + t.structure->decl->name + "` exceeds maximum C-ABI struct size of 65536 bytes");
                    }
                    return {sub_sz, max_al};
                }
                default:
                    fail(fpos, "E_TYPE",
                         "#[repr(C)] field `" + std::string(fname) + "` has non-C-ABI type `" + type_text(t) + "`");
                }
            };
            std::unordered_set<const StructInfo*> seen{&info};
            std::size_t off = 0;
            std::size_t max_al = 1u;
            for (std::size_t i = 0; i < info.fields.size(); ++i) {
                const auto [fsz, fal] = check_repr_c_field(check_repr_c_field, info.decl->fields[i].pos, info.decl->fields[i].name, info.fields[i], seen);
                off = align_up(off, fal);
                if (off > 65536u || fsz > 65536u - off) off = 65537u;
                else off += fsz;
                max_al = std::max(max_al, fal);
            }
            const std::size_t total_sz = align_up(off, max_al);
            if (total_sz > 65536u) {
                fail(info.decl->repr_pos.value_or(info.decl->pos), "E_TYPE",
                     "#[repr(C)] struct `" + info.decl->name + "` exceeds maximum C-ABI struct size of 65536 bytes");
            }
        }
        if (info.decl->destructor) {
            analysis_.signatures.emplace(&*info.decl->destructor,
                                         Signature{{struct_type(info)}, void_type()});
        }
    }
    propagate_cyclic_layout_traits();
}

void Checker::declare_local_structure(const Statement& statement, LocalTypes& scope) {
    const bool is_marker = !statement.omitted_structure_body && !statement.range_type && !statement.type_alias;
    if (statement.omitted_structure_body && !doc_omissions_)
        fail(*statement.omitted_structure_body, "E_SYNTAX", "an omitted struct body is only allowed during documentation checks");
    require_user_structure_name(statement.name, statement.pos);
    if (scope.locals.contains(statement.name))
        fail(statement.pos, "E_NAME", std::string(statement.type_alias ? "type" : is_marker ? "marker" : "struct") +
             " `" + statement.name + "` is declared twice in this block");
    std::optional<Type> aliased;
    if (statement.type_alias) {
        Type resolved = resolve_type(*statement.type_alias);
        if (leaf_type(resolved).kind == Kind::Closure)
            fail(statement.type_alias->pos, "E_TYPE", "a type alias cannot refer to a closure type");
        if (leaf_type(resolved).kind == Kind::Slice)
            fail(statement.type_alias->pos, "E_TYPE", "a type alias cannot refer to a slice type");
        aliased = std::move(resolved);
    }
    const auto range = statement.range_type ?
        std::optional{resolve_bounded_range(*statement.range_type)} : std::nullopt;
    const auto [definition, added] = local_declarations_.try_emplace(&statement, nullptr);
    if (!added) {
        scope.locals.emplace(statement.name, definition->second);
        return;
    }
    auto& marker = *analysis_.local_structures.emplace_back(std::make_unique<SyntheticStructure>());
    marker.declaration.pos = statement.pos;
    marker.declaration.name = statement.name;
    marker.declaration.marker = is_marker;
    marker.declaration.omitted_body = statement.omitted_structure_body;
    marker.declaration.range_type = statement.range_type;
    marker.declaration.type_alias = statement.type_alias;
    if (range) {
        marker.info.meta = *range;
    } else if (aliased) {
        marker.info.meta = TypeAliasMeta{TypeAliasMeta::State::Resolved, std::move(aliased)};
    }
    const std::string& module = statement.pos.file == 0 ? program_.module_name :
                                program_.modules.at(statement.pos.file).name;
    marker.info.decl = &marker.declaration;
    marker.info.module = module;
    marker.info.state = StructInfo::State::Ready;
    marker.info.depth = 1;
    if (is_marker) {
        const std::string identity = module + "::" + statement.name + "@" + position_text(statement.pos);
        std::shared_ptr<const CoordinateMarker> coord_marker;
        if (marker_identities_ && !in_cell_) {
            const auto previous = marker_identities_->find(identity);
            if (previous != marker_identities_->end()) coord_marker = previous->second;
        }
        if (!coord_marker)
            coord_marker = std::make_shared<CoordinateMarker>(CoordinateMarker{
                identity, statement.name, statement.pos.file, true});
        marker.info.meta = FrameMarkerMeta{std::move(coord_marker), std::nullopt};
    }
    definition->second = &marker.info;
    scope.locals.emplace(statement.name, &marker.info);
}

void Checker::collect_signatures() {
    for (const Structure& decl : program_.structures) {
        for (const FieldName& derive : decl.derives) {
            if (derive.name != "Clone")
                fail(derive.pos, "E_TYPE",
                     "unsupported derive `" + derive.name + "`; currently supported derive is `Clone`");
        }
    }

    for (const ConceptDecl& concept_decl : program_.concepts) {
        const std::string key = scoped_name(concept_decl.pos.file, concept_decl.name);
        if (!analysis_.concepts.emplace(key, &concept_decl).second)
            fail(concept_decl.pos, "E_NAME", "duplicate concept `" + concept_decl.name + "`");
    }

    std::set<std::pair<std::uint32_t, std::string>> impl_method_keys;
    for (const ImplDecl& impl_decl : program_.impls) {
        for (const FieldName& tp : impl_decl.type_parameters) {
            check_reserved_type_parameter_name(tp, "impl");
        }
        const std::string rec = impl_receiver_spelling(impl_decl);
        for (const std::string& mname : impl_decl.method_names) {
            impl_method_keys.emplace(impl_decl.pos.file, rec + "::" + mname);
        }
    }

    for (const Function& fn : program_.functions) {
        if (fn.name == "assert") fail(fn.pos, "E_NAME", "`assert` is a built-in function; choose another name");
        // 가져온 모듈도 async fn을 선언하고 태스크 연산을 쓸 수 있다. 이름은 모듈마다 따로 있다(scoped_name).
        const auto existing = analysis_.functions.find(scoped_name(fn.pos.file, fn.name));
        if (existing != analysis_.functions.end()) {
            fail(fn.pos, "E_NAME",
                 "function `" + fn.name + "` is defined more than once (first definition at " +
                     position_text(existing->second->pos) + "); rename or remove one of them");
        }

        if (!fn.type_parameter) {
            if (!impl_method_keys.contains({fn.pos.file, fn.name})) collect_signature(fn);
        } else {
            if (fn.is_constexpr)
                fail(fn.pos, "E_TYPE", "constexpr fn does not support type parameters");
            if (fn.is_test)
                fail(fn.pos, "E_TYPE", "#[test] functions cannot declare type parameters");
            const auto tps = fn.all_type_parameters();
            const auto bounds = fn.all_type_bounds();
            for (const auto& tp : tps) {
                check_reserved_type_parameter_name(tp, fn.associated_type.empty() ? "function" : "method");
            }
            if (fn.associated_type.empty()) {
                for (std::size_t idx = 0; idx < tps.size(); ++idx) {
                    const auto& bound = idx < bounds.size() ? bounds[idx] : std::nullopt;
                    if (bound) {
                        const bool is_quantity = bound->name == "Quantity";
                        const std::string ckey = resolve_concept_key(fn.pos.file, bound->name, bound->pos);
                        const bool is_concept = analysis_.concepts.contains(ckey);
                        if (!is_quantity && !is_concept)
                            fail(bound->pos, "E_TYPE",
                                 "unknown type bound `" + bound->name + "`; expected `Quantity` or a declared concept");
                    }
                }
            } else {
                for (std::size_t idx = 0; idx < tps.size(); ++idx) {
                    const auto& bound = idx < bounds.size() ? bounds[idx] : std::nullopt;
                    if (!bound) continue;
                    if (bound->name == "Fn") {
                        if (idx != 0 || tps.size() != 1)
                            fail(bound->pos, "E_TYPE", "a Fn callback method takes a single callback type parameter");
                        if (std::ranges::count_if(fn.params, [&](const Parameter& parameter) {
                                return parameter.type.name == fn.type_parameter->name;
                            }) != 1)
                            fail(bound->pos, "E_TYPE", "a Fn method requires exactly one callback parameter of type `" +
                                 fn.type_parameter->name + "`");
                        for (std::size_t i = 0; i < fn.defaults.size(); ++i)
                            if (fn.defaults[i] && fn.params[i].type.name == fn.type_parameter->name)
                                fail(fn.defaults[i]->pos, "E_TYPE", "a Fn callback parameter cannot have a default argument");
                    } else {
                        const bool is_quantity = bound->name == "Quantity";
                        const std::string ckey = resolve_concept_key(fn.pos.file, bound->name, bound->pos);
                        const bool is_concept = analysis_.concepts.contains(ckey);
                        if (!is_quantity && !is_concept)
                            fail(bound->pos, "E_TYPE",
                                 "only the reusable Fn callback bound, `Quantity`, or a declared concept is supported");
                    }
                }
            }
        }
        analysis_.functions.emplace(scoped_name(fn.pos.file, fn.name), &fn);
    }

    auto mentions_tp_token = [](auto& self, const TypeExpr& t, std::string_view tp) -> bool {
        if (t.kind == TypeExpr::Kind::Named || t.kind == TypeExpr::Kind::Generic) {
            if (t.base == tp || t.base.starts_with(std::string(tp) + "::")) return true;
        }
        if (t.inner && self(self, *t.inner, tp)) return true;
        for (const auto& a : t.args) {
            if (self(self, a, tp)) return true;
        }
        return false;
    };

    for (const ImplDecl& impl_decl : program_.impls) {
        const std::string concept_key = resolve_concept_key(impl_decl.pos.file, impl_decl.concept_name, impl_decl.concept_pos);
        const auto concept_it = analysis_.concepts.find(concept_key);
        if (concept_it == analysis_.concepts.end())
            fail(impl_decl.concept_pos, "E_NAME", "unknown concept `" + impl_decl.concept_name + "`");
        if (concept_it->second->pos.file != impl_decl.pos.file && !concept_it->second->exported)
            fail(impl_decl.concept_pos, "E_MODULE_PRIVATE",
                 "concept `" + impl_decl.concept_name + "` is private to its module; declare it `export concept`");
        const StructInfo* base_target = nullptr;
        if (impl_decl.target_type.find("::") != std::string::npos) {
            base_target = nominal(impl_decl.target_type, impl_decl.target_pos);
        } else if (const auto tit = analysis_.structures.find(scoped_name(impl_decl.pos.file, impl_decl.target_type));
                   tit != analysis_.structures.end()) {
            base_target = &tit->second;
        } else {
            base_target = nominal(impl_decl.target_type, impl_decl.target_pos);
        }
        if (!base_target)
            fail(impl_decl.target_pos, "E_NAME", "unknown type `" + impl_decl.target_type + "` in impl");
        check_test_only_type(base_target, impl_decl.target_pos);
        base_target = unwrap_alias_struct(base_target, impl_decl.target_pos);
        if (!base_target)
            fail(impl_decl.target_pos, "E_TYPE", "type `" + impl_decl.target_type + "` in impl is not a struct or enum");
        if (base_target->decl->pos.file != impl_decl.pos.file && !base_target->decl->exported) {
            fail(impl_decl.target_pos, "E_MODULE_PRIVATE",
                 "struct `" + base_target->decl->name + "` is private to its module; declare it `export struct`");
        }
        if ((!base_target->decl->type_parameter || base_target->type_argument) && !impl_decl.target_type_args.empty()) {
            fail(impl_decl.target_pos, "E_TYPE",
                 "type `" + impl_decl.target_type + "` does not take type arguments");
        }
        if (base_target->decl->type_parameter && !base_target->type_argument && impl_decl.target_type_args.empty()) {
            fail(impl_decl.target_pos, "E_TYPE",
                 "generic type `" + impl_decl.target_type + "` requires type arguments in impl");
        }
        for (const FieldName& tp : impl_decl.type_parameters) {
            const bool constrained = std::ranges::any_of(impl_decl.target_type_args, [&](const TypeExpr& ref) {
                return mentions_tp_token(mentions_tp_token, ref, tp.name);
            });
            if (!constrained) {
                fail(tp.pos, "E_TYPE",
                     "unconstrained impl type parameter `" + tp.name + "` in `impl " +
                         impl_decl.concept_name + " for " + impl_receiver_spelling(impl_decl) + "`");
            }
        }
        const ConceptDecl& concept_decl = *concept_it->second;
        const std::string receiver_name = impl_receiver_spelling(impl_decl);
        std::map<std::string, TypeExpr> assoc_map;
        for (const auto& [assoc, target_ref] : impl_decl.associated_types) {
            const bool declared = std::ranges::any_of(
                concept_decl.associated_types,
                [&](const FieldName& req) { return req.name == assoc.name; });
            if (!declared) {
                fail(assoc.pos, "E_NAME",
                     "concept `" + impl_decl.concept_name + "` has no associated type `" + assoc.name + "`");
            }
            if (!assoc_map.emplace(assoc.name, target_ref).second) {
                fail(assoc.pos, "E_NAME",
                     "duplicate associated type `" + assoc.name + "` in `impl " + impl_decl.concept_name +
                         " for " + receiver_name + "`");
            }
        }
        for (const FieldName& req_assoc : concept_decl.associated_types) {
            if (!assoc_map.contains(req_assoc.name)) {
                fail(impl_decl.pos, "E_TYPE",
                     "impl `" + impl_decl.concept_name + "` for `" + receiver_name +
                         "` is missing required associated type `" + req_assoc.name + "`");
            }
        }
        const StructInfo* effective_target = base_target;
        const MethodTypeBinding* impl_binding_ptr = nullptr;
        MethodTypeBinding generic_probe_binding;
        if (impl_decl.type_parameters.empty()) {
            if (!impl_decl.target_type_args.empty()) {
                std::vector<Type> concrete_args;
                concrete_args.reserve(impl_decl.target_type_args.size());
                for (const auto& arg_ref : impl_decl.target_type_args) {
                    concrete_args.push_back(resolve_type(arg_ref));
                }
                effective_target = &structure_instance(*base_target, std::move(concrete_args), impl_decl.target_pos);
            }
            const auto resolved_assocs =
                resolve_impl_assoc_types(impl_decl, nullptr, effective_target, impl_decl.pos);
            MethodTypeBinding binding;
            binding.parameter = "Self";
            binding.argument = struct_type(*effective_target);
            for (const auto& [aname, atype] : resolved_assocs) {
                binding.extra.emplace_back("Self::" + aname, atype);
            }
            analysis_.impl_assoc_bindings.push_back(std::move(binding));
            impl_binding_ptr = &analysis_.impl_assoc_bindings.back();
            for (const std::string& mname : impl_decl.method_names) {
                const auto fit = analysis_.functions.find(scoped_name(impl_decl.pos.file, receiver_name + "::" + mname));
                if (fit == analysis_.functions.end()) continue;
                analysis_.method_bindings.emplace(fit->second, impl_binding_ptr);
                if (!fit->second->type_parameter) {
                    const StructureFieldContext bind_ctx(*this, *impl_binding_ptr);
                    collect_signature(*fit->second);
                }
            }
        } else {
            std::vector<Type> dummy_args;
            dummy_args.reserve(impl_decl.type_parameters.size());
            for (const FieldName& tp : impl_decl.type_parameters) {
                auto decl_ptr = std::make_unique<Structure>();
                decl_ptr->pos = impl_decl.pos;
                decl_ptr->name = tp.name;
                auto info_ptr = std::make_unique<StructInfo>();
                info_ptr->decl = decl_ptr.get();
                info_ptr->state = StructInfo::State::Ready;
                info_ptr->depth = 1;
                dummy_args.push_back(struct_type(*info_ptr));
                analysis_.probe_dummy_decls.push_back(std::move(decl_ptr));
                analysis_.probe_dummy_infos.push_back(std::move(info_ptr));
            }
            generic_probe_binding = make_type_binding(impl_decl.type_parameters, dummy_args);
            std::vector<Type> dummy_target_args;
            dummy_target_args.reserve(impl_decl.target_type_args.size());
            {
                const StructureFieldContext bind_ctx(*this, generic_probe_binding);
                for (const auto& arg_ref : impl_decl.target_type_args) {
                    dummy_target_args.push_back(resolve_type(arg_ref));
                }
            }
            const StructInfo& dummy_self =
                structure_instance(*base_target, std::move(dummy_target_args), impl_decl.target_pos);
            const auto resolved_assocs =
                resolve_impl_assoc_types(impl_decl, &generic_probe_binding, &dummy_self, impl_decl.pos);
            generic_probe_binding.extra.emplace_back("Self", struct_type(dummy_self));
            for (const auto& [aname, atype] : resolved_assocs) {
                generic_probe_binding.extra.emplace_back("Self::" + aname, atype);
            }
            impl_binding_ptr = &generic_probe_binding;
        }
        const StructureFieldContext impl_ctx(*this, *impl_binding_ptr);
        const auto resolve_sig_type = [&](const TypeExpr& ref) -> Type {
            if (ref.is_shared_structure_param()) {
                return ref_type(resolve_type(*ref.inner, ref.pos),
                                ref.is_mut ? Mutability::Mutable : Mutability::Shared);
            }
            return resolve_type(ref);
        };
        for (const ConceptMethod& req : concept_decl.methods) {
            const auto fn_it = analysis_.functions.find(
                scoped_name(impl_decl.pos.file, receiver_name + "::" + req.name));
            const bool declared_in_impl = std::ranges::find(impl_decl.method_names, req.name) !=
                impl_decl.method_names.end();
            if (!declared_in_impl || fn_it == analysis_.functions.end()) {
                fail(impl_decl.pos, "E_TYPE",
                     "impl `" + impl_decl.concept_name + "` for `" + receiver_name +
                         "` is missing required method `" + req.name + "`");
            }
            const Function& impl_fn = *fn_it->second;
            const std::string actual_receiver = !impl_fn.has_receiver() ? "" :
                impl_fn.mutable_receiver() ? "&mut self" :
                impl_fn.borrowed_receiver() ? "&self" : "self";
            if (actual_receiver != req.receiver) {
                fail(impl_fn.pos, "E_TYPE",
                     "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                         receiver_name + "` expects receiver `" + req.receiver + "` but got `" +
                         actual_receiver + "`");
            }
            if (impl_fn.type_parameter) {
                const std::size_t expected_params = req.params.size() + (req.receiver.empty() ? 0 : 1);
                if (impl_fn.params.size() != expected_params) {
                    fail(impl_fn.pos, "E_TYPE",
                         "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                             receiver_name + "` expects " + std::to_string(req.params.size()) +
                             " parameter(s)");
                }
                const std::size_t offset = req.receiver.empty() ? 0 : 1;
                for (std::size_t i = 0; i < req.params.size(); ++i) {
                    const Type expected_param = resolve_sig_type(req.params[i].type);
                    const Type actual_param = resolve_sig_type(impl_fn.params[offset + i].type);
                    if (!same_type(expected_param, actual_param)) {
                        fail(impl_fn.params[offset + i].type.pos, "E_TYPE",
                             "parameter `" + impl_fn.params[offset + i].name + "` of method `" + req.name +
                                 "` in `impl " + impl_decl.concept_name + " for " + receiver_name +
                                 "` expects " + type_text(expected_param) + " but got " +
                                 type_text(actual_param));
                    }
                }
                const Type expected_result = resolve_sig_type(req.result);
                const Type actual_result = resolve_sig_type(impl_fn.result);
                if (!same_type(expected_result, actual_result)) {
                    fail(impl_fn.result.pos, "E_TYPE",
                         "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                             receiver_name + "` expects return type " + type_text(expected_result) +
                             " but got " + type_text(actual_result));
                }
                continue;
            }
            const Signature& impl_sig = analysis_.signatures.at(&impl_fn);
            const std::size_t expected_total = req.params.size() + (req.receiver.empty() ? 0 : 1);
            if (impl_sig.params.size() != expected_total) {
                fail(impl_fn.pos, "E_TYPE",
                     "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                         receiver_name + "` expects " + std::to_string(expected_total) +
                         " parameter(s) but got " + std::to_string(impl_sig.params.size()));
            }
            const std::size_t offset = req.receiver.empty() ? 0 : 1;
            for (std::size_t i = 0; i < req.params.size(); ++i) {
                const Type expected_param = resolve_type(req.params[i].type);
                if (!same_type(expected_param, impl_sig.params[offset + i])) {
                    fail(impl_fn.params[offset + i].type.pos, "E_TYPE",
                         "parameter `" + impl_fn.params[offset + i].name + "` of method `" + req.name +
                             "` in `impl " + impl_decl.concept_name + " for " + receiver_name +
                             "` expects " + type_text(expected_param) + " but got " +
                             type_text(impl_sig.params[offset + i]));
                }
            }
            const Type expected_result = resolve_type(req.result);
            if (!same_type(expected_result, impl_sig.result)) {
                fail(impl_fn.result.pos, "E_TYPE",
                     "method `" + req.name + "` in `impl " + impl_decl.concept_name + " for " +
                         receiver_name + "` expects return type " + type_text(expected_result) +
                         " but got " + type_text(impl_sig.result));
            }
        }
        for (const std::string& mname : impl_decl.method_names) {
            const auto fit = analysis_.functions.find(scoped_name(impl_decl.pos.file, receiver_name + "::" + mname));
            if (fit == analysis_.functions.end()) continue;
            analysis_.impl_methods[effective_target].push_back(fit->second);
            analysis_.concept_impl_methods.insert(fit->second);
            analysis_.impl_method_decl.emplace(fit->second, &impl_decl);
        }
        const auto key = std::pair{concept_key, effective_target};
        if (!analysis_.concept_impls.emplace(key, &impl_decl).second)
            fail(impl_decl.pos, "E_TYPE",
                 "duplicate impl of `" + impl_decl.concept_name + "` for `" + receiver_name + "`");
    }
    const auto check_ffi_type = [&](Position pos, const Type& t) {
        if (is_protected(t)) {
            fail(pos, "E_PHI",
                 "extern \"C\" signature cannot use protected type `" + type_text(t) + "`");
        }
        if (t.kind == Kind::Slice) {
            fail(pos, "E_TYPE",
                 "extern \"C\" signature cannot use slice type `" + type_text(t) +
                     "`; pass `*const T` or `*mut T` with a `usize` length");
        }
        std::unordered_set<const StructInfo*> char_seen;
        if (type_contains_matching(t, [](const Type& ct) { return ct.kind == Kind::Char; }, char_seen)) {
            fail(pos, "E_TYPE",
                 "extern \"C\" signature cannot use Unicode scalar type `char`; use `u8` or `i8` for C `char`");
        }
        std::unordered_set<const StructInfo*> seen;
        if (type_contains_matching(t, [](const Type& rt) { return rt.kind == Kind::RangeValue; }, seen)) {
            fail(pos, "E_TYPE",
                 "extern \"C\" signature cannot use range-constrained type `" + type_text(t) + "`");
        }
    };
    const auto is_zeroized_secret_extern = [](std::string_view name) {
        return name == "salus_rt_crypto_hmac_blake2b_secret" ||
               name == "salus_rt_crypto_hmac_blake2b_bytes_secret" ||
               name == "salus_rt_crypto_hmac_sha256_secret" ||
               name == "salus_rt_crypto_hmac_sha256_bytes_secret" ||
               name == "salus_rt_crypto_aead_seal_hex_secret" ||
               name == "salus_rt_crypto_aead_open_str_secret" ||
               name == "salus_rt_crypto_aead_seal_bytes_hex_secret" ||
               name == "salus_rt_crypto_aead_open_bytes_hex_secret" ||
               name == "salus_rt_crypto_pseudonymize_pid_secret" ||
               name == "salus_rt_audit_write_checkpoint_secret" ||
               name == "salus_rt_audit_verify_with_checkpoint_secret";
    };
    for (const ExternFunction& ext : program_.extern_functions) {
        Signature sig;
        for (const Parameter& p : ext.params) {
            if (p.type.is_shared_structure_param()) {
                const bool exclusive = p.type.is_mut;
                Type pt = resolve_type(*p.type.inner, p.type.pos);
                const bool allowed_secret_ref =
                    !exclusive && is_zeroized_secret_extern(ext.name) &&
                    (pt.kind == Kind::PatientId ||
                     (pt.kind == Kind::Secret &&
                      (secret_inner(pt).kind == Kind::Text || secret_inner(pt).kind == Kind::Bytes)));
                if (allowed_secret_ref) {
                    sig.params.push_back(ref_type(std::move(pt), Mutability::Shared));
                    continue;
                }
                if (is_protected(pt)) check_ffi_type(p.type.pos, pt);
                if (pt.kind != Kind::Struct || !pt.structure || !pt.structure->repr_c) {
                    fail(p.type.pos, "E_TYPE",
                         "extern \"C\" &" + std::string(exclusive ? "mut " : "") +
                             " parameter requires a #[repr(C)] struct type, got `" + type_text(pt) + "`");
                }
                check_ffi_type(p.type.pos, pt);
                sig.params.push_back(ref_type(std::move(pt), exclusive ? Mutability::Mutable : Mutability::Shared));
            } else {
                Type pt = resolve_type(p.type);
                if (pt.kind == Kind::Struct) {
                    const std::string tname = (pt.structure && pt.structure->decl)
                        ? pt.structure->decl->name : type_text(pt);
                    fail(p.type.pos, "E_TYPE",
                         "extern \"C\" requires #[repr(C)] structs to be passed by reference (&" +
                             tname + " or &mut " + tname + ")");
                }
                check_ffi_type(p.type.pos, pt);
                sig.params.push_back(std::move(pt));
            }
        }
        if (ext.result.is_shared_structure_param()) {
            fail(ext.result.pos, "E_TYPE",
                 "extern \"C\" function cannot return a borrowed reference `" + ext.result.name + "`");
        }
        sig.result = resolve_type(ext.result);
        if (sig.result.kind == Kind::Struct) {
            const std::string tname = (sig.result.structure && sig.result.structure->decl)
                ? sig.result.structure->decl->name : type_text(sig.result);
            fail(ext.result.pos, "E_TYPE",
                 "extern \"C\" functions cannot return struct `" + tname +
                     "` by value; pass &mut " + tname + " instead");
        }
        check_ffi_type(ext.result.pos, sig.result);
        if (!extern_functions_.emplace(ext.name, sig).second)
            fail(ext.pos, "E_NAME", "duplicate extern \"C\" function `" + ext.name + "`");
        analysis_.extern_functions.emplace(ext.name, std::move(sig));
    }

    // Definition-site concept-bound checking for generic functions (even if never called).
    // Scope-aware: tracks local shadowing and local aliases (`let y = x;`), and rejects
    // undeclared method calls or field accesses on type-parameter values.
    if (!concept_probe_) for (const Function& fn : program_.functions) {
        if (!fn.type_parameter || fn.omitted_body) continue;
        const auto tps = fn.all_type_parameters();
        const auto bounds = fn.all_type_bounds();
        struct BoundVar {
            std::string tp;
            const ConceptDecl* cdecl;
            bool is_mut;
            bool is_ref;
        };
        using ParamConcept = std::optional<BoundVar>;
        std::vector<std::map<std::string, ParamConcept>> env_stack;
        env_stack.emplace_back();
        for (const auto& p : fn.params) {
            const bool is_ref = p.type.kind == TypeExpr::Kind::Ref;
            const bool is_mut = is_ref && p.type.is_mut;
            const TypeExpr& unwrapped = is_ref && p.type.inner ? *p.type.inner : p.type;
            if (unwrapped.kind != TypeExpr::Kind::Named) continue;
            for (std::size_t idx = 0; idx < tps.size(); ++idx) {
                if (unwrapped.base == tps[idx].name && idx < bounds.size() && bounds[idx]) {
                    const std::string& bname = bounds[idx]->name;
                    if (bname == "Quantity" || bname == "Fn") continue;
                    const std::string ckey = resolve_concept_key(fn.pos.file, bname, bounds[idx]->pos);
                    const auto cit = analysis_.concepts.find(ckey);
                    if (cit != analysis_.concepts.end()) {
                        env_stack.back().emplace(p.name, BoundVar{tps[idx].name, cit->second, is_mut, is_ref});
                    }
                }
            }
        }
        if (env_stack.back().empty()) continue;
        auto lookup_concept = [&](const std::string& name) -> ParamConcept {
            for (auto it = env_stack.rbegin(); it != env_stack.rend(); ++it) {
                if (const auto found = it->find(name); found != it->end()) return found->second;
            }
            return std::nullopt;
        };
        auto merge_concept = [](ParamConcept a, ParamConcept b) -> ParamConcept {
            if (!a) return b;
            if (!b) return a;
            if (a->tp == b->tp && a->cdecl == b->cdecl) {
                a->is_mut = a->is_mut && b->is_mut;
                a->is_ref = a->is_ref || b->is_ref;
            }
            return a;
        };
        std::function<void(const Pattern&)> bind_pattern;
        bind_pattern = [&](const Pattern& pat) {
            if (pat.kind == Pattern::Kind::Binding && !pat.path.empty()) {
                env_stack.back()[pat.path] = std::nullopt;
            }
            for (const auto& f : pat.fields) bind_pattern(f.pattern);
        };
        auto bind_top_pattern = [&](const Pattern& pat, ParamConcept scrut, bool is_mut_binding) {
            if (pat.kind == Pattern::Kind::Binding && !pat.path.empty()) {
                if (scrut && is_mut_binding && !scrut->is_ref) {
                    scrut->is_mut = true;
                    scrut->is_ref = false;
                }
                env_stack.back()[pat.path] = scrut;
                return;
            }
            bind_pattern(pat);
        };
        std::vector<ParamConcept> loop_results;
        std::function<ParamConcept(const Expr&)> walk_e;
        std::function<ParamConcept(const std::vector<Statement>&)> walk_s;
        walk_e = [&](const Expr& e) -> ParamConcept {
            if (e.kind == Expr::Kind::Name) return lookup_concept(e.text);
            if (e.kind == Expr::Kind::Unary) {
                ParamConcept operand_c = std::nullopt;
                for (std::size_t i = 0; i < e.args.size(); ++i) {
                    ParamConcept ac = walk_e(e.args[i]);
                    if (i == 0) operand_c = ac;
                }
                if ((e.text == "&" || e.text == "&mut") && operand_c) {
                    operand_c->is_mut = (e.text == "&mut");
                    operand_c->is_ref = true;
                    return operand_c;
                }
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::Method && !e.args.empty()) {
                ParamConcept pit = walk_e(e.args[0]);
                for (std::size_t i = 1; i < e.args.size(); ++i) (void)walk_e(e.args[i]);
                if (pit) {
                    const std::string& tp_name = pit->tp;
                    const ConceptDecl& cdecl = *pit->cdecl;
                    if (e.text == "clone") {
                        pit->is_mut = false;
                        pit->is_ref = false;
                        return pit;
                    }
                    const auto mit = std::ranges::find_if(cdecl.methods,
                                                          [&](const ConceptMethod& m) { return m.name == e.text; });
                    if (mit == cdecl.methods.end()) {
                        fail(e.pos, "E_TYPE",
                             "method `." + e.text + "()` is not declared on concept `" + cdecl.name +
                                 "` for type parameter `" + tp_name + "`");
                    }
                    if (mit->receiver.empty()) {
                        fail(e.pos, "E_TYPE",
                             "static concept method `" + cdecl.name + "::" + e.text +
                                 "` cannot be called with receiver syntax");
                    }
                    if (mit->receiver == "&mut self" && !pit->is_mut) {
                        fail(e.pos, "E_TYPE",
                             "concept method `" + cdecl.name + "::" + e.text +
                                 "` requires `&mut self`, but receiver is not mutably borrowed");
                    }
                    if (mit->receiver == "self" && pit->is_ref) {
                        fail(e.pos, "E_TYPE",
                             "concept method `" + cdecl.name + "::" + e.text +
                                 "` takes `self` by value and cannot be called on a borrowed reference");
                    }
                    if (e.args.size() - 1 != mit->params.size()) {
                        fail(e.pos, "E_TYPE",
                             "concept method `" + cdecl.name + "::" + e.text + "` expects " +
                                 std::to_string(mit->params.size()) + " argument(s), got " +
                                 std::to_string(e.args.size() - 1));
                    }
                }
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::Field && !e.args.empty()) {
                const ParamConcept pit = walk_e(e.args[0]);
                for (std::size_t i = 1; i < e.args.size(); ++i) (void)walk_e(e.args[i]);
                if (pit) {
                    fail(e.pos, "E_TYPE",
                         "cannot access field `." + e.text + "` on concept-bounded type parameter `" +
                             pit->tp + "` (use methods declared on concept `" + pit->cdecl->name + "`)");
                }
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::Call) {
                std::vector<ParamConcept> arg_cs;
                arg_cs.reserve(e.args.size());
                for (const auto& arg : e.args) arg_cs.push_back(walk_e(arg));
                if (!e.body.empty()) {
                    env_stack.emplace_back();
                    for (const auto& p : e.params) env_stack.back()[p.name] = std::nullopt;
                    (void)walk_s(e.body);
                    env_stack.pop_back();
                }
                if (!arg_cs.empty()) {
                    for (const Function& callee : program_.functions) {
                        if (callee.name != e.text || !callee.type_parameter) continue;
                        const bool ret_ref = callee.result.kind == TypeExpr::Kind::Ref;
                        const bool ret_mut = ret_ref && callee.result.is_mut;
                        const TypeExpr& ret_inner =
                            ret_ref && callee.result.inner ? *callee.result.inner : callee.result;
                        if (ret_inner.kind != TypeExpr::Kind::Named) continue;
                        const std::string& ret_tp = ret_inner.base;
                        const auto callee_tps = callee.all_type_parameters();
                        bool returns_tp = false;
                        for (const auto& ctp : callee_tps) {
                            if (ret_tp == ctp.name) { returns_tp = true; break; }
                        }
                        if (!returns_tp) continue;
                        for (std::size_t pi = 0; pi < callee.params.size() && pi < arg_cs.size(); ++pi) {
                            const TypeExpr& pt = callee.params[pi].type;
                            const TypeExpr& p_inner =
                                pt.kind == TypeExpr::Kind::Ref && pt.inner ? *pt.inner : pt;
                            if (p_inner.kind == TypeExpr::Kind::Named && p_inner.base == ret_tp && arg_cs[pi]) {
                                ParamConcept out = arg_cs[pi];
                                out->is_mut = ret_mut;
                                out->is_ref = ret_ref;
                                return out;
                            }
                        }
                    }
                }
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::If) {
                if (!e.args.empty()) (void)walk_e(e.args[0]);
                ParamConcept then_c = (e.args.size() >= 2) ? walk_e(e.args[1]) : std::nullopt;
                ParamConcept else_c = (e.args.size() >= 3) ? walk_e(e.args[2]) : std::nullopt;
                for (std::size_t i = 3; i < e.args.size(); ++i) (void)walk_e(e.args[i]);
                return merge_concept(then_c, else_c);
            }
            if ((e.kind == Expr::Kind::Match || e.kind == Expr::Kind::IfLet ||
                 e.kind == Expr::Kind::WhileLet || e.kind == Expr::Kind::For) &&
                !e.arms.empty()) {
                const bool is_loop_expr = (e.kind == Expr::Kind::WhileLet || e.kind == Expr::Kind::For);
                const ParamConcept scrut_c = !e.args.empty() ? walk_e(e.args[0]) : std::nullopt;
                if (is_loop_expr) loop_results.push_back(std::nullopt);
                ParamConcept result_c = std::nullopt;
                for (const auto& arm : e.arms) {
                    env_stack.emplace_back();
                    for (const auto& p : arm.patterns) {
                        if (e.kind == Expr::Kind::For) bind_pattern(p);
                        else bind_top_pattern(p, scrut_c, false);
                    }
                    if (arm.guard && *arm.guard < e.args.size()) (void)walk_e(e.args[*arm.guard]);
                    if (arm.value < e.args.size()) {
                        ParamConcept arm_c = walk_e(e.args[arm.value]);
                        if (!is_loop_expr) result_c = merge_concept(result_c, arm_c);
                    }
                    env_stack.pop_back();
                }
                if (is_loop_expr) {
                    loop_results.pop_back();
                    return std::nullopt;
                }
                return result_c;
            }
            if (e.kind == Expr::Kind::Block) {
                env_stack.emplace_back();
                for (const auto& p : e.params) env_stack.back()[p.name] = std::nullopt;
                ParamConcept res = walk_s(e.body);
                env_stack.pop_back();
                return res;
            }
            if (e.kind == Expr::Kind::Loop) {
                loop_results.push_back(std::nullopt);
                for (const auto& arg : e.args) (void)walk_e(arg);
                ParamConcept out = loop_results.back();
                loop_results.pop_back();
                return out;
            }
            if (e.kind == Expr::Kind::While) {
                loop_results.push_back(std::nullopt);
                for (const auto& arg : e.args) (void)walk_e(arg);
                loop_results.pop_back();
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::Break) {
                if (!e.args.empty()) {
                    ParamConcept bv = walk_e(e.args[0]);
                    if (!loop_results.empty()) loop_results.back() = merge_concept(loop_results.back(), bv);
                    for (std::size_t i = 1; i < e.args.size(); ++i) (void)walk_e(e.args[i]);
                }
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::Scope) {
                env_stack.emplace_back();
                if (!e.text.empty()) env_stack.back()[e.text] = std::nullopt;
                for (const auto& arg : e.args) (void)walk_e(arg);
                env_stack.pop_back();
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::Timeout) {
                if (!e.args.empty()) (void)walk_e(e.args[0]);
                env_stack.emplace_back();
                if (!e.text.empty()) env_stack.back()[e.text] = std::nullopt;
                for (std::size_t i = 1; i < e.args.size(); ++i) (void)walk_e(e.args[i]);
                env_stack.pop_back();
                return std::nullopt;
            }
            if (e.kind == Expr::Kind::Coalesce) {
                if (!e.args.empty()) (void)walk_e(e.args[0]);
                return (e.args.size() >= 2) ? walk_e(e.args[1]) : std::nullopt;
            }
            for (const auto& arg : e.args) (void)walk_e(arg);
            if (!e.body.empty()) {
                env_stack.emplace_back();
                for (const auto& p : e.params) env_stack.back()[p.name] = std::nullopt;
                (void)walk_s(e.body);
                env_stack.pop_back();
            }
            return std::nullopt;
        };
        walk_s = [&](const std::vector<Statement>& stmts) -> ParamConcept {
            ParamConcept tail_c = std::nullopt;
            for (const auto& st : stmts) {
                tail_c = std::nullopt;
                if (st.kind == Statement::Kind::Let && !st.name.empty()) {
                    ParamConcept propagated = std::nullopt;
                    for (std::size_t vi = 0; vi < st.values.size(); ++vi) {
                        ParamConcept vc = walk_e(st.values[vi]);
                        if (vi == 0) propagated = vc;
                    }
                    if (propagated && st.is_mutable && !propagated->is_ref) {
                        propagated->is_mut = true;
                        propagated->is_ref = false;
                    }
                    env_stack.back()[st.name] = propagated;
                } else if (st.kind == Statement::Kind::LetElse) {
                    ParamConcept scrut = std::nullopt;
                    for (std::size_t vi = 0; vi < st.values.size(); ++vi) {
                        ParamConcept vc = walk_e(st.values[vi]);
                        if (vi == 0) scrut = vc;
                    }
                    for (const auto& p : st.patterns) bind_top_pattern(p, scrut, st.is_mutable);
                } else if (st.kind == Statement::Kind::Tail) {
                    for (std::size_t vi = 0; vi < st.values.size(); ++vi) {
                        ParamConcept vc = walk_e(st.values[vi]);
                        if (vi == 0) tail_c = vc;
                    }
                } else {
                    for (const auto& v : st.values) (void)walk_e(v);
                }
                if (st.function) {
                    env_stack.emplace_back();
                    for (const auto& p : st.function->params) env_stack.back()[p.name] = std::nullopt;
                    (void)walk_s(st.function->body);
                    env_stack.pop_back();
                }
            }
            return tail_c;
        };
        (void)walk_s(fn.body);
    }
}

void Checker::collect_signature(const Function& fn) {
    const TestOnlyDeclScope test_scope(*this, fn.is_test || fn.is_test_only || test_only_locals_.contains(&fn));
    if (fn.type_parameter && fn.is_constexpr)
        fail(fn.pos, "E_TYPE", "constexpr fn does not support type parameters");
    if (fn.type_parameter && fn.is_test)
        fail(fn.pos, "E_TYPE", "#[test] functions cannot declare type parameters");
    if (fn.type_parameter) {
        for (const auto& tp : fn.all_type_parameters())
            check_reserved_type_parameter_name(tp, fn.associated_type.empty() ? "function" : "method");
    }
    Signature sig;
    std::map<std::string, Position> seen;
    for (const Parameter& param : fn.params) {
        const auto dup = seen.find(param.name);
        if (dup != seen.end()) {
            fail(param.pos, "E_NAME",
                 "parameter `" + param.name + "` of `" + fn.name +
                     "` is declared twice (first at " + position_text(dup->second) +
                     "); give each parameter a distinct name");
        }
        seen.emplace(param.name, param.pos);
        if (param.type.empty()) {
            fail(param.pos, "E_TYPE",
                 "parameter `" + param.name + "` of `" + fn.name + "` needs a type");
        }
        const TypeExpr& type = param.type;
        const bool receiver = param.name == "self" && fn.borrowed_receiver();
        Type t;
        if (!receiver && type.is_live_handle_borrow()) {
            if (fn.is_async) fail(type.pos, "E_TYPE", "a resource borrow requires a synchronous function");
            t = simple_type(*live_handle_type(type.inner->base));
        } else if (type.is_shared_cell_ref()) {
            if (fn.is_async) fail(type.pos, "E_TYPE", "a shared Cell parameter requires a synchronous function");
            t = cell_reference_type(type);
        } else if (!receiver && type.is_slice()) {
            const bool exclusive = type.is_mutable_slice();
            if (fn.is_async && exclusive)
                fail(type.pos, "E_BORROW", "a mutable `&mut [T]` slice parameter requires a synchronous function");
            t = resolve_type(type);
        } else if (receiver || (type.kind == TypeExpr::Kind::Ref && !type.is_str_ref())) {
            const bool exclusive = (receiver && fn.mutable_receiver()) ||
                                   (!receiver && type.kind == TypeExpr::Kind::Ref && type.is_mut);
            if (fn.is_async && exclusive && !receiver)
                fail(type.pos, "E_BORROW", "a mutable &mut parameter requires a synchronous function");
            if (receiver) {
                Type inner = type.kind == TypeExpr::Kind::Ref && type.inner
                    ? resolve_type(*type.inner, type.pos)
                    : resolve_type(type);
                if (inner.kind != Kind::Struct || is_enum(inner)) {
                    fail(type.pos, "E_TYPE",
                         exclusive ? "a mutable &mut parameter needs a named struct type"
                                   : "a shared structure parameter needs a named struct type");
                }
                t = ref_type(std::move(inner), exclusive ? Mutability::Mutable : Mutability::Shared);
            } else {
                t = resolve_ref_target_type(type, type.pos, exclusive);
            }
        } else {
            t = resolve_type(type);
        }
        if (leaf_type(t).kind == Kind::Closure) {
            if (!fn.type_bound ||
                !(type.kind == TypeExpr::Kind::Named && type.base == fn.type_parameter->name) ||
                t.kind != Kind::Closure)
                fail(type.pos, "E_TYPE", "a Fn callback may only be a direct parameter of a bounded method");
            t = ref_type(std::move(t), Mutability::Shared);
        }
        if (t.kind == Kind::Void) {
            fail(param.type.pos, "E_TYPE",
                 "parameter `" + param.name + "` of `" + fn.name +
                     "` cannot have type void; use a value type such as f64 or str");
        }
        sig.params.push_back(std::move(t));
    }
    if (fn.result.kind == TypeExpr::Kind::Generic && fn.result.base == "Result" &&
        fn.result.args.size() == 1 && fn.result.args[0].kind == TypeExpr::Kind::Named &&
        fn.result.args[0].base == "_") {
        std::vector<std::pair<std::string, std::vector<Type>>> variants{{"Ok", {}}, {"Err", {checked_error_type()}}};
        auto result = analysis_.inferred_results.try_emplace(&fn, "Result<_>", std::move(variants),
                                                            ResultMeta::Mode::Inferred).first;
        sig.result = struct_type(result->second.info);
    } else if (fn.result.is_slice()) {
        if (fn.result.is_mutable_slice()) {
            fail(fn.result.pos, "E_BORROW",
                 "returning a mutable slice `&mut [T]` is not supported; return `&[T]` or pass `&mut [T]` as a parameter");
        }
        if (fn.is_async) {
            fail(fn.result.pos, "E_BORROW", "an async function cannot return a borrowed slice `&[T]`");
        }
        if (std::ranges::none_of(sig.params, [](const Type& p) { return p.is_borrowed_value(); })) {
            fail(fn.result.pos, "E_BORROW",
                 "returning a borrowed slice `&[T]` requires at least one borrowed parameter");
        }
        sig.result = resolve_type(fn.result);
    } else if (fn.result.kind == TypeExpr::Kind::Ref && !fn.result.is_str_ref() &&
               !fn.result.is_shared_cell_ref()) {
        const bool want_mut = fn.result.is_mut;
        const bool has_shared_param = std::ranges::any_of(sig.params, [](const Type& p) { return p.is_borrowed_value(); });
        const bool has_mut_param = std::ranges::any_of(sig.params, [](const Type& p) { return p.is_exclusive_borrow(); });
        if (fn.is_async && has_shared_param) {
            fail(fn.result.pos, "E_BORROW", "an async function cannot return a borrowed reference");
        }
        if (!fn.is_async && ((want_mut && has_mut_param) || (!want_mut && has_shared_param))) {
            sig.result = resolve_ref_target_type(fn.result, fn.result.pos, want_mut);
            if (sig.result.referent().kind == Kind::Secret) {
                fail(fn.result.pos, "E_PHI",
                     "cannot return a borrowed `" + type_text(sig.result) + "` reference [CL-43]");
            }
        } else if (!fn.is_async && want_mut && has_shared_param) {
            fail(fn.result.pos, "E_BORROW",
                 "returning a mutable `&mut` reference requires at least one mutable `&mut` parameter");
        } else {
            sig.result = resolve_type(fn.result);
        }
    } else {
        sig.result = resolve_type(fn.result);
        if (leaf_type(sig.result).kind == Kind::Closure)
            fail(fn.result.pos, "E_TYPE", "a Fn callback cannot be returned from a method");
    }
    if (fn.is_constexpr) {
        if (fn.type_parameter)
            fail(fn.pos, "E_TYPE", "constexpr fn does not support type parameters");
        if (!fn.contracts.empty() || !fn.defaults.empty())
            fail(fn.pos, "E_TYPE", "constexpr fn does not support contracts or default arguments");
        if (!fn.omitted_body && !constexpr_scalar(sig.result))
            fail(fn.result.pos, "E_TYPE", "constexpr fn requires a scalar result");
        for (std::size_t i = 0; i < sig.params.size(); ++i)
            if (!constexpr_scalar(sig.params[i]))
                fail(fn.params[i].type.pos, "E_TYPE", "constexpr fn requires scalar parameters");
    }
    if (fn.is_test && (fn.type_parameter || !sig.params.empty() || is_i32_quantity(sig.result) ||
                       (sig.result.kind != Kind::Void && sig.result.kind != Kind::Int32)))
        fail(fn.pos, "E_TYPE",
             fn.type_parameter ? "#[test] functions cannot declare type parameters"
                               : "#[test] functions must take no parameters and return void or i32");
    for (Type& param_ty : sig.params) param_ty.type_id = analysis_.types.intern_type(param_ty);
    sig.result.type_id = analysis_.types.intern_type(sig.result);
    analysis_.signatures.emplace(&fn, std::move(sig));
}

void Checker::declare_local_function(const Function& fn, LocalFunctions& names) try {
    if (current_function_->parameter_default || in_cell_)
        fail(fn.pos, "E_TYPE", "a local function declaration needs a function body");
    if (fn.omitted_body && !doc_omissions_)
        fail(*fn.omitted_body, "E_SYNTAX", "an omitted function body is only allowed during documentation checks");
    if (fn.name == "assert") fail(fn.pos, "E_NAME", "`assert` is a built-in function; choose another name");
    if (!names.locals.emplace(fn.name, &fn).second)
        fail(fn.pos, "E_NAME", "function `" + fn.name + "` is declared twice in this block");
    if (in_test_only_function()) test_only_locals_.insert(&fn);
    if (analysis_.signatures.contains(&fn)) return;
    collect_signature(fn);
    analysis_.local_functions.push_back(&fn);
    check_parameter_defaults(fn);
    if (analysis_.inferred_results.contains(&fn)) {
        infer_result(fn, fn.result.pos);
        return;
    }
    try { check_function_body(fn); }
    catch (const Diagnostic& diagnostic) {
        // 확인한 서명만 남기고 다음 문장을 검사한다. 인자 기본식·추론 실패나 다른 파일의
        // 오류로는 여기서 복구하지 않는다.
        if (prefix_diagnostics_.size() >= local_body_recovery_limit_ ||
            diagnostic_origin_ != &fn || diagnostic.pos.file != fn.pos.file) throw;
        prefix_diagnostics_.push_back(diagnostic);
        sort_body_diagnostics_ = true;
        diagnostic_origin_ = nullptr;
    }
} catch (const Diagnostic&) {
    remember_diagnostic_origin(fn);
    throw;
}

void Checker::check_main() {
    const auto it = analysis_.functions.find("main");
    if (it == analysis_.functions.end()) {
        fail(Position{}, "E_NAME",
             "the program has no entry point; add `fn main() { ... }`");
    }
    const Function& fn = *it->second;
    if (fn.is_test_only) {
        fail(fn.pos, "E_PROFILE", "`main` cannot be marked #[test_only]");
    }
    if (fn.type_parameter) {
        fail(fn.pos, "E_TYPE",
             "`main` cannot declare type parameters; declare it as `fn main()`");
    }
    const Signature& sig = analysis_.signatures.at(&fn);
    if (!fn.params.empty()) {
        fail(fn.pos, "E_TYPE",
             "`main` must take no parameters but declares " + plural_arguments(fn.params.size()) +
                 "; declare it as `fn main()`");
    }
    if (is_i32_quantity(sig.result) ||
        (sig.result.kind != Kind::Void && sig.result.kind != Kind::Int32 && !is_main_result(sig.result))) {
        fail(fn.result.pos, "E_TYPE",
             "`main` must return void, i32 or Result<void> with the built-in Error type, got " + type_text(sig.result));
    }
    analysis_.main = &fn;
}

void Checker::check_default(const Function& value, const Function& owner, std::size_t slot, Position at) try {
    if (checking_defaults_.contains(&value))
        fail(at, "E_TYPE", "cyclic evaluation of " + value.name + "; supply an explicit argument in the default expression");
    if (analysis_.signatures.contains(&value)) return;
    const Type expected = analysis_.signatures.at(&owner).params[slot];
    if (expected.is_cell_ref() || expected.is_borrowed_value() || owner.params[slot].type.is_live_handle_borrow())
        fail(value.pos, "E_TYPE", "a borrowed parameter cannot have a default argument");
    analysis_.signatures.emplace(&value, Signature{{}, expected});
    checking_defaults_.insert(&value);
    const TestOnlyDeclScope test_scope(
        *this, owner.is_test || owner.is_test_only || test_only_locals_.contains(&owner));
    const FunctionBodyContext boundary(*this, value, false, owner.local);
    InferScope infer_scope(*this);
    const Expr& expression = value.default_expression();
    const Type raw_actual = check_expected(expression, Scope{}, expected);
    require_signature_type(expected, raw_actual, expression.pos, value.name);
    finalize_inference();
    const Type actual = resolve_type_vars(raw_actual);
    if (actual.kind == Kind::Number) {
        using K = Expr::Kind;
        const Expr& magnitude = expression.kind == K::Unary && expression.text == "-" ? expression.args.front() : expression;
        if (magnitude.kind == K::Number && !std::isfinite(analysis_.exprs.at(&magnitude).number))
            fail(expression.pos, "E_TYPE", value.name + " must be a finite f64");
    }
    if (uses_owned_ || !analysis_.structures.empty())
        check_moves(value, move_queries());
    checking_defaults_.erase(&value);
} catch (const Diagnostic&) {
    remember_diagnostic_origin(value);
    throw;
}

void Checker::check_function_body(const Function& fn) {
    if (fn.is_constexpr && !fn.omitted_body) {
        check_constant_call(fn, fn.pos);
        return;
    }
    if (!analysis_.signatures.at(&fn).result.is_text()) {
        check_body(fn);
        return;
    }
    if (!text_bodies_.try_emplace(&fn, false).second) return;
    check_body(fn);
    text_bodies_.at(&fn) = !fn.omitted_body;
}

void Checker::check_body(const Function& fn) try {
    const TestOnlyDeclScope test_scope(*this, fn.is_test || fn.is_test_only || test_only_locals_.contains(&fn));
    const FunctionBodyContext boundary(*this, fn);
    InferScope infer_scope(*this);
    const Signature& sig = analysis_.signatures.at(&fn);
    const Type* self_param_val = !sig.params.empty() ? &sig.params[0].referent() : nullptr;
    if (&fn != probe_body_ && fn.params.size() == 1 && !fn.associated_type.empty() &&
        (fn.name == fn.associated_type + "::clone" || fn.name.starts_with(fn.associated_type + "::clone::<")) &&
        self_param_val && self_param_val->kind == Kind::Struct && self_param_val->structure &&
        self_param_val->structure->decl) {
        const StructInfo& st = *self_param_val->structure;
        const bool is_derived_clone = std::ranges::any_of(st.decl->derives, [&](const FieldName& derive) {
            return derive.name == "Clone" && derive.pos == fn.pos;
        });
        if (is_derived_clone) {
            for (std::size_t i = 0; i < st.fields.size() && i < st.decl->fields.size(); ++i) {
                const Type& field_type = st.fields[i];
                if (contains_secret(field_type)) {
                    fail(st.decl->fields[i].pos, "E_PHI",
                         "cannot derive `Clone` for field `" + st.decl->fields[i].name +
                             "` of type `" + type_text(field_type) +
                             "`; Secret<T> is non-cloneable [CL-43]");
                }
                const bool is_tuple_field =
                    field_type.kind == Kind::Struct && field_type.structure && field_type.structure->is_tuple();
                if ((field_type.kind == Kind::Array || is_tuple_field) && is_owned(field_type)) {
                    fail(st.decl->fields[i].pos, "E_MOVE",
                         "cannot derive `Clone` for non-Copy " +
                             std::string(field_type.kind == Kind::Array ? "array" : "tuple") + " field `" +
                             st.decl->fields[i].name + "` of type `" + type_text(field_type) +
                             "`; use `Vec<...>` or implement `.clone()` manually");
                }
            }
        }
    }
    uses_owned_ = std::ranges::any_of(sig.params, [](const Type& type) {
        return is_owned(type) || type.is_borrowed_value();
    });
    Scope scope;
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
        Type parameter = sig.params[i];
        if (fn.params[i].type.name == "&str")
            parameter.text_loans.push_back({TextLoan::Origin::Parameter, i, fn.params[i].pos, fn.params[i].name});
        const bool is_borrowed_param = parameter.is_borrowed_value();
        parameter.type_id = analysis_.types.intern_type(parameter);
        auto& bound_param = scope.locals.emplace(fn.params[i].name, BindingType(std::move(parameter), false, fn.params[i].pos)).first->second;
        bound_param.param_borrow = is_borrowed_param;
        if (!fn.name.starts_with('~') && !sig.params[i].is_borrowed_value())
            note_drops(sig.params[i], fn.params[i].pos);
    }
    const bool inferred = analysis_.inferred_results.contains(&fn);
    const auto predicate = [&](const Contract& clause, const Scope& parameters) {
        Scope predicate_scope{&parameters, {}};
        if (!clause.binding.empty()) predicate_scope.locals.emplace(clause.binding, sig.result);
        check_predicate(clause.predicate, predicate_scope);
    };
    for (const Contract& clause : fn.contracts)
        if (!inferred || clause.kind == Contract::Kind::Pre) predicate(clause, scope);
    if (!fn.contracts.empty()) finalize_inference();
    if (fn.omitted_body) {
        if (inferred)
            fail(fn.result.pos, "E_TYPE", "an omitted function body requires an explicit result type");
    } else {
        std::optional<Scope> post_scope;
        if (inferred && !fn.contracts.empty()) post_scope = scope;
        std::size_t checked_prefix = 0;
        Type result;
        const bool probing = &fn == probe_body_;
        if (probing) probe_phase_ = ProbePhase::Statements;
        try {
            result = check_statements(fn.body, scope, true, &sig.result, &checked_prefix);
        } catch (const Diagnostic&) {
            if (probing) probe_statement_ = checked_prefix;
            // 뒤 문장의 오류도 보존한다. 완전히 검사된 앞 문장에는 기존 이동 규칙을 적용한다.
            if (checked_prefix && (uses_owned_ || !analysis_.structures.empty())) {
                try { check_moves(fn, move_queries(), checked_prefix); }
                catch (const Diagnostic& earlier) { prefix_diagnostics_.insert(prefix_diagnostics_.begin(), earlier); }
            }
            throw;
        }
        if (probing) probe_phase_ = ProbePhase::AfterStatements;
        if (inferred && result.kind == Kind::Void && unresolved_result(sig.result)) finish_result(void_type(), fn.result.pos);
        if (unresolved_result(sig.result))
            fail(fn.result.pos, "E_TYPE", "cannot infer the success type of `Result<_>`; return an Ok value or write an explicit result type");
        if (result.kind == Kind::Void && sig.result.kind != Kind::Void &&
            !is_unit_result(sig.result)) {
            fail(fn.pos, "E_TYPE",
                 "`" + fn.name + "` must return " + type_text(sig.result) +
                     " but can reach the end without a value; add `return value;` or a final expression");
        }
        if (post_scope) for (const Contract& clause : fn.contracts)
            if (clause.kind == Contract::Kind::Post) predicate(clause, *post_scope);
        finalize_inference();
    }
    if (&fn == probe_body_) probe_phase_ = ProbePhase::Moves;
    if (uses_owned_ || !analysis_.structures.empty()) {
        check_moves(fn, move_queries());
    }
} catch (const Diagnostic&) {
    remember_diagnostic_origin(fn);
    throw;
}

Checker::ResultShadowing Checker::result_shadowing(const Scope& scope, Position at) const {
    const auto visible = [&](const std::string& name) {
        const auto* selected = modules::selected_member(program_.modules, at.file, name);
        return scope.find(name) || (local_functions_ && local_functions_->find(name)) ||
            (selected && selected->kind == LinkedExport::Kind::Function) ||
            analysis_.functions.contains(scoped_name(at.file, name));
    };
    const bool qualified_module = linked_import("Result", at).has_value() || unloaded_import("Result");
    const StructInfo* owner = nullptr;
    if (!local_types_ || !local_types_->find("Result")) {
        const auto local = analysis_.structures.find(scoped_name(at.file, "Result"));
        owner = local == analysis_.structures.end() ? selected_type("Result", at) : &local->second;
    }
    const auto qualified = [&](const std::string& name) {
        return owner && (owner->decl->variants ||
            analysis_.functions.contains(scoped_name(owner->decl->pos.file, owner->decl->name + "::" + name)));
    };
    return {visible("Ok"), visible("Err"), qualified_module, qualified("Ok"), qualified("Err")};
}

bool Checker::needs_result_context(const Expr& expression, ResultShadowing shadowing) {
    using K = Expr::Kind;
    if (expression.kind == K::Call) {
        if (expression.closure_invocation) return false;
        const std::string name = compact(expression.text);
        return ((name == "Result::Ok" || name == "Result::Err") && !shadowing.hides_qualified(name)) ||
            (bare_result_variant(name) && !shadowing.hides(name));
    }
    if (expression.kind == K::Block) {
        if (expression.body.empty() || expression.body.back().kind != Statement::Kind::Tail) return false;
        for (const Statement& statement : expression.body) {
            if (statement.kind == Statement::Kind::Let) shadowing.bind(statement.name);
            if (statement.kind == Statement::Kind::LocalFunction) shadowing.bind(statement.function->name);
            if (statement.kind == Statement::Kind::LetElse) shadowing.bind(statement.patterns.front());
            if (statement.kind == Statement::Kind::LocalStructure && statement.name == "Result")
                shadowing.qualified_ok = shadowing.qualified_err = false;
        }
        return needs_result_context(single_value(expression.body.back()), shadowing);
    }
    if (expression.kind == K::If)
        return expression.args.size() == 3 && needs_result_context(expression.args[1], shadowing) &&
            needs_result_context(expression.args[2], shadowing);
    if (expression.kind == K::Match || expression.kind == K::IfLet)
        return !expression.implicit_else && !expression.arms.empty() &&
            std::ranges::all_of(expression.arms, [&](const MatchArm& arm) {
                ResultShadowing inside = shadowing;
                inside.bind(arm.patterns.front());
                return needs_result_context(expression.args[arm.value], inside);
            });
    return false;
}

void Checker::finish_result(const Type& success, Position pos) {
    auto& result = analysis_.inferred_results.at(current_function_);
    const auto& leaf = leaf_type(success);
    if (leaf.kind == Kind::Closure || leaf.kind == Kind::TaskScope || leaf.is_borrowed())
        fail(pos, "E_TYPE", "cannot return " + type_text(success) + " as a Result success value");
    if (success.kind != Kind::Void) {
        const int depth = success.rank + 2 + (leaf.kind == Kind::Struct ? leaf.structure->depth : 0);
        if (depth > max_array_rank) fail(pos, "E_TYPE", "Result success value is nested too deeply");
        result.info.depth = std::max(result.info.depth, depth);
        result.info.protected_fields |= is_protected(success);
        if (const auto* drops = destructors_of(success))
            result.info.destructors.insert(result.info.destructors.end(), drops->begin(), drops->end());
        auto& ok = result.decl.variants->front();
        ok.form = VariantForm::Tuple;
        ok.fields.resize(1);
        ok.fields.front().pos = pos;
        result.info.variants.front().fields.push_back(success);
    }
    const Type& error = result.info.variants.back().fields.front();
    result.decl.name = "Result<" + type_text(success) +
        (error.structure == checked_error_type().structure ? "" : ", " + type_text(error)) + ">";
    result.info.meta = ResultMeta{ResultMeta::Mode::Concrete};
}

void Checker::infer_result(const Function& fn, Position at) try {
    const TestOnlyDeclScope test_scope(*this, fn.is_test || fn.is_test_only || test_only_locals_.contains(&fn));
    auto [phase, added] = inference_.try_emplace(&fn, Inference::Checking);
    if (!added) {
        if (phase->second == Inference::Failed) fail(at, "E_TYPE", "cannot use the invalid inferred result of `" + fn.name + "`");
        if (phase->second == Inference::Checking && unresolved_result(analysis_.signatures.at(&fn).result))
            fail(at, "E_TYPE", "recursive result inference for `" + fn.name + "` requires an explicit result type");
        return;
    }
    try { check_body(fn); }
    catch (const Diagnostic&) { inference_.at(&fn) = Inference::Failed; throw; }
    inference_.at(&fn) = Inference::Complete;
} catch (const Diagnostic&) {
    remember_diagnostic_origin(fn);
    throw;
}

void Checker::check_effects(const Effects* loaded_effects) {
    if (restricted_calls_.empty() && supervised_children_.empty()) return;
    const bool reuse = loaded_effects && !uses_frozen_defaults_ && !has_cell_specializations_;
    const auto checked = reuse ? Effects{} : module_effects(loaded_effects);
    const auto& effects = reuse ? *loaded_effects : checked;
    // 문서에서 생략한 본문은 서명으로 호출을 검사할 수 있지만, 순수하다는 근거는 없다.
    // 호출 그래프로 미확인 효과를 전파해 술어와 CPU 작업에서 간접 호출도 검사한다.
    FunctionSet omitted_bodies;
    if (doc_omissions_) {
        for (const Function& fn : program_.functions)
            if (fn.omitted_body) omitted_bodies.insert(&fn);
        for (const Function* fn : analysis_.local_functions)
            if (fn->omitted_body) omitted_bodies.insert(fn);
    }
    const auto unknown_effects = reaching_callers(callers_, omitted_bodies);
    const auto check_restricted_call = [&](const RestrictedCall& entry) {
        const auto& [pos, callee, context, name] = entry;
        const bool is_phi_clone = std::string_view(context) == "Phi.clone";
        const std::string target = std::string(context) + " calls `" + (name.empty() ? callee->name : name) + "`";
        const std::string who = target + ", which can ";
        if (effects.live_io.contains(callee))
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "perform binary I/O [CL-72]" : "perform binary I/O"));
        if (std::string_view(context) == "REPL call") return;
        if (effects.output.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "write output [CL-72]" : "write output"));
        }
        if (effects.input.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "read input [CL-72]" : "read input"));
        }
        if (effects.cell_writes.contains(callee))
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "modify a Cell [CL-72]" : "modify a Cell"));
        if (effects.tasks.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "run tasks, create channels, access atomics or read the clock [CL-72]"
                                     : "run tasks, create channels, access atomics or read the clock"));
        }
        if (effects.ffi.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "call extern \"C\" FFI [CL-72]" : "call extern \"C\" FFI"));
        }
        if (effects.phi_reveals.contains(callee)) {
            fail(pos, (std::string_view(context) == "Phi.map closure" || is_phi_clone) ? "E_PHI" : "E_TYPE",
                 who + "reveal PHI [CL-72]");
        }
        if ((std::string_view(context) == "Phi.map closure" || is_phi_clone) && effects.assertions.contains(callee)) {
            fail(pos, "E_PHI", who + "invoke `assert` [CL-72]");
        }
        if (effects.debug_hooks.contains(callee)) {
            fail(pos, (std::string_view(context) == "Phi.map closure" || is_phi_clone) ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "invoke dev instrumentation [CL-72]" : "invoke dev instrumentation"));
        }
        if (effects.unsafe_blocks.contains(callee)) {
            fail(pos, (std::string_view(context) == "Phi.map closure" || is_phi_clone) ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "execute an unsafe block [CL-72]" : "execute an unsafe block"));
        }
        if (unknown_effects.contains(callee))
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 target + ", whose effects cannot be verified because a function body is omitted" +
                     (is_phi_clone ? " [CL-72]" : ""));
    };
    for (const auto& entry : restricted_calls_) {
        if (std::string_view(entry.context) == "Phi.clone") check_restricted_call(entry);
    }
    for (const auto& entry : restricted_calls_) {
        if (std::string_view(entry.context) != "Phi.clone") check_restricted_call(entry);
    }
    for (const auto& [pos, callee, name] : supervised_children_) {
        if (effects.phi_maps.contains(callee)) {
            fail(pos, "E_PHI",
                 "supervised task or failure handler `" + name + "` cannot call `Phi.map` [CL-72]");
        }
    }
}

bool Checker::is_param_borrowed_slice_origin(const Expr& expr, const Scope& scope,
                                             std::string* local_name) const {
    const auto it = analysis_.exprs.find(&expr);
    if (it != analysis_.exprs.end() && it->second.param_borrow) return true;
    const Expr* cur = &expr;
    if (cur->kind == Expr::Kind::Unary && (cur->text == "&" || cur->text == "&mut") && !cur->args.empty()) {
        const Expr& inner = cur->args.front();
        cur = (inner.kind == Expr::Kind::Index && inner.args.size() == 2 &&
               inner.args[1].kind == Expr::Kind::Range)
            ? &inner.args[0] : &inner;
    }
    const Expr& root = place_root(*cur);
    if (root.kind == Expr::Kind::Name) {
        if (const auto* b = scope.find(root.text); b && b->param_borrow) return true;
        if (local_name && local_name->empty()) *local_name = root.text;
    }
    return false;
}

void Checker::check_slice_return_origin(const Expr& expr, const Scope& scope) const {
    std::string local_name;
    if (!is_param_borrowed_slice_origin(expr, scope, &local_name)) {
        fail(expr.pos, "E_BORROW",
             "cannot return a slice borrowing local variable `" +
                 (local_name.empty() ? std::string("value") : local_name) + "`");
    }
}

void Checker::check_return(Position pos, const std::vector<Expr>& values, const Scope& scope) {
    const Function& fn = *current_function_;
    const Signature& sig = analysis_.signatures.at(&fn);
    if (fn.parameter_default) fail(pos, "E_TYPE", "return cannot leave a parameter default expression");
    if (in_cell_) fail(pos, "E_TYPE", "return requires a function");
    if (in_closure_ && !fn.owned_future_body && !fn.annotated_move_closure) fail(pos, "E_TYPE", fn.local
        ? "use a tail expression to return a closure result"
        : "use a tail expression to return a move closure result");
    if (in_contract_ && !in_phi_map_) fail(pos, "E_TYPE", "a contract predicate cannot return from its enclosing function");
    if (scope_depth_ > 0) {
        fail(pos, "E_TYPE",
             "`return` inside a `task::scope` or `task::timeout_at` body is not supported; "
             "let the body finish and return after the awaited scope");
    }
    if (values.empty()) {
        if (fn.owned_future_body && sig.result.kind == Kind::Never) {
            analysis_.signatures.at(&fn).result = void_type();
        } else if (sig.result.kind != Kind::Void) {
            fail(pos, "E_TYPE", "bare `return;` in `" + fn.name + "`, which must return " +
                 type_text(sig.result) + "; return a value of that type");
        }
    } else if (fn.owned_future_body) {
        check_future_return(values.front(), scope, false);
    } else {
        const Expr& expr = values.front();
        Type returned;
        if (sig.result.kind == Kind::Slice) {
            returned = check_expected(expr, scope, sig.result);
            if (returned.kind != Kind::Never) check_slice_return_origin(expr, scope);
        } else if (sig.result.is_borrowed_value() &&
                   (is_mut_borrow(expr) || cell_address(expr) || expr.kind == Expr::Kind::Name)) {
            returned = sig.result.is_exclusive_borrow() ? check_exclusive_structure_argument(expr, scope)
                                                        : check_shared_structure_argument(expr, scope);
            const Expr& place = (is_mut_borrow(expr) || cell_address(expr)) ? expr.args.front() : expr;
            const Expr& root = place_root(place);
            const auto* b = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
            if (!b || !b->param_borrow) {
                fail(expr.pos, "E_BORROW",
                     "cannot return a reference to local variable `" +
                         (root.kind == Expr::Kind::Name ? root.text : std::string("value")) + "`");
            }
        } else {
            returned = check_expected(expr, scope, sig.result);
        }
        require_function_result(fn, sig, returned, expr.pos);
    }
}

Type Checker::check_statements(const std::vector<Statement>& statements, Scope& scope,
                          bool function_body, const Type* expect,
                          std::size_t* checked_prefix) {
    LocalDeclarations type_scope(local_types_);
    LocalDeclarations function_scope(local_functions_);
    const Function& fn = *current_function_;
    const Signature& sig = analysis_.signatures.at(&fn);
    bool exits = false;
    Type tail = void_type();
    for (const Statement& st : statements) {
        if (st.plaintext_allow) {
            const auto& allow = *st.plaintext_allow;
            const auto trimmed_non_empty = [](std::string_view s) {
                return s.find_first_not_of(" \t\r\n") != std::string_view::npos;
            };
            if (!allow.has_risk || !trimmed_non_empty(allow.risk))
                fail(allow.pos, "E_TYPE", "#[allow(plaintext)] requires a non-empty risk = \"...\" control ID");
            if (!allow.has_phi ||
                (allow.phi != "plaintext-accepted" && allow.phi != "no-phi" && allow.phi != "review-export")) {
                fail(allow.pos, "E_PHI",
                     "#[allow(plaintext)] requires phi = \"plaintext-accepted\", \"no-phi\" or \"review-export\"");
            }
        }
        Type value;
        switch (st.kind) {
        case Statement::Kind::LocalStructure:
            declare_local_structure(st, type_scope.names);
            break;
        case Statement::Kind::LocalFunction:
            declare_local_function(*st.function, function_scope.names);
            break;
        case Statement::Kind::Let:
            value = check_let(st, scope);
            track_binding_use(st, scope, st.name);
            break;
        case Statement::Kind::LetElse:
            value = check_pattern_let(st, scope);
            if (const auto* name = whole_binding_pattern(st, value))
                track_binding_use(st, scope, name->path);
            break;
        case Statement::Kind::Expression:
            value = check_effect_statement(single_value(st), scope);
            break;
        case Statement::Kind::Return:
            check_return(st.pos, st.values, scope);
            value = simple_type(Kind::Never);
            break;
        case Statement::Kind::Tail: {
            const Expr& expr = single_value(st);
            if (function_body && fn.owned_future_body) {
                tail = check_future_return(expr, scope, true);
                break;
            }
            if (function_body && sig.result.kind == Kind::Slice) {
                tail = check_expected(expr, scope, sig.result);
                if (tail.kind != Kind::Never) check_slice_return_origin(expr, scope);
                require_function_result(fn, sig, tail, expr.pos);
                break;
            }
            if (function_body && sig.result.is_borrowed_value() &&
                (is_mut_borrow(expr) || cell_address(expr) || expr.kind == Expr::Kind::Name)) {
                tail = sig.result.is_exclusive_borrow() ? check_exclusive_structure_argument(expr, scope)
                                                        : check_shared_structure_argument(expr, scope);
                const Expr& place = (is_mut_borrow(expr) || cell_address(expr)) ? expr.args.front() : expr;
                const Expr& root = place_root(place);
                const auto* b = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
                if (!b || !b->param_borrow) {
                    fail(expr.pos, "E_BORROW",
                         "cannot return a reference to local variable `" +
                             (root.kind == Expr::Kind::Name ? root.text : std::string("value")) + "`");
                }
                require_function_result(fn, sig, tail, expr.pos);
                break;
            }
            tail = check_expr(expr, scope, expect);
            if (exits && expect && contains_infer_var(tail)) {
                (void)try_unify(*expect, tail, expr.pos);
            }
            if (function_body && !(tail.kind == Kind::Void && (is_unit_result(sig.result) || unresolved_result(sig.result))))
                require_function_result(fn, sig, tail, expr.pos);
            break;
        }
        }
        if (value.kind == Kind::Never) exits = true;
        if (checked_prefix) ++*checked_prefix;
    }
    for (const Statement& st : statements) check_binding_use(st, scope);
    return exits ? simple_type(Kind::Never) : tail;
}

void Checker::check_binding_use(const Statement& st, const Scope& scope) {
    const auto use = binding_uses_.find(&st);
    if (use == binding_uses_.end() || use->second != BindingUse::Unread) return;
    const bool patterned = st.kind == Statement::Kind::LetElse;
    const auto& name = patterned ? st.patterns.front().path : st.name;
    const auto pos = patterned ? st.patterns.front().pos : st.name_pos;
    const bool result = is_checked_result(scope.locals.at(name));
    const Diagnostic diagnostic{pos, "E_TYPE",
        std::string(result ? "unused Result" : "unused owned future") + " bound to `" + name +
        (result ? "`; handle it" : "`; await it") + " or bind it with `let _ =`", true};
    if (prefix_diagnostics_.size() >= local_body_recovery_limit_) throw diagnostic;
    prefix_diagnostics_.push_back(diagnostic);
    sort_body_diagnostics_ = true;
    use->second = BindingUse::Reported;
}

Type Checker::binding_type(const Statement& st, const Scope& scope) {
    const Expr& value = st.values.front();
    const std::string label = std::string(st.is_mutable ? "var " : "let ") + (st.name.empty() ? "pattern" : st.name);
    if (st.annotation.name.empty()) {
        const bool discard_call = explicit_discard(st) &&
                                  (value.kind == Expr::Kind::Call || value.kind == Expr::Kind::Method);
        const Expr* previous = std::exchange(discarded_call_, discard_call ? &value : nullptr);
        Type type;
        try { type = check_expr(value, scope); }
        catch (...) { discarded_call_ = previous; throw; }
        discarded_call_ = previous;
        if (type.kind == Kind::Void && !analysis_.exprs.at(&value).discarded_async_call)
            fail(value.pos, "E_TYPE", "`" + label + "` cannot bind a void value; the expression produces no result");
        return resolve_type_vars(type);
    }
    Type bound = resolve_type(st.annotation);
    if (bound.kind == Kind::Void)
        fail(st.annotation.pos, "E_TYPE", "`" + label + "` cannot be annotated as void; use a value type");
    const Type actual = check_expected(value, scope, bound);
    require_assignable(bound, actual, value.pos, label);
    const Type resolved = resolve_type_vars(actual);
    return resolve_type_vars(bound.kind == Kind::Array || bound.is_text() || st.is_mutable
        ? join_types(bound, resolved) : bound);
}

void Checker::borrow_vector_element(Type& type, const FieldName& binding, std::size_t level) {
    const Kind leaf = leaf_type(type).kind;
    if (leaf == Kind::Channel || leaf == Kind::Atomic)
        fail(binding.pos, "E_BORROW", "a shared Vec element cannot expose a mutable shared handle");
    if (type.owned_text) {
        type = string_view_type();
        type.text_loans.push_back({TextLoan::Origin::Local, level, binding.pos, binding.name});
    } else if (is_owned(type)) {
        type = with_borrow(std::move(type), Mutability::Shared);
    }
}

Type Checker::check_cell_reference(const Expr& e, const Scope& scope) {
    if (in_cell_) fail(e.pos, "E_TYPE", "shared Cell references are not supported at the prompt");
    if (cell_alias(e, scope)) return check_name(e, scope);
    if (!cell_address(e)) fail(e.pos, "E_TYPE", "expected &owner or the name of a shared Cell reference");
    const Expr& owner = e.args.front();
    if (owner.kind == Expr::Kind::Name) capture_contextual_none(owner, scope);
    const auto* binding = owner.kind == Expr::Kind::Name ? scope.find(owner.text) : nullptr;
    if (!binding || (binding->kind != Kind::Cell && !binding->captured_cell))
        fail(owner.pos, "E_TYPE", "a shared Cell reference needs a named Cell<i32> owner");
    check_name(owner, scope);
    return record(e, cell_ref_type(cell_element(*binding)));
}

Type Checker::check_reborrow_chain(const Expr& borrow_expr, const Expr& deref_operand, const Scope& scope, bool is_mut) {
    std::vector<const Expr*> stars;
    const Expr* base = &deref_operand;
    while (base->kind == Expr::Kind::Unary && compact(base->text) == "*") {
        stars.push_back(base);
        base = &base->args.front();
    }
    std::reverse(stars.begin(), stars.end());
    Type cur = base->kind == Expr::Kind::Name && shared_structure_place(*base, scope)
        ? check_name(*base, scope, true)
        : check_expr(*base, scope);
    if (cur.kind == Kind::Never) {
        for (const Expr* star : stars) record(*star, cur);
        return record(borrow_expr, cur);
    }
    const Expr& root = place_root(*base);
    const auto* ib = place_binding(*base, scope);
    bool saw_shared_ref = false;
    const bool base_box_immutable = !cur.is_ref() && is_box(cur) &&
                                    (!ib || !(ib->is_mutable || ib->is_exclusive_borrow()));
    for (const Expr* star : stars) {
        if (cur.is_ref() && cur.is_borrowed_value()) {
            if (!cur.is_exclusive_borrow()) saw_shared_ref = true;
            cur = strip_borrow(cur);
        } else if (!cur.is_ref() && is_box(cur)) {
            cur = box_payload(cur);
        } else {
            fail(star->pos, "E_TYPE",
                 "cannot reborrow non-reference type `" + display_type(cur) + "`");
        }
        record(*star, cur);
    }
    if (is_mut && saw_shared_ref) {
        fail(borrow_expr.pos, "E_BORROW", "cannot mutably borrow through a shared `&` reference");
    }
    if (is_mut && base_box_immutable) {
        fail(borrow_expr.pos, "E_BORROW", "cannot mutably borrow through an immutable `Box`");
    }
    if (is_mut && in_contract_ && root.kind == Expr::Kind::Name) {
        if (const auto* rb = scope.find(root.text); rb && predicate_outer_->find(root.text) == rb) {
            fail(borrow_expr.pos, "E_TYPE",
                 "a contract or assert predicate cannot mutably borrow an enclosing binding");
        }
    }
    if (is_mut && cur.kind == Kind::Secret) {
        fail(borrow_expr.pos, "E_PHI",
             "cannot form a mutable `&mut " + type_text(cur) + "` reference [CL-43]");
    }
    if (cur.kind == Kind::Void || cur.kind == Kind::Never || cur.kind == Kind::TaskScope ||
        cur.kind == Kind::Closure || is_sync_guard(cur) || (is_mut && cur.kind == Kind::PatientId)) {
        fail(borrow_expr.pos, "E_TYPE",
             "cannot form a " + std::string(is_mut ? "mutable" : "shared") +
                 " reference to `" + type_text(cur) + "`");
    }
    ExprInfo info;
    info.type = ref_type(std::move(cur), is_mut ? Mutability::Mutable : Mutability::Shared);
    info.is_reborrow = true;
    info.param_borrow = ib && ib->param_borrow;
    return record(borrow_expr, std::move(info));
}

Type Checker::check_shared_structure_argument(const Expr& e, const Scope& scope) {
    if (e.kind == Expr::Kind::Name) {
        Type type = check_name(e, scope, true);
        if (type.is_ref() || type.is_slice()) type = with_borrow(std::move(type), Mutability::Shared);
        return type;
    }
    if (!cell_address(e))
        fail(e.pos, "E_BORROW", "a shared structure argument needs &owner or a shared parameter name");
    const auto& owner = e.args.front();
    if (owner.kind == Expr::Kind::Unary && compact(owner.text) == "*") {
        return check_reborrow_chain(e, owner, scope, false);
    }
    const Expr& root = place_root(owner);
    if (root.kind != Expr::Kind::Name)
        fail(e.pos, "E_BORROW", "a shared structure argument needs &owner, a field of &owner or a shared parameter name");
    Type type = owner.kind == Expr::Kind::Name ? check_name(owner, scope, true) : check_expr(owner, scope);
    if (owner.kind == Expr::Kind::Name && type.is_borrowed_value() && !type.is_exclusive_borrow())
        fail(e.pos, "E_BORROW", "pass an already shared structure parameter by name");
    const Type& val = type.referent();
    if (val.is_borrowed() || val.kind == Kind::Void || val.kind == Kind::Never ||
        val.kind == Kind::TaskScope || val.kind == Kind::Closure || is_sync_guard(val))
        fail(owner.pos, "E_TYPE", "cannot form a shared reference to `" + type_text(val) + "`");
    return record(e, with_borrow(std::move(type), Mutability::Shared));
}

Type Checker::check_exclusive_structure_argument(const Expr& e, const Scope& scope) {
    if (e.kind == Expr::Kind::Name) {
        Type type = check_name(e, scope, true);
        if (!type.is_exclusive_borrow())
            fail(e.pos, "E_BORROW", "a mutable &mut argument needs `&mut owner` or an `&mut` parameter");
        analysis_.exprs.at(&e).forwards_mutable_borrow = true;
        return type;
    }
    if (!is_mut_borrow(e))
        fail(e.pos, "E_BORROW", "a mutable &mut argument needs `&mut owner` or an `&mut` parameter");
    const auto& owner = e.args.front();
    if (owner.kind == Expr::Kind::Unary && compact(owner.text) == "*") {
        return check_reborrow_chain(e, owner, scope, true);
    }
    const Expr& root = place_root(owner);
    if (root.kind != Expr::Kind::Name)
        fail(e.pos, "E_BORROW", "a mutable &mut argument needs `&mut owner`, a field of `&mut owner`, or an `&mut` parameter");
    const auto* binding = scope.find(root.text);
    if (!binding || (!binding->is_mutable && !binding->is_exclusive_borrow()))
        fail(owner.pos, "E_BORROW", "cannot mutably borrow immutable binding `" + root.text + "`; declare it with `var`");
    if (in_contract_ && predicate_outer_->find(root.text) == binding)
        fail(e.pos, "E_TYPE", "a contract or assert predicate cannot mutably borrow an enclosing binding");
    Type type = owner.kind == Expr::Kind::Name ? check_name(owner, scope, true) : check_expr(owner, scope);
    if (type.is_borrowed_value() && !type.is_exclusive_borrow())
        fail(e.pos, "E_BORROW", "cannot mutably borrow through a shared `&` reference");
    const Type& val = type.referent();
    if (val.kind == Kind::Secret)
        fail(owner.pos, "E_PHI", "cannot form a mutable `&mut " + type_text(val) + "` reference [CL-43]");
    if (val.is_borrowed() || val.kind == Kind::Void || val.kind == Kind::Never ||
        val.kind == Kind::TaskScope || val.kind == Kind::Closure || is_sync_guard(val) ||
        val.kind == Kind::PatientId)
        fail(owner.pos, "E_TYPE", "cannot form a mutable reference to `" + type_text(val) + "`");
    return record(e, with_borrow(std::move(type), Mutability::Mutable));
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

void Checker::mention_text(std::string_view text, Mentions& m) {
    const auto word = [&](std::size_t at) {
        return at < text.size() && (std::isalnum(static_cast<unsigned char>(text[at])) || text[at] == '_');
    };
    for (std::size_t i = 0; i < text.size();) {
        if (!word(i)) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (word(end)) ++end;
        m.names.emplace(text.substr(i, end - i));
        i = end;
    }
}

void Checker::mention_type_expr(const TypeExpr& type, Mentions& m) {
    mention_text(type.base, m);
    mention_text(type.unit, m);
    if (type.inner) mention_type_expr(*type.inner, m);
    for (const auto& arg : type.args) mention_type_expr(arg, m);
}

void Checker::mention_expr(const Expr& e, Mentions& m) {
    using K = Expr::Kind;
    if (e.kind == K::Return || e.kind == K::Propagate || e.kind == K::OptionalChain) m.returns = true;
    if (e.method_type_argument) {
        m.type_argument = true;
        mention_type_expr(*e.method_type_argument, m);
    }
    for (const auto& extra_arg : e.extra_method_type_arguments) {
        m.type_argument = true;
        mention_type_expr(extra_arg, m);
    }
    if (e.cast_type) {
        mention_type_expr(*e.cast_type, m);
    } else if (e.kind != K::Number && e.kind != K::String && e.kind != K::Char &&
               e.kind != K::Boolean && e.kind != K::Unit && e.kind != K::CodeLiteral) {
        mention_text(e.text, m);
    }
    if (e.path_generic) {
        m.type_argument = true;
        mention_text(e.path_generic->base, m);
        mention_text(e.path_generic->rest, m);
        for (const auto& arg : e.path_generic->args) mention_type_expr(arg, m);
    }
    mention_text(e.unit, m);
    mention_type_expr(e.closure_result, m);
    for (const auto& field : e.fields) mention_text(field.name, m);
    for (const auto& label : e.argument_labels) mention_text(label.name, m);
    for (const auto& parameter : e.params) {
        mention_text(parameter.name, m);
        mention_type_expr(parameter.type, m);
    }
    for (const auto& arm : e.arms)
        for (const auto& pattern : arm.patterns) mention_pattern(pattern, m);
    for (const auto& argument : e.args) mention_expr(argument, m);
    for (const auto& statement : e.body) mention_statement(statement, m);
}

void Checker::mention_function(const Function& fn, Mentions& m) {
    mention_text(fn.name, m);
    for (const auto& parameter : fn.params) {
        mention_text(parameter.name, m);
        mention_type_expr(parameter.type, m);
    }
    mention_type_expr(fn.result, m);
    for (const auto& statement : fn.body) mention_statement(statement, m);
    for (const auto& clause : fn.contracts) {
        mention_text(clause.binding, m);
        mention_expr(clause.predicate, m);
    }
    for (const auto& parameter_default : fn.defaults)
        if (parameter_default) mention_function(*parameter_default, m);
}

void Checker::mention_statement(const Statement& st, Mentions& m) {
    if (st.kind == Statement::Kind::Return || st.kind == Statement::Kind::Tail) m.returns = true;
    mention_text(st.name, m);
    mention_type_expr(st.annotation, m);
    if (st.type_alias) mention_type_expr(*st.type_alias, m);
    for (const auto& value : st.values) mention_expr(value, m);
    for (const auto& pattern : st.patterns) mention_pattern(pattern, m);
    if (st.function) mention_function(*st.function, m);
    if (st.range_type) {
        mention_type_expr(st.range_type->base, m);
        mention_expr(st.range_type->interval, m);
    }
}

Checker::DefinitionTaint Checker::definition_taint(const Function& fn) {
    DefinitionTaint taint;
    taint.names = {fn.type_parameter->name};
    for (const auto& parameter : fn.params) {
        Mentions type;
        mention_type_expr(parameter.type, type);
        if (touches(type, taint.names)) taint.names.insert(parameter.name);
    }
    Mentions result;
    mention_type_expr(fn.result, result);
    // 추론하는 결과 타입(`Result<_>`)은 표기에 `T`가 없어도 추론된 성공 타입이 `T`일 수 있다.
    taint.result = touches(result, taint.names) || result.names.contains("_");
    for (const auto& statement : fn.body) {
        Mentions m;
        mention_statement(statement, m);
        const bool tainted = m.type_argument || (taint.result && m.returns) || touches(m, taint.names);
        taint.statements.push_back(tainted);
        if (tainted) taint.names.insert(m.names.begin(), m.names.end());
    }
    Mentions contracts;
    for (const auto& clause : fn.contracts) {
        mention_text(clause.binding, contracts);
        mention_expr(clause.predicate, contracts);
    }
    taint.contracts = contracts.type_argument || touches(contracts, taint.names);
    return taint;
}

std::optional<Diagnostic> Checker::probe_generic_definition(const Function& fn, Type argument,
                                                       const DefinitionTaint& taint) const {
    Analysis scratch;
    Checker checker(program_, scratch, marker_identities_, compiled_cell_);
    checker.doc_omissions_ = doc_omissions_;
    checker.probe_root_ = &fn;
    try {
        checker.collect_declarations();
        checker.specialize_method(fn, std::vector<Type>(fn.all_type_parameters().size(), argument), fn.pos, true);
        return std::nullopt;
    } catch (const Diagnostic& diagnostic) {
        // 다른 함수의 본문(다른 제네릭 메서드의 특수화, 지연 검사한 최상위 함수)에서 난 오류는 그 함수의 몫이다.
        if (checker.probe_foreign_failure_ || checker.top_level_origin()) return std::nullopt;
        switch (checker.probe_phase_) {
        case ProbePhase::Statements: {
            const std::size_t at = checker.probe_statement_;
            if (at < fn.body.size()) {
                if (taint.statements[at]) return std::nullopt;
                return diagnostic;
            }
            // 모든 문장을 지난 뒤의 미사용 바인딩 진단이다. 그 이름을 적은 문장이 모두 닿지 않아야 한다.
            if (!diagnostic.unused_binding) return std::nullopt;
            for (const Statement& st : fn.body) {
                const bool patterned = st.kind == Statement::Kind::LetElse;
                if (st.kind != Statement::Kind::Let && !patterned) continue;
                const auto& name = patterned ? st.patterns.front().path : st.name;
                const Position pos = patterned ? st.patterns.front().pos : st.name_pos;
                if (pos != diagnostic.pos) continue;
                if (taint.names.contains(name)) return std::nullopt;
                return diagnostic;
            }
            return std::nullopt;
        }
        case ProbePhase::AfterStatements:
            // 결과 타입 누락처럼 본문 전체에 걸린 진단이다. 본문 전체가 닿지 않을 때만 보고한다.
            if (std::ranges::none_of(taint.statements, std::identity{}) && !taint.result && !taint.contracts)
                return diagnostic;
            return std::nullopt;
        case ProbePhase::Before:
        case ProbePhase::Moves:
            // 서명·기본식·진입 조건과 이동 검사는 `T`의 타입과 복사 여부에 기댈 수 있어 보고하지 않는다.
            return std::nullopt;
        }
        return std::nullopt;
    }
}

std::optional<Diagnostic> Checker::probe_bounded_generic_definition(std::size_t fn_index) const {
    const Function& orig_fn = program_.functions[fn_index];
    const auto tps = orig_fn.all_type_parameters();
    const auto bounds = orig_fn.all_type_bounds();
    if (tps.empty()) return std::nullopt;

    const auto replace_ident = [](std::string text, std::string_view needle, std::string_view repl) {
        if (needle.empty()) return text;
        std::size_t pos = 0;
        while ((pos = text.find(needle, pos)) != std::string::npos) {
            const bool left_ok = pos == 0 ||
                (!std::isalnum(static_cast<unsigned char>(text[pos - 1])) && text[pos - 1] != '_');
            const std::size_t after = pos + needle.size();
            const bool right_ok = after == text.size() ||
                (!std::isalnum(static_cast<unsigned char>(text[after])) && text[after] != '_');
            if (left_ok && right_ok) {
                text.replace(pos, needle.size(), repl);
                pos += repl.size();
            } else {
                pos += needle.size();
            }
        }
        return text;
    };

    Program probe_program = program_;
    std::vector<std::string> witness_names(tps.size());
    std::vector<bool> is_quantity(tps.size(), false);
    std::vector<std::string> unbounded_tps;
    std::vector<std::pair<std::string, std::string>> display_subs;

    for (std::size_t k = 0; k < tps.size(); ++k) {
        const auto& bound = k < bounds.size() ? bounds[k] : std::nullopt;
        if (!bound) {
            unbounded_tps.push_back(tps[k].name);
            continue;
        }
        if (bound->name == "Quantity") {
            is_quantity[k] = true;
            continue;
        }
        const std::string ckey = resolve_concept_key(orig_fn.pos.file, bound->name, bound->pos);
        const auto cit = analysis_.concepts.find(ckey);
        if (cit == analysis_.concepts.end()) return std::nullopt;
        const ConceptDecl& cdecl = *cit->second;

        const std::string wname = "__salus_cw_" + std::to_string(k);
        witness_names[k] = wname;

        Structure ws;
        ws.pos = orig_fn.pos;
        ws.name = wname;
        ws.exported = true;
        probe_program.structures.push_back(std::move(ws));

        ImplDecl wimpl;
        wimpl.pos = orig_fn.pos;
        wimpl.concept_name = bound->name;
        wimpl.concept_pos = bound->pos;
        wimpl.target_type = wname;
        wimpl.target_pos = orig_fn.pos;

        std::unordered_map<std::string, std::string> self_subs;
        self_subs.emplace("Self", wname);
        for (const FieldName& assoc : cdecl.associated_types) {
            const std::string aname = "__salus_ca_" + std::to_string(k) + "_" + assoc.name;
            Structure as;
            as.pos = orig_fn.pos;
            as.name = aname;
            as.exported = true;
            probe_program.structures.push_back(std::move(as));
            wimpl.associated_types.emplace_back(FieldName{orig_fn.pos, assoc.name}, TypeExpr::named(orig_fn.pos, aname));
            self_subs.emplace("Self::" + assoc.name, aname);
            display_subs.emplace_back(aname, tps[k].name + "::" + assoc.name);
        }
        display_subs.emplace_back(wname, tps[k].name);

        auto subst_type = [&](auto& self, const TypeExpr& ref) -> TypeExpr {
            using K = TypeExpr::Kind;
            switch (ref.kind) {
            case K::Empty:
            case K::Unit:
            case K::Quantity:
                return ref;
            case K::Named: {
                if (const auto it = self_subs.find(ref.base); it != self_subs.end()) {
                    return TypeExpr::named(ref.pos, it->second);
                }
                return ref;
            }
            case K::Ref:
                return TypeExpr::ref(ref.pos, self(self, *ref.inner), ref.is_mut);
            case K::Slice:
                return TypeExpr::slice(ref.pos, self(self, *ref.inner), ref.is_mut);
            case K::RawPtr:
                return TypeExpr::raw_ptr(ref.pos, self(self, *ref.inner), ref.is_mut);
            case K::Array:
                return TypeExpr::array(ref.pos, self(self, *ref.inner), ref.array_length);
            case K::Optional:
                return TypeExpr::optional(ref.pos, self(self, *ref.inner));
            case K::Tuple: {
                std::vector<TypeExpr> args;
                args.reserve(ref.args.size());
                for (const auto& a : ref.args) args.push_back(self(self, a));
                return TypeExpr::tuple(ref.pos, std::move(args));
            }
            case K::FnPtr: {
                std::vector<TypeExpr> args;
                args.reserve(ref.args.size());
                for (const auto& a : ref.args) args.push_back(self(self, a));
                TypeExpr ret = ref.inner ? self(self, *ref.inner) : TypeExpr::unit_type(ref.pos);
                return TypeExpr::fn_ptr(ref.pos, std::move(args), std::move(ret));
            }
            case K::Generic: {
                std::string new_base = ref.base;
                if (const auto it = self_subs.find(ref.base); it != self_subs.end()) new_base = it->second;
                std::vector<TypeExpr> args;
                args.reserve(ref.args.size());
                for (const auto& a : ref.args) args.push_back(self(self, a));
                return TypeExpr::generic(ref.pos, std::move(new_base), std::move(args));
            }
            }
            return ref;
        };

        for (const ConceptMethod& req : cdecl.methods) {
            Function wm;
            wm.pos = orig_fn.pos;
            wm.name = wname + "::" + req.name;
            wm.associated_type = wname;
            wm.exported = true;
            wm.omitted_body = orig_fn.pos;
            if (!req.receiver.empty()) {
                TypeExpr recv_type = TypeExpr::named(orig_fn.pos, wname);
                if (req.receiver == "&self") recv_type = TypeExpr::ref(orig_fn.pos, std::move(recv_type), false);
                else if (req.receiver == "&mut self") recv_type = TypeExpr::ref(orig_fn.pos, std::move(recv_type), true);
                wm.params.push_back(Parameter{orig_fn.pos, "self", std::move(recv_type)});
            }
            for (const Parameter& p : req.params) {
                Parameter wp = p;
                wp.type = subst_type(subst_type, wp.type);
                wm.params.push_back(std::move(wp));
            }
            wm.result = subst_type(subst_type, req.result);
            probe_program.functions.push_back(std::move(wm));
            wimpl.method_names.push_back(req.name);
            wimpl.method_positions.push_back(orig_fn.pos);
        }
        probe_program.impls.push_back(std::move(wimpl));
    }

    const Function& probe_fn = probe_program.functions[fn_index];
    Analysis scratch;
    Checker checker(probe_program, scratch, marker_identities_, compiled_cell_);
    checker.doc_omissions_ = doc_omissions_;
    checker.concept_probe_ = true;
    checker.concept_probe_file_ = probe_fn.pos.file;
    checker.probe_root_ = &probe_fn;

    try {
        checker.collect_declarations();
        std::vector<Type> probe_args;
        probe_args.reserve(tps.size());
        for (std::size_t k = 0; k < tps.size(); ++k) {
            if (!witness_names[k].empty()) {
                probe_args.push_back(checker.resolve_type(TypeExpr::named(probe_fn.pos, witness_names[k])));
            } else if (is_quantity[k]) {
                Unit q_unit;
                const std::string qsym = "__salus_q_" + std::to_string(k);
                q_unit.symbols.emplace(qsym, 1);
                display_subs.emplace_back(qsym, tps[k].name);
                probe_args.push_back(number_type(std::move(q_unit), true));
            } else {
                probe_args.push_back(simple_type(Kind::Int32));
            }
        }
        checker.specialize_method(probe_fn, std::move(probe_args), probe_fn.pos, true);
        return std::nullopt;
    } catch (Diagnostic diagnostic) {
        if (checker.probe_foreign_failure_ || checker.top_level_origin()) return std::nullopt;
        if (!unbounded_tps.empty()) {
            DefinitionTaint utaint;
            for (const auto& name : unbounded_tps) utaint.names.insert(name);
            for (const auto& parameter : orig_fn.params) {
                Mentions type;
                mention_type_expr(parameter.type, type);
                if (touches(type, utaint.names)) utaint.names.insert(parameter.name);
            }
            Mentions res;
            mention_type_expr(orig_fn.result, res);
            utaint.result = touches(res, utaint.names) || res.names.contains("_");
            for (const auto& statement : orig_fn.body) {
                Mentions m;
                mention_statement(statement, m);
                const bool tainted = m.type_argument || (utaint.result && m.returns) || touches(m, utaint.names);
                utaint.statements.push_back(tainted);
                if (tainted) utaint.names.insert(m.names.begin(), m.names.end());
            }
            if (checker.probe_phase_ == ProbePhase::Statements &&
                checker.probe_statement_ < orig_fn.body.size() &&
                utaint.statements[checker.probe_statement_]) {
                return std::nullopt;
            }
            if (checker.probe_phase_ == ProbePhase::Before || checker.probe_phase_ == ProbePhase::Moves) {
                return std::nullopt;
            }
            if (checker.probe_phase_ == ProbePhase::AfterStatements &&
                (utaint.result || std::ranges::any_of(utaint.statements, std::identity{}))) {
                return std::nullopt;
            }
        }
        std::ranges::sort(display_subs, [](const auto& a, const auto& b) {
            return a.first.size() > b.first.size();
        });
        for (const auto& [internal_name, user_name] : display_subs) {
            diagnostic.message = replace_ident(std::move(diagnostic.message), internal_name, user_name);
        }
        return diagnostic;
    }
}

std::optional<Checker::AsyncMemberDiagnostic> Checker::async_missing_member(const Expr& e, const Type& receiver) const {
    const Type& recv_val = receiver.referent();
    if (e.kind == Expr::Kind::Field) {
        if (recv_val.kind != Kind::Struct) return std::nullopt;
        const auto& structure = *recv_val.structure;
        const bool numbered = !e.text.empty() && is_integer_literal(e.text);
        if (numbered && !structure.is_tuple())
            return AsyncMemberDiagnostic{e.pos, "E_TYPE", "a numbered field needs a tuple, got " + type_text(receiver)};
        if (structure.field_indices.contains(field_key(e.text))) return std::nullopt;
        if (structure.decl->omitted_body)
            return AsyncMemberDiagnostic{e.pos, "E_DOC_FRAGMENT",
                "field `" + e.text + "` of struct `" + spelled(structure, e.pos.file) +
                "` needs its omitted declaration. Declare the field or mark the document example as a fragment"};
        return AsyncMemberDiagnostic{e.pos, "E_NAME",
            "`" + spelled(structure, e.pos.file) + "` has no field `" + e.text + "`"};
    }
    if (e.kind != Expr::Kind::Method) return std::nullopt;
    if (recv_val.kind == Kind::TaskScope || recv_val.kind == Kind::Never || is_protected(receiver))
        return std::nullopt;
    const std::string& name = e.text;
    if (is_arc(receiver) && name == "clone" && !e.method_type_argument) return std::nullopt;
    if (receiver_method(arc_receiver_type(receiver), name)) return std::nullopt;
    if (e.method_type_argument && (recv_val.kind == Kind::Int32 || recv_val.kind == Kind::Int64) &&
        recv_val.quantity && (name == "checked_convert" || name == "round_convert"))
        return std::nullopt;
    if (e.method_type_argument)
        return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no generic method `." + name + "()`"};
    const Type arc_recv = arc_receiver_type(receiver);
    if ((recv_val.kind == Kind::Number && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite")) ||
        (recv_val.kind == Kind::Struct && recv_val.structure->is_vector() &&
         (name == "len" || name == "push" || name == "remove" || name == "swap_remove" ||
          name == "retain" || name == "map" || name == "filter" || name == "clone")) ||
        (is_option(receiver) &&
         (name == "map" || name == "and_then" || name == "unwrap_or" || name == "is_some" || name == "is_none" ||
          name == "clone")) ||
        (is_checked_result(receiver) &&
         (name == "map" || name == "map_or" || name == "map_err" || name == "and_then" || name == "unwrap_or" ||
          name == "is_ok" || name == "is_err")) ||
        (recv_val.kind == Kind::Channel && (name == "send" || name == "recv")) ||
        (recv_val.kind == Kind::Atomic && (name == "load" || name == "store")) ||
        (recv_val.kind == Kind::Cell &&
         (name == "get" || name == "set" || name == "replace" ||
          (!receiver.is_cell_ref() && name == "into_inner"))) ||
        ((arc_recv.kind == Kind::Struct &&
         ((arc_recv.structure->sync_kind() == SyncKind::Mutex &&
           (name == "lock" || name == "try_lock" || name == "is_poisoned" || name == "clear_poison" ||
            (!is_arc(receiver) && name == "into_inner"))) ||
          (arc_recv.structure->sync_kind() == SyncKind::RwLock &&
           (name == "read" || name == "try_read" || name == "write" || name == "try_write" ||
            name == "is_poisoned" || name == "clear_poison" || (!is_arc(receiver) && name == "into_inner"))) ||
          ((arc_recv.structure->sync_kind() == SyncKind::MutexGuard ||
            arc_recv.structure->sync_kind() == SyncKind::RwLockWriteGuard) &&
           (name == "get" || name == "set" || name == "replace")) ||
          (arc_recv.structure->sync_kind() == SyncKind::RwLockReadGuard &&
           name == "get"))) ||
         (recv_val.kind == Kind::Slice && Checker::is_slice_method_name(name))) ||
        receiver.is_cell_ref())
        return std::nullopt;
    if (receiver.is_borrowed_value())
        return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no shared method `." + name + "()`"};
    if (program_.doc_prelude && recv_val.kind == Kind::Struct &&
        recv_val.structure->decl->pos.file == *program_.doc_prelude) {
        const auto* doc_member = modules::selected_member(program_.modules, e.pos.file, name);
        if (doc_member && doc_member->kind == LinkedExport::Kind::Function && doc_member->owner == *program_.doc_prelude)
            return std::nullopt;
    }
    if (name == "clone" || name == "into" || (name == "len" && recv_val.kind == Kind::Array) ||
        (name == "distance" && recv_val.kind == Kind::Point))
        return std::nullopt;
    return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no method `." + name + "()`"};
}

std::vector<Checker::CaptureUse> Checker::closure_free_names(const Expr& closure, const Scope& outer,
                                               std::vector<AsyncMemberDiagnostic>* unresolved) {
    std::vector<CaptureUse> names;
    std::unordered_map<std::string, std::size_t> seen;
    struct LocalNames {
        std::unordered_set<std::string> values;
        std::unordered_set<std::string> functions;
    };
    std::vector<LocalNames> locals(1);
    for (const auto& param : closure.params) locals.back().values.insert(param.name);
    const auto bind_pattern = [&](const auto& self, const Pattern& pattern) -> void {
        if (pattern.kind == Pattern::Kind::Binding) locals.back().values.insert(pattern.path);
        for (const auto& field : pattern.fields) self(self, field.pattern);
    };
    const auto is_local_value = [&](const std::string& name) {
        return std::any_of(locals.begin(), locals.end(), [&](const auto& scope_names) {
            return scope_names.values.contains(name);
        });
    };
    const auto place_type = [&](const auto& self, const Expr& e) -> const Type* {
        if (e.kind == Expr::Kind::Name) return is_local_value(e.text) ? nullptr : outer.find(e.text);
        if (e.kind != Expr::Kind::Field && e.kind != Expr::Kind::Index) return nullptr;
        const Type* base = self(self, e.args.front());
        if (!base) return nullptr;
        const Type& base_val = base->referent();
        if (e.kind == Expr::Kind::Index) return base_val.element.get();
        if (base_val.kind != Kind::Struct) return nullptr;
        const auto field = base_val.structure->field_indices.find(field_key(e.text));
        return field == base_val.structure->field_indices.end() ? nullptr : &base_val.structure->fields[field->second];
    };
    std::function<void(const Expr&, bool)> expression;
    bool inside_future = closure.kind == Expr::Kind::AsyncMove;
    const auto statements = [&](const std::vector<Statement>& block) {
        for (const auto& st : block) {
            for (const auto& value : st.values) expression(value, false);
            if (st.kind == Statement::Kind::Let) locals.back().values.insert(st.name);
            if (st.kind == Statement::Kind::LetElse)
                bind_pattern(bind_pattern, st.patterns.front());
            if (st.kind == Statement::Kind::LocalFunction)
                locals.back().functions.insert(st.function->name);
        }
    };
    expression = [&](const Expr& e, bool borrowed) {
        if (e.kind == Expr::Kind::MoveClosure || e.kind == Expr::Kind::Closure || e.closure_invocation) {
            if (!inside_future)
                fail(e.pos, "E_TYPE", e.kind == Expr::Kind::MoveClosure && closure.kind == Expr::Kind::MoveClosure
                     ? "a move closure cannot be nested inside another move closure"
                     : "a closure cannot be nested inside another closure");
            for (const auto& arg : e.args) expression(arg, false);
            locals.emplace_back();
            for (const auto& param : e.params) locals.back().values.insert(param.name);
            statements(e.body);
            locals.pop_back();
            return;
        }
        if (const auto* captured = outer.find(e.text);
            captured && (e.kind == Expr::Kind::Name ||
                         (e.kind == Expr::Kind::Call && captured->referent().kind == Kind::Closure)) &&
            std::none_of(locals.begin(), locals.end(), [&](const auto& names) {
                return names.values.contains(e.text) ||
                       (e.kind == Expr::Kind::Call && names.functions.contains(e.text));
            })) {
            const bool borrows = closure.closure_async && (borrowed || borrowed_async_capture(*captured));
            const auto [entry, inserted] = seen.emplace(e.text, names.size());
            if (inserted) names.push_back({{e.pos, e.text}, borrows});
            else names[entry->second].borrows &= borrows;
        }
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            bool borrow_arg = false;
            if (closure.closure_async) {
                borrow_arg = e.kind == Expr::Kind::Format ||
                    (e.kind == Expr::Kind::Binary && is_comparison(e.text)) ||
                    (e.kind == Expr::Kind::Call && borrows_call_arguments(e));
                if (e.update_base && i + 1 == e.args.size()) {
                    if (const Type* base = place_type(place_type, e.args[i])) {
                        const Type& base_val = base->referent();
                        if (base_val.kind == Kind::Struct) {
                            const auto& structure = *base_val.structure;
                            borrow_arg = true;
                            for (std::size_t field = 0; field < structure.fields.size(); ++field) {
                                if (is_owned(structure.fields[field]) &&
                                    std::ranges::find(e.fields, structure.decl->fields[field].name, &FieldName::name) == e.fields.end()) {
                                    borrow_arg = false;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (closure.closure_async && i == 0) {
                if (unresolved && (e.kind == Expr::Kind::Field || e.kind == Expr::Kind::Method)) {
                    if (const Type* receiver = place_type(place_type, e.args.front())) {
                        if (auto missing = async_missing_member(e, *receiver)) {
                            unresolved->push_back(std::move(*missing));
                            continue;
                        }
                    }
                }
                borrow_arg |= (e.kind == Expr::Kind::Unary && (e.text == "&" || e.text == "&mut")) || e.kind == Expr::Kind::Assign;
                if (e.kind == Expr::Kind::Field || e.kind == Expr::Kind::Index) {
                    const Type* selected = place_type(place_type, e);
                    borrow_arg = borrowed || (selected && !is_owned(*selected));
                } else if (e.kind == Expr::Kind::Method) {
                    if (const Type* receiver = place_type(place_type, e.args.front())) {
                        const Type& recv_val = receiver->referent();
                        const auto* method = receiver_method(arc_receiver_type(recv_val), e.text);
                        borrow_arg = method ? method->borrowed_receiver() :
                            (is_arc(recv_val) && e.text == "clone") ||
                            (recv_val.kind == Kind::Phi && e.text == "clone") ||
                            (recv_val.kind == Kind::PatientId && e.text == "clone") ||
                            (recv_val.kind == Kind::Text && e.text == "clone") ||
                            (recv_val.kind == Kind::Cell && (e.text == "get" || e.text == "set")) ||
                            (recv_val.kind == Kind::Array && e.text == "len") ||
                            (recv_val.kind == Kind::Slice && Checker::is_slice_method_name(e.text)) ||
                            (recv_val.kind == Kind::Struct && recv_val.structure->is_vector() &&
                             (e.text == "len" || e.text == "push" || e.text == "remove" || e.text == "retain" ||
                              e.text == "map" || e.text == "filter" || e.text == "clone")) ||
                            (is_option(recv_val) &&
                             (e.text == "map" || e.text == "is_some" || e.text == "is_none" || e.text == "clone")) ||
                            (is_checked_result(recv_val) &&
                             (e.text == "map" ||
                              (e.text == "map_or" &&
                               !is_owned(result_success_type(*recv_val.structure))) ||
                              e.text == "is_ok" || e.text == "is_err"));
                    }
                }
            }
            const auto arm = std::find_if(e.arms.begin(), e.arms.end(), [&](const MatchArm& arm) {
                return arm.value == i || arm.guard == i;
            });
            const bool task_binder = (e.kind == Expr::Kind::Scope || e.kind == Expr::Kind::Timeout) &&
                i + 1 == e.args.size();
            if (task_binder || arm != e.arms.end()) {
                locals.emplace_back();
                if (task_binder) locals.back().values.insert(e.text);
                else bind_pattern(bind_pattern, arm->patterns.front());
                expression(e.args[i], borrow_arg);
                locals.pop_back();
            } else {
                expression(e.args[i], borrow_arg);
            }
        }
        if (!e.body.empty()) {
            locals.emplace_back();
            const bool previous = std::exchange(inside_future, inside_future || e.kind == Expr::Kind::AsyncMove);
            statements(e.body);
            inside_future = previous;
            locals.pop_back();
        }
    };
    statements(closure.body);
    return names;
}

void Checker::add_closure_capture(ClosureCaptureContext& context, Signature& signature, const FieldName& use) {
    if (!context.moving)
        fail(use.pos, "E_BORROW", "a non-capturing closure cannot capture `" + use.name +
            "`; pass it as a parameter");
    const auto& source_binding = *context.outer.find(use.name);
    Type source = resolve_type_vars(source_binding);
    const bool future = context.future_parent != nullptr;
    if (future && (!source.text_loans.empty() || source.is_borrowed() ||
                   source.kind == Kind::TaskScope || borrowed_live_capture(source_binding, *context.future_parent)))
        fail(context.closure.body.pos, "E_BORROW", "an async move block cannot capture a borrow of `" + use.name + "`");
    require_storable_text(source, use.pos);
    if (!future && source.is_borrowed_value() && source.referent().kind == Kind::Struct)
        fail(use.pos, "E_BORROW", "a move closure must own its captured structure");
    if (!future && source.is_numeric_var() && !source.quantity &&
        infer_ctx_ && !infer_ctx_->vars[find_var(source.infer_var)].float_var &&
        allows_infer_kind(infer_ctx_->vars[find_var(source.infer_var)], Kind::Int32)) {
        if (try_unify(simple_type(Kind::Int32), source, use.pos)) {
            source = resolve_type_vars(source);
        }
    }
    const bool owned = future ? is_owned(source) : source.kind == Kind::Cell || source.kind == Kind::Struct;
    if (future && !storable_option_payload(source))
        fail(context.closure.body.pos, "E_TYPE", "an async move block cannot capture " + display_type(source));
    if (!future && !owned && source.kind != Kind::Int32 && source.kind != Kind::Bool)
        fail(use.pos, "E_TYPE", "a move closure cannot capture " + display_type(source) +
             "; supported captures are owned Cell<i32>, Arc<T>, i32, bool and owned structures");
    read_binding(source_binding);
    const bool borrowed_cell = source.kind == Kind::Cell && !future;
    Type param = borrowed_cell ? cell_ref_type(cell_element(source)) : static_cast<const Type&>(source);
    if (!future && is_arc(source)) {
        if (source.is_borrowed_value())
            fail(use.pos, "E_BORROW", "a move closure must own its captured Arc handle");
        param = ref_type(std::move(param), Mutability::Shared);
    }
    auto& closure = context.closure;
    const auto insertion = closure.captures.size();
    closure.captures.push_back({use.name, owned});
    closure.body.params.insert(closure.body.params.begin() + insertion,
                               Parameter{use.pos, use.name, type_expr_from_type(param, use.pos)});
    signature.params.insert(signature.params.begin() + insertion, param);
    if (!future) {
        closure.environment.info.fields.push_back(source);
        closure.environment.declaration.fields.push_back(
            Parameter{use.pos, use.name, type_expr_from_type(source, use.pos)});
    }
    // 이동한 값의 제자리 변경은 바깥 이름을 바꾸지 않는다. 배타성은 새 클로저의 var에서 얻는다.
    const bool mutable_capture = !future && source.kind == Kind::Struct && !is_arc(source);
    auto& local = context.locals.locals.emplace(use.name, BindingType(param, mutable_capture)).first->second;
    local.closure_capture = !future;
    local.captured_cell = borrowed_cell;
}

void Checker::capture_contextual_none(ClosureCaptureContext& context, const FieldName& use) {
    if (!context.outer.find(use.name) && context.enclosing) capture_contextual_none(*context.enclosing, use);
    const auto* outer = context.outer.find(use.name);
    if (!outer || context.locals.find(use.name)) return;
    const auto& function = context.closure.body;
    if (function.is_async && !context.future_parent) {
        const bool borrows = outer->is_borrowed() || !outer->text_loans.empty() ||
            !is_owned(*outer) || borrowed_live_capture(*outer, function);
        reject_async_capture(function.pos, use.name, borrows);
    }
    add_closure_capture(context, analysis_.signatures.at(&function), use);
}

void Checker::start_future_result(const Type& error, Position at) {
    const Function& fn = *current_function_;
    auto& signature = analysis_.signatures.at(&fn);
    if (!fn.owned_future_body || signature.result.kind != Kind::Never) return;
    auto& result = analysis_.inferred_results.try_emplace(&fn, "Result<_>",
        std::vector<std::pair<std::string, std::vector<Type>>>{{"Ok", {}}, {"Err", {error}}},
        ResultMeta::Mode::Inferred).first->second;
    result.decl.pos = at;
    result.info.protected_fields = is_protected(error);
    if (const auto* drops = destructors_of(error)) result.info.destructors = *drops;
    signature.result = struct_type(result.info);
}

Type Checker::check_future_return(const Expr& e, const Scope& scope, bool tail) {
    const Function& fn = *current_function_;
    auto& signature = analysis_.signatures.at(&fn);
    if (signature.result.kind == Kind::Never && needs_result_context(e, result_shadowing(scope, e.pos)))
        start_future_result(checked_error_type(), e.pos);
    const Type returned = signature.result.kind == Kind::Never
        ? check_expr(e, scope) : check_expected(e, scope, signature.result);
    if (returned.kind == Kind::Never) return returned;
    if (signature.result.kind == Kind::Never) {
        reject_local_text_escape(returned, 0, e.pos);
        signature.result = returned;
    } else if (!(tail && returned.kind == Kind::Void &&
                 (is_unit_result(signature.result) || unresolved_result(signature.result)))) {
        require_function_result(fn, signature, returned, e.pos);
    }
    return returned;
}

Type Checker::check_async_move(const Expr& e, const Scope& outer) {
    if (current_function_->parameter_default || in_cell_)
        fail(e.pos, "E_TYPE", "an async move block requires a function body");
    if (checking_cell_) has_cell_specializations_ = true;
    auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
    auto& fn = closure.body;
    fn.pos = e.pos;
    fn.name = "<async-move@" + position_text(e.pos) + ">";
    fn.result = TypeExpr::named(e.pos, "void");
    fn.is_async = fn.local = fn.owned_future_body = true;
    fn.is_test_only = in_test_only_function();
    fn.body = e.body;
    Signature signature;
    signature.result = simple_type(Kind::Never); // 아직 반환형을 결정하지 않았다.
    Scope captured;
    Scope locals{&captured, {}};
    ClosureCaptureContext captures{closure, outer, captured, true, current_function_, closure_captures_};
    for (const auto& use : closure_free_names(e, outer))
        add_closure_capture(captures, signature, use.use);
    auto& checked = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
    {
        FunctionBodyContext boundary(*this, fn, true);
        closure_captures_ = &captures;
        const Type body = check_statements(fn.body, locals, true);
        if (checked.result.kind == Kind::Never) checked.result = void_type();
        if (unresolved_result(checked.result)) finish_result(void_type(), e.pos);
        if (body.kind == Kind::Void && checked.result.kind != Kind::Void && !is_unit_result(checked.result))
            fail(e.pos, "E_TYPE", "the async move block can reach its end without a result");
        for (const auto& param : checked.params) note_drops(param, fn.pos);
        check_moves(fn, move_queries());
    }
    auto& storage = closure.future.emplace();
    closure.future_result = checked.result;
    storage.declaration.pos = e.pos;
    storage.declaration.name = fn.name;
    storage.declaration.fields = fn.params;
    storage.info.decl = &storage.declaration;
    storage.info.state = StructInfo::State::Ready;
    storage.info.meta = OwnedFutureMeta{&closure};
    storage.info.fields = checked.params;
    for (const auto& param : checked.params) {
        storage.info.protected_fields |= is_protected(param);
        const auto& leaf = leaf_type(param);
        storage.info.depth = std::max(storage.info.depth, param.rank + 1 +
            (leaf.kind == Kind::Struct ? leaf.structure->depth : 0));
        if (const auto* drops = destructors_of(param))
            storage.info.destructors.insert(storage.info.destructors.end(), drops->begin(), drops->end());
    }
    if (storage.info.depth > max_array_rank)
        fail(e.pos, "E_TYPE", "async move capture storage is nested too deeply");
    note_drops(struct_type(storage.info), e.pos);
    if (infer_ctx_) {
        infer_ctx_->recorded_closures.push_back(&closure);
        infer_ctx_->recorded_future_structs.push_back(&storage.info);
    }
    ExprInfo info;
    info.type = struct_type(storage.info);
    info.closure = &closure;
    return record(e, std::move(info));
}

const ClosureInfo& Checker::check_closure(const Expr& e, const Scope& outer,
                                          const Type* retain_element, const Type* phi_map_input, bool phi_pure,
                                          const Type* second_input) {
    reject_omitted_closure(e);
    const bool moving = e.kind == Expr::Kind::MoveClosure;
    if (current_function_->parameter_default)
        fail(e.pos, "E_TYPE", moving ? "a parameter default expression cannot define a move closure"
                                    : "a parameter default expression cannot define a closure");
    if (in_cell_) fail(e.pos, "E_TYPE", "a closure requires a function body");
    if (e.closure_async) check_async_captures(e, outer);
    if (e.closure_invocation)
        require_arity(e, "closure", e.params.size(), e.args.size());
    if (checking_cell_) has_cell_specializations_ = true;
    auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
    auto& fn = closure.body;
    fn.pos = e.pos;
    fn.result = retain_element ? TypeExpr::named(e.pos, "bool") :
        e.closure_result.empty() ? TypeExpr::unit_type(e.pos) : e.closure_result;
    fn.name = std::string(moving ? "<move@" : e.closure_async ? "<async-closure@" : "<closure@") +
              std::to_string(e.pos.line) + ":" + std::to_string(e.pos.column) + ">";
    closure.environment.declaration.pos = e.pos;
    closure.environment.declaration.name = fn.name;
    closure.environment.info.decl = &closure.environment.declaration;
    closure.environment.info.state = StructInfo::State::Ready;
    fn.local = !moving;
    fn.is_async = e.closure_async;
    fn.is_test_only = in_test_only_function();
    fn.annotated_move_closure = moving && !e.closure_result.empty();
    fn.body = e.body;
    Signature signature;
    Scope captured;
    Scope scope{&captured, {}};
    ClosureCaptureContext capture_context{closure, outer, captured, moving};
    if (!e.closure_async)
        for (const auto& use : closure_free_names(e, outer))
            add_closure_capture(capture_context, signature, use.use);
    for (std::size_t i = 0; i < e.params.size(); ++i) {
        Parameter p = e.params[i];
        Type param;
        if (retain_element) {
            param = *retain_element;
            borrow_vector_element(param, {p.pos, p.name}, 0);
            if (!p.type.empty()) {
                Type annotated;
                if (param.is_borrowed_value() && p.type.is_shared_structure_param()) {
                    annotated = ref_type(resolve_type(*p.type.inner, p.type.pos), Mutability::Shared);
                } else {
                    annotated = resolve_type(p.type);
                }
                require_signature_type(param, annotated, p.type.pos, "Vec.retain predicate parameter");
            }
            p.type = type_expr_from_type(param, p.pos);
        } else if (phi_map_input) {
            param = (i == 1 && second_input) ? *second_input : *phi_map_input;
            if (!p.type.empty()) {
                Type annotated = resolve_type(p.type);
                require_signature_type(param, annotated, p.type.pos, "closure parameter");
            }
            p.type = type_expr_from_type(param, p.pos);
        } else if (p.type.empty()) {
            if (!e.closure_invocation)
                fail(p.pos, "E_TYPE", "closure parameter `" + p.name + "` needs a type annotation");
            if (e.closure_async && (cell_address(e.args[i]) || cell_alias(e.args[i], outer)))
                fail(e.args[i].pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
            param = check_expr(e.args[i], outer);
            if (!param.text_loans.empty())
                fail(e.args[i].pos, "E_BORROW", "a borrowed string cannot be passed to a closure");
            if (param.kind == Kind::Never)
                fail(p.pos, "E_TYPE", "cannot infer a closure parameter type from an argument that does not return");
            p.type = type_expr_from_type(param, p.pos);
        } else {
            if (e.closure_async && (p.type.kind == TypeExpr::Kind::Ref || p.type.kind == TypeExpr::Kind::Slice))
                fail(p.type.pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
            param = p.type.is_shared_cell_ref() ? cell_reference_type(p.type) : resolve_type(p.type);
        }
        if (e.closure_async && param.is_borrowed())
            fail(p.type.pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
        if (leaf_type(param).kind == Kind::Closure)
            fail(p.type.pos, "E_TYPE", "a Fn callback may only be a direct parameter of a bounded method");
        if (param.kind == Kind::Void)
            fail(p.pos, "E_TYPE", "a closure parameter cannot have type void");
        if (captured.locals.contains(p.name) || !scope.locals.emplace(p.name, BindingType(param, false, p.pos)).second)
            fail(p.pos, "E_NAME", "duplicate closure parameter `" + p.name + "`");
        fn.params.push_back(p);
        signature.params.push_back(std::move(param));
    }
    auto& checked_signature = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
    {
        FunctionBodyContext boundary(*this, fn, true);
        if (phi_map_input && phi_pure) {
            closure.is_phi_map = true;
            in_phi_map_ = true;
            in_contract_ = true;
            predicate_outer_ = &outer;
        }
        closure_captures_ = &capture_context;
        for (std::size_t i = closure.captures.size(); i < fn.params.size(); ++i)
            if (!checked_signature.params[i].is_borrowed_value())
                note_drops(checked_signature.params[i], fn.params[i].pos);
        const bool annotated = retain_element || !e.closure_result.empty();
        if (retain_element) {
            checked_signature.result = simple_type(Kind::Bool);
            if (!e.closure_result.empty())
                require_signature_type(checked_signature.result, resolve_type(e.closure_result),
                                       e.closure_result.pos, "Vec.retain predicate result");
        } else if (annotated) {
            checked_signature.result = resolve_type(e.closure_result);
            if (leaf_type(checked_signature.result).kind == Kind::Closure)
                fail(e.closure_result.pos, "E_TYPE", "a Fn callback cannot be returned from a closure");
            if (checked_signature.result.is_borrowed_value())
                fail(e.closure_result.pos, "E_BORROW",
                     "a closure cannot return a borrowed reference or slice `" +
                         type_text(checked_signature.result) + "`; use a named function instead");
        }
        const Type result = check_statements(fn.body, scope, annotated,
                                             annotated ? &checked_signature.result : nullptr);
        if (annotated) {
            if (result.kind == Kind::Void && checked_signature.result.kind != Kind::Void &&
                !is_unit_result(checked_signature.result))
                fail(retain_element ? e.pos : e.closure_result.pos, "E_TYPE",
                     "the closure can reach its end without a result");
        } else {
            checked_signature.result = result;
            if (result.is_borrowed_value())
                fail(e.pos, "E_BORROW",
                     "a closure cannot return a borrowed reference or slice `" +
                         display_type(result) + "`; use a named function instead");
            reject_local_text_escape(result, 0, e.pos);
        }
        if (uses_owned_ || !analysis_.structures.empty() || !closure.captures.empty()) {
            auto queries = move_queries();
            queries.parameter_access = [&](std::size_t i, CaptureAccess access) {
                if (i < closure.captures.size() && checked_signature.params[i].kind == Kind::Struct)
                    closure.access = std::max(closure.access, access);
            };
            check_moves(fn, queries);
        }
        if (phi_map_input && phi_pure && closure.access != CaptureAccess::Read) {
            fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot mutate or consume captures [CL-72]");
        }
        for (std::size_t i = 0; i < closure.captures.size(); ++i) {
            auto& capture = checked_signature.params[i];
            if (capture.kind != Kind::Struct) continue;
            if (closure.access == CaptureAccess::Consume)
                note_drops(capture, fn.params[i].pos);
            else
                capture = ref_type(std::move(capture), Mutability::Shared);
        }
    }
    if (infer_ctx_) infer_ctx_->recorded_closures.push_back(&closure);
    return closure;
}

Type Checker::check_fn_ptr_closure(const Expr& e, const Scope& outer, const Type& expect) {
    reject_omitted_closure(e);
    if (current_function_->parameter_default)
        fail(e.pos, "E_TYPE", "a parameter default expression cannot define a closure");
    if (in_cell_) fail(e.pos, "E_TYPE", "a closure requires a function body");
    if (e.kind == Expr::Kind::MoveClosure)
        fail(e.pos, "E_TYPE", "cannot coerce a `move` closure to `" + type_text(expect) + "`");
    if (e.closure_async)
        fail(e.pos, "E_TYPE", "cannot coerce an async closure to `" + type_text(expect) + "`");
    const auto free_uses = closure_free_names(e, outer);
    if (!free_uses.empty()) {
        fail(free_uses.front().use.pos, "E_TYPE",
             "capturing closure cannot convert to function pointer `" + type_text(expect) +
                 "`; remove captured local `" + free_uses.front().use.name + "`");
    }
    const auto& exp_sig = *expect.fn_sig;
    if (e.params.size() != exp_sig.params.size()) {
        fail(e.pos, "E_TYPE",
             "closure has " + std::to_string(e.params.size()) + " parameter(s), expected " +
                 std::to_string(exp_sig.params.size()) + " for `" + type_text(expect) + "`");
    }
    if (checking_cell_) has_cell_specializations_ = true;
    auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
    auto& fn = closure.body;
    fn.pos = e.pos;
    fn.name = "<fnptr@" + std::to_string(e.pos.line) + ":" + std::to_string(e.pos.column) + ">";
    fn.local = false;
    fn.is_async = false;
    fn.is_test_only = in_test_only_function();
    fn.body = e.body;
    closure.environment.declaration.pos = e.pos;
    closure.environment.declaration.name = fn.name;
    closure.environment.info.decl = &closure.environment.declaration;
    closure.environment.info.state = StructInfo::State::Ready;
    Signature signature;
    Scope scope;
    for (std::size_t i = 0; i < e.params.size(); ++i) {
        Parameter p = e.params[i];
        const Type param = resolve_type_vars(exp_sig.params[i]);
        if (!p.type.empty()) {
            const Type annotated = p.type.kind == TypeExpr::Kind::Ref && !p.type.is_str_ref()
                ? resolve_ref_target_type(p.type, p.type.pos, p.type.is_mut)
                : resolve_type(p.type);
            require_signature_type(param, annotated, p.type.pos, "closure parameter");
        }
        p.type = type_expr_from_type(param, p.pos);
        auto [it, inserted] = scope.locals.emplace(p.name, BindingType(param, false, p.pos));
        if (!inserted) fail(p.pos, "E_NAME", "duplicate closure parameter `" + p.name + "`");
        it->second.param_borrow = param.is_borrowed_value();
        fn.params.push_back(std::move(p));
        signature.params.push_back(param);
    }
    const Type expected_r = resolve_type_vars(exp_sig.result);
    if (!e.closure_result.empty()) {
        const Type annotated_r = e.closure_result.kind == TypeExpr::Kind::Ref && !e.closure_result.is_str_ref()
            ? resolve_ref_target_type(e.closure_result, e.closure_result.pos, e.closure_result.is_mut)
            : resolve_type(e.closure_result);
        require_signature_type(expected_r, annotated_r, e.closure_result.pos, "closure return type");
    }
    fn.result = type_expr_from_type(expected_r, e.pos);
    signature.result = expected_r;
    auto& checked_signature = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
    {
        FunctionBodyContext boundary(*this, fn, true);
        for (std::size_t i = 0; i < fn.params.size(); ++i)
            if (!checked_signature.params[i].is_borrowed_value())
                note_drops(checked_signature.params[i], fn.params[i].pos);
        const bool expect_value = checked_signature.result.kind != Kind::Void;
        const Type result = check_statements(fn.body, scope, true, &checked_signature.result);
        if (expect_value && result.kind == Kind::Void && !is_unit_result(checked_signature.result))
            fail(e.pos, "E_TYPE", "the closure can reach its end without a result");
        if (uses_owned_ || !analysis_.structures.empty()) check_moves(fn, move_queries());
    }
    if (infer_ctx_) infer_ctx_->recorded_closures.push_back(&closure);
    ExprInfo info;
    info.type = fn_ptr_type(checked_signature.params, checked_signature.result);
    info.callee = &fn;
    return record(e, std::move(info));
}

Type Checker::check_callback_argument(const Expr& e, const Scope& scope) {
    if (e.kind == Expr::Kind::Name) {
        capture_contextual_none(e, scope);
        if (const auto* bound = scope.find(e.text)) {
            const Type& bound_val = bound->referent();
            if (bound_val.kind == Kind::Closure && !bound_val.closure->body.is_async) {
                if (bound_val.closure->access != CaptureAccess::Read)
                    fail(e.pos, "E_TYPE", "a Fn callback must not mutate or consume its captures");
                analysis_.passed_callbacks.insert(bound_val.closure);
                return record(e, with_borrow(*bound, Mutability::Shared));
            }
        }
    }
    if ((e.kind == Expr::Kind::Closure || e.kind == Expr::Kind::MoveClosure) && !e.closure_async) {
        const auto previous = analysis_.exprs.find(&e);
        const bool fresh = previous == analysis_.exprs.end();
        Type type = fresh
            ? record_closure(e, check_closure(e, scope)) : previous->second.type;
        const Type& tv = type.referent();
        if (tv.closure->access != CaptureAccess::Read)
            fail(e.pos, "E_TYPE", "a Fn callback must not mutate or consume its captures");
        analysis_.passed_callbacks.insert(tv.closure);
        if (fresh) {
            for (const auto& capture : tv.closure->captures)
                if (capture.owned) note_drops(*scope.find(capture.name), e.pos);
        }
        return with_borrow(std::move(type), Mutability::Shared);
    }
    fail(e.pos, "E_TYPE", "a Fn argument must be a reusable synchronous closure by name or literal");
}

void Checker::require_type_bound(const Function& declaration, std::size_t idx, const Type& arg, Position pos) const {
    const auto tps = declaration.all_type_parameters();
    const auto bounds = declaration.all_type_bounds();
    if (idx >= tps.size() || idx >= bounds.size() || !bounds[idx]) return;
    const FieldName& bound = *bounds[idx];
    if (bound.name == "Fn") return;
    if (bound.name == "Quantity") {
        if (!arg.quantity)
            fail(pos, "E_TYPE",
                 "type `" + type_text(arg) + "` does not satisfy `Quantity` bound for `" + tps[idx].name + "`");
        return;
    }
    const std::string concept_key = resolve_concept_key(declaration.pos.file, bound.name, bound.pos);
    const StructInfo* target = arg.kind == Kind::Struct ? arg.structure : nullptr;
    bool satisfied = target && analysis_.concept_impls.contains(std::pair{concept_key, target});
    if (!satisfied && target && target->type_argument) {
        const auto base_it =
            analysis_.structures.find(scoped_name(target->decl->pos.file, target->decl->name));
        if (base_it != analysis_.structures.end()) {
            if (const auto bit = analysis_.concept_impls.find(std::pair{concept_key, &base_it->second});
                bit != analysis_.concept_impls.end()) {
                std::vector<Type> dummy_matched;
                satisfied = match_impl_type_args(*bit->second, *target, dummy_matched);
            }
        }
    }
    if (!satisfied)
        fail(pos, "E_TYPE",
             "type `" + type_text(arg) + "` does not implement concept `" + bound.name + "`");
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
        return specialize_method(declaration, strip_borrow(check_callback_argument(call.args[i], scope)), call.pos);
    }
    fail(call.pos, "E_TYPE", "a Fn callback argument must be supplied explicitly");
}

Type Checker::check_let(const Statement& st, Scope& scope) {
    require_new_binding(st.name, scope, st.pos);
    const Expr& value = st.values.front();
    const auto require_reference_binding = [&] {
        if (st.is_mutable)
            fail(st.pos, "E_BORROW", "a local reference binding must be declared with `let`");
        if (in_cell_)
            fail(st.pos, "E_BORROW", "local references are not supported at the prompt");
    };
    Type bound;
    ExprInfo constant;
    if (st.is_const) {
        bound = resolve_type(st.annotation);
        if (bound.kind == Kind::Int8 || bound.kind == Kind::Int16 || bound.kind == Kind::Char ||
            is_i32_quantity(bound) || bound.kind == Kind::RangeValue) {
            require_constant_expression(value, &scope);
            require_signature_type(bound, check_constant_value(value, scope, bound), value.pos, "const initializer");
            auto folded = fold_constant(value);
            constant = folded;
            analysis_.exprs.at(&value) = std::move(folded);
        } else if (!is_unsigned_integer(bound.kind)) {
            fail(st.annotation.pos, "E_TYPE",
                 "a block const requires i8, i16, u8, u16, u32, u64, usize, char, i32[unit] or a range type");
        } else constant.unsigned_literal = check_const_unsigned(value, bound, &scope);
    } else if ((value.kind == Expr::Kind::MoveClosure || value.kind == Expr::Kind::Closure) &&
               !(value.kind == Expr::Kind::Closure && st.annotation.kind == TypeExpr::Kind::FnPtr)) {
        if ((st.is_mutable && value.kind != Expr::Kind::MoveClosure) || in_cell_ || !st.annotation.empty())
            fail(st.pos, "E_TYPE", value.kind == Expr::Kind::MoveClosure
                 ? "a move closure requires an unannotated local let or var binding in a function"
                 : "a closure requires an unannotated local let binding in a function");
        const auto& closure = check_closure(value, scope);
        if (closure.access == CaptureAccess::Mutate && !st.is_mutable)
            fail(st.pos, "E_TYPE", "a FnMut closure must be bound with var");
        for (const auto& capture : closure.captures)
            if (capture.owned) note_drops(*scope.find(capture.name), value.pos);
        bound = record_closure(value, closure);
    } else if (cell_address(value, scope) || cell_alias(value, scope) || st.annotation.is_shared_cell_ref()) {
        if (st.is_mutable || (!st.annotation.empty() && !st.annotation.is_shared_cell_ref()))
            fail(st.pos, "E_TYPE", "a shared Cell reference requires an immutable let binding");
        bound = check_cell_reference(value, scope);
        if (!st.annotation.empty()) {
            require_signature_type(cell_reference_type(st.annotation), bound, st.pos, "Cell reference");
        }
    } else if (st.annotation.is_slice()) {
        require_reference_binding();
        bound = binding_type(st, scope);
        require_signature_type(resolve_type(st.annotation), bound, value.pos, "let " + st.name);
    } else if (st.annotation.kind == TypeExpr::Kind::Ref && !st.annotation.is_str_ref()) {
        require_reference_binding();
        const Type expected_ref = resolve_ref_target_type(st.annotation, st.annotation.pos, st.annotation.is_mut);
        if (value.kind == Expr::Kind::Name ||
            (expected_ref.is_exclusive_borrow() && is_mut_borrow(value)) ||
            (!expected_ref.is_exclusive_borrow() && cell_address(value))) {
            if (expected_ref.referent().kind == Kind::Array) {
                bound = check_expected(value, scope, expected_ref);
            } else {
                bound = expected_ref.is_exclusive_borrow()
                    ? check_exclusive_structure_argument(value, scope)
                    : check_shared_structure_argument(value, scope);
            }
        } else {
            bound = check_expected(value, scope, expected_ref);
        }
        require_signature_type(expected_ref, bound, value.pos, "local reference binding");
    } else {
        bound = binding_type(st, scope);
        // 호출이나 분기에서 추론된 &T도 명시한 참조와 같은 규칙을 따른다.
        if (bound.is_borrowed_value()) require_reference_binding();
    }
    if (!bound.text_loans.empty() && (st.is_mutable || in_cell_))
        fail(value.pos, "E_BORROW", "a borrowed string requires an immutable local binding in a function");
    if (!bound.text_loans.empty() && bound.is_owned_text()) bound.owned_text = false;
    const bool derived_param_borrow = [&]() -> bool {
        if (!bound.is_borrowed_value()) return false;
        if (bound.kind == Kind::Slice) return is_param_borrowed_slice_origin(value, scope);
        if (value.kind == Expr::Kind::Unary && (value.text == "&" || value.text == "&mut")) {
            const Expr& root = place_root(value.args.front());
            const auto* b = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
            return b && b->param_borrow;
        }
        if (value.kind == Expr::Kind::Name) {
            const auto* b = scope.find(value.text);
            return b && b->param_borrow;
        }
        return false;
    }();
    mark_bound_to_local(bound);
    bound.type_id = analysis_.types.intern_type(bound);
    analysis_.locals.insert_or_assign(&st, bound);
    if (infer_ctx_) infer_ctx_->recorded_locals.push_back(&st);
    auto& binding = scope.locals.emplace(st.name, BindingType(std::move(bound), st.is_mutable, st.pos)).first->second;
    binding.param_borrow = derived_param_borrow;
    binding.constant_i8 = constant.i8_literal;
    binding.constant_i16 = constant.i16_literal;
    binding.constant_i32 = constant.i32_literal;
    binding.constant_unsigned = constant.unsigned_literal;
    binding.constant_i64 = constant.i64_literal;
    binding.constant_char = constant.char_literal;
    binding.constant_f32 = constant.f32_literal;
    return resolve_type_vars(analysis_.exprs.at(&st.values.front()).type);
}

void Checker::require_function_result(const Function& fn, const Signature& sig, const Type& actual_raw,
                                 Position pos) {
    const Type actual = resolve_type_vars(actual_raw);
    if (actual.kind == Kind::Never) return;
    reject_local_text_escape(actual, 0, pos);
    merge_text_loans(analysis_.signatures.at(&fn).returned_text, actual.text_loans);
    infer_result_from(sig.result, actual, pos);
    if (sig.result.kind == Kind::Void) {
        if (actual.kind != Kind::Void) {
            fail(pos, "E_TYPE",
                 "`" + fn.name + "` returns void but this produces " + display_type(actual) +
                     "; remove the value or declare `-> " + display_type(actual) + "`");
        }
        return;
    }
    require_signature_type(sig.result, actual, pos, "return value of `" + fn.name + "`");
}

std::string Checker::unit_advice(const Type& want, const Type& have, Position pos) {
    if (!have.quantity) {
        return "a bare f64 carries no unit; write the literal with a unit (e.g. 1.0[" +
               unit_text(want.unit) + "]) or attach one explicitly with `as " +
               type_text(want) + "`";
    }
    try {
        static_cast<void>(unit_conversion(have.unit, want.unit, pos));
    } catch (const Diagnostic& d) {
        return d.message;
    }
    return "both measure the same dimension at a different scale and Salus never converts "
           "implicitly; convert explicitly with `as " +
           type_text(want) + "`";
}

void Checker::require_assignable(const Type& raw_expected, const Type& raw_actual, Position pos,
                            const std::string& what) const {
    Type expected = resolve_type_vars(raw_expected);
    Type actual = resolve_type_vars(raw_actual);
    if (actual.kind == Kind::Never || same_type(expected, actual)) {
        require_text_representation(expected, actual, pos);
        return;
    }
    if (contains_infer_var(expected) || contains_infer_var(actual)) {
        bool unit_mismatch = false;
        if (try_unify(expected, actual, pos, &unit_mismatch)) {
            const Type unified_exp = resolve_type_vars(expected);
            const Type unified_act = resolve_type_vars(actual);
            require_text_representation(unified_exp, unified_act, pos);
            return;
        }
        if (unit_mismatch && actual.is_numeric_var() && !expected.is_numeric_var() &&
            (expected.kind == Kind::Float32 || expected.kind == Kind::Number ||
             expected.kind == Kind::Int32 || expected.kind == Kind::Int64)) {
            actual.kind = expected.kind;
            actual.infer_var = 0;
        } else {
            if (contains_infer_var(expected)) expected = materialize_default(expected, pos);
            if (contains_infer_var(actual)) actual = materialize_default(actual, pos);
            if (same_type(expected, actual)) {
                require_text_representation(expected, actual, pos);
                return;
            }
        }
    }
    if (actual.kind == Kind::Void) {
        fail(pos, "E_TYPE",
             what + " expects " + type_text(expected) +
                 ", but the expression produces no value (void)");
    }
    if (is_protected(actual) && !is_protected(expected) && expected.kind != Kind::Void) {
        fail(pos, "E_PHI",
             what + " expects unprotected " + type_text(expected) + " but receives protected " +
                 type_text(actual) +
                 "; this would leak patient data, so keep the value protected");
    }
    if (expected.kind == actual.kind) {
        switch (expected.kind) {
        case Kind::Int32: case Kind::Int64: {
            const char* advice = !expected.quantity ? "; integer quantities cannot implicitly lose their units" :
                !actual.quantity ? "; use a unit literal or attach the unit with `as`" :
                "; conversion between integer units must be explicit";
            fail(pos, "E_UNIT", what + " expects " + type_text(expected) + " but receives " + type_text(actual) + advice);
        }
        case Kind::Float32:
            fail(pos, "E_UNIT", what + " expects " + type_text(expected) + " but receives " + type_text(actual));
        case Kind::Number:
            fail(pos, "E_UNIT",
                 what + " expects " + type_text(expected) + " but receives " +
                     type_text(actual) + "; " + unit_advice(expected, actual, pos));
        case Kind::Point:
            fail(pos, "E_SPACE",
                 what + " expects " + type_text(expected) + " but receives " +
                     type_text(actual) + frame_change(actual.frame, expected.frame,
                         "; transform it explicitly", ", e.g. "));
        case Kind::Affine:
            fail(pos, "E_SPACE",
                 what + " expects " + type_text(expected) + " but receives " +
                     type_text(actual) + "; use a transform between the intended frames");
        case Kind::Array:
            // 길이가 같으면 원소 불일치로 진단을 결정한다.
            if (expected.length == actual.length) {
                require_assignable(*expected.element, *actual.element, pos, what + " element");
            }
            break;
        case Kind::Slice:
            if (expected.element && actual.element) {
                const Type& ew = leaf_type(*expected.element);
                const Type& aw = leaf_type(*actual.element);
                const bool exact_elem = same_type(*expected.element, *actual.element) &&
                                        ew.quantity == aw.quantity &&
                                        ew.owned_text == aw.owned_text &&
                                        ew.is_str_ref() == aw.is_str_ref();
                if (expected.is_mutable_slice() && !actual.is_mutable_slice()) {
                    if (exact_elem) {
                        fail(pos, "E_BORROW",
                             what + " expects `" + type_text(expected) + "` but receives `" + type_text(actual) +
                                 "`; cannot coerce shared slice to mutable slice");
                    }
                } else if (exact_elem) {
                    return;
                } else if (same_type(*expected.element, *actual.element)) {
                    if (ew.quantity != aw.quantity) {
                        fail(pos, "E_UNIT",
                             what + " expects `" + type_text(expected) + "` but receives `" + type_text(actual) +
                                 "`; slice element dimensionless units must match exactly");
                    }
                    if (ew.owned_text != aw.owned_text || ew.is_str_ref() != aw.is_str_ref()) {
                        fail(pos, "E_TYPE",
                             what + " expects `" + type_text(expected) + "` but receives `" + type_text(actual) +
                                 "`; slice element text types must match exactly (String vs str)");
                    }
                } else {
                    require_assignable(*expected.element, *actual.element, pos, what + " element");
                }
            }
            break;
        case Kind::Ref:
            if (expected.element && actual.element) {
                if (expected.mutability == Mutability::Shared && actual.mutability == Mutability::Mutable &&
                    same_type(*expected.element, *actual.element)) {
                    require_text_representation(expected, actual, pos);
                    return;
                }
                if (expected.mutability == Mutability::Mutable && actual.mutability == Mutability::Shared &&
                    same_type(*expected.element, *actual.element)) {
                    fail(pos, "E_BORROW",
                         what + " expects `&mut " + type_text(*expected.element) + "` but receives `&" +
                             type_text(*actual.element) + "`; cannot coerce shared reference to mutable reference");
                }
            }
            break;
        default:
            break;
        }
    }
    const std::string want = type_text(expected);
    const std::string have = type_text(actual);
    const Type& exp_val = expected.referent();
    const Type& act_val = actual.referent();
    std::string note = ((exp_val.kind == Kind::Struct && act_val.kind == Kind::Struct) ||
                        (exp_val.kind == Kind::RangeValue && act_val.kind == Kind::RangeValue))
        ? distinct_note(*exp_val.structure, *act_val.structure) : std::string();
    if (note.empty() && want == have)
        note = "; these are distinct types with the same spelling";
    fail(pos, "E_TYPE", what + " expects " + want + " but receives " + have + note);
}

std::string Checker::distinct_note(const StructInfo& expected, const StructInfo& actual) const {
    if (&expected == &actual || expected.decl->name != actual.decl->name) return {};
    if (expected.decl == actual.decl && expected.type_argument && actual.type_argument)
        return "; the struct type arguments must match";
    if (const Type* want = expected.vector_element()) {
        if (const Type* have = actual.vector_element()) {
            return want->kind == Kind::Struct && have->kind == Kind::Struct
                ? distinct_note(*want->structure, *have->structure) : std::string();
        }
    }
    return "; these are distinct types declared in " + module_of(expected) + " (line " +
           std::to_string(expected.decl->pos.line) + ") and " + module_of(actual) + " (line " +
           std::to_string(actual.decl->pos.line) + ")";
}

void Checker::require_signature_type(const Type& expected, const Type& actual, Position pos,
                                const std::string& what) const {
    require_assignable(expected, actual, pos, what);
    const Type& want_text = leaf_type(expected);
    if (want_text.is_text() && !want_text.owned_text && leaf_type(actual).is_owned_text())
        fail(pos, "E_TYPE", what + " would erase String ownership. Use the String type at this boundary");
    if ((expected.kind != Kind::Array || actual.kind != Kind::Array) &&
        (expected.kind != Kind::Slice || actual.kind != Kind::Slice)) return;
    // 별도로 검사되는 함수는 선언된 원소 타입만 본다.
    // f64[1]과 태그 없는 f64의 구분을 유지해야 한다.
    const Type* want = &expected;
    const Type* have = &actual;
    while (want->kind == Kind::Array || want->kind == Kind::Slice) {
        want = want->element.get();
        have = have->element.get();
    }
    if (have->quantity && !want->quantity) {
        fail(pos, "E_UNIT", what + " would erase the array element's dimensionless unit; "
             "declare the element type as f64[1]");
    }
}

void Checker::require_displayable(const Type& t, Position pos, const std::string& what) const {
    const Type& tv = t.referent();
    if (tv.kind == Kind::Struct) fail(pos, "E_TYPE", what + " needs a displayable field of " + display_type(t));
    if (tv.kind == Kind::Cell)
        fail(pos, "E_TYPE", what + " cannot display opaque Cell<i32>; display its value with `.get()`");
    if (tv.kind == Kind::Atomic) {
        fail(pos, "E_TYPE",
             what + " cannot display opaque " + display_type(t) + "; display its value with `.load()`");
    }
    if (tv.kind == Kind::Channel || tv.kind == Kind::TaskScope || tv.kind == Kind::JobPriority ||
        tv.kind == Kind::RoundingMode) {
        fail(pos, "E_TYPE", what + " cannot display opaque " + display_type(t));
    }
    if (tv.kind == Kind::Array) {
        fail(pos, "E_TYPE",
             what + " cannot display " + display_type(t) +
                 " directly; display an element such as `values[0]` or the length `values.len()`");
    }
    if (tv.kind == Kind::Slice) {
        fail(pos, "E_TYPE",
             what + " cannot display " + display_type(t) +
                 " directly; display an element such as `values[0]` or the length `values.len()`");
    }
}

Type Checker::record(const Expr& e, ExprInfo info) {
    info.parameter_default = current_function_ && current_function_->parameter_default;
    uses_owned_ = uses_owned_ || is_owned(info.type) || info.type.is_borrowed_value();
    // 이 구문들은 값을 만들기 전에 모든 인자의 평가를 끝내야 한다.
    if (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Method ||
        e.kind == Expr::Kind::Format || e.kind == Expr::Kind::Construct) {
        for (const Expr& arg : e.args) {
            if (analysis_.exprs.at(&arg).type.kind == Kind::Never) {
                info.type = simple_type(Kind::Never);
                break;
            }
        }
    }
    for (const auto& argument : info.default_arguments) {
        const auto checked = analysis_.exprs.find(&argument.second->default_expression());
        if (checked != analysis_.exprs.end() && checked->second.type.kind == Kind::Never) {
            info.type = simple_type(Kind::Never);
            break;
        }
    }
    info.type.type_id = analysis_.types.intern_type(info.type);
    Type t = info.type;
    analysis_.exprs[&e] = std::move(info);
    if (infer_ctx_ && !infer_ctx_->finalizing) infer_ctx_->recorded_exprs.push_back(&e);
    return t;
}

} // namespace salus::engine_detail
