#include "engine_checker.hpp"

namespace salus::engine_detail {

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
    if (infer_ctx_ && contains_infer_var(owner_type)) {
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

void Checker::align_alternatives(const Pattern& p, const Pattern& first, const Scope& names, Scope& expected) {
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
    for (auto& binding : analysis_.patterns.at(&first).bindings) {
        current.push_back(std::move(bindings.at(binding.name)));
        // 한 대안이라도 String을 빌리면 대안의 순서와 관계없이 이름 전체가 그 대여를 가진다.
        auto& shared = expected.locals.at(binding.name);
        const auto& other = names.locals.at(binding.name);
        if (!shared.text_loans.empty() || other.text_loans.empty()) continue;
        const Position declared = shared.position;
        shared = other;
        shared.position = declared;
        for (TextLoan& loan : shared.text_loans) loan.position = declared;
        binding.type = shared;
    }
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

// 참조를 대상으로 하는 구조 분해는 대상에서 값을 꺼내지 않고 안을 빌린다. 전체를 묶는 이름은 `let`을 쓴다.
bool Checker::borrowed_pattern_subject(const Type& type, const std::vector<Pattern>& patterns) {
    return type.is_borrowed_value() && patterns.front().kind != Pattern::Kind::Binding;
}

void Checker::require_reference_let(const Statement& st) const {
    if (st.is_mutable)
        fail(st.pos, "E_BORROW", "a local reference binding must be declared with `let`");
    if (in_cell_)
        fail(st.pos, "E_BORROW", "local references are not supported at the prompt");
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
        body = check_alternatives(patterns, domain, scope, false, reachable, borrowed_pattern_subject(type, patterns));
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
    const bool shared = borrowed_pattern_subject(type, st.patterns);
    Scope names = check_alternatives(st.patterns, domain, scope, false, reachable, shared);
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
    for (auto& [name, bound] : names.locals) {
        require_new_binding(name, scope, st.patterns.front().pos);
        if (shared && (bound.is_borrowed() || !bound.text_loans.empty())) {
            require_reference_let(st);
            // 패턴의 이름은 이 문장이 아니라 둘러싼 스코프에 산다.
            for (TextLoan& loan : bound.text_loans) loan.index = scope_level(scope);
        }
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
        if (const auto ait = analysis_.exprs.find(&expression);
            ait != analysis_.exprs.end() && ait->second.temp_array_slice) {
            fail(expression.pos, "E_BORROW",
                 "a slice of a temporary array literal cannot escape a match or conditional arm; bind the array to a local variable first");
        }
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
    const bool i32_range_index =
        index.kind == Kind::RangeValue && index.structure && index.structure->bounded_range() &&
        index.structure->bounded_range()->base.kind == Kind::Int32 &&
        !index.structure->bounded_range()->base.quantity;
    if (!i32_range_index) {
        require_assignable(simple_type(Kind::Int32), index, e.args[1].pos,
                           vector ? "Vec index" : (slice ? "slice index" : "array index"));
    }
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

    if (contains_infer_var(source)) {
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
