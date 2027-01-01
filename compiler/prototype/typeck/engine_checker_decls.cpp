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
    Type result = st.kind == Statement::Kind::Let ? check_let(st, scope) :
                  st.kind == Statement::Kind::LetElse ? check_pattern_let(st, scope) :
                  st.kind == Statement::Kind::Expression ? check_effect_statement(single_value(st), scope) :
                  check_expr(single_value(st), scope);
    finalize_inference(&scope, &result, st.pos);
    check_effects(loaded_effects);
    return st.kind == Statement::Kind::Let ? resolve_type_vars(scope.locals.at(st.name)) : result;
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
    else if (e.kind == K::CodeLiteral && std::holds_alternative<std::monostate>(info.constant_scalar)) info.constant_scalar = e.args.front().text;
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
                        if (fn.fn_bound_args.size() > 2)
                            fail(bound->pos, "E_TYPE",
                                 "a parameterized `Fn<...>` bound takes at most 2 type arguments: `Fn<Param>` or `Fn<Params, Ret>`");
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
               name == "salus_rt_audit_verify_with_checkpoint_secret" ||
               name == "salus_rt_https_request_bounded_secret";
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
    Type raw_actual = check_expected(expression, Scope{}, expected);
    require_signature_type(expected, raw_actual, expression.pos, value.name);
    finalize_inference(nullptr, &raw_actual, expression.pos);
    const Type actual = raw_actual;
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


} // namespace salus::engine_detail
