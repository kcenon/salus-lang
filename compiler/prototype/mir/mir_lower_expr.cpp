#include "mir_lower_internal.hpp"

namespace salus::mir::lower_detail {

// Phi 집계가 평문을 내주는 최소 집단 크기의 하한이다. 한두 명의 집계는 그 자체로 개인정보이므로
// 호출자가 더 낮은 임계값을 주면 슬라이스 길이와 무관하게 None을 반환한다(03 3.7, CL-72).
constexpr int phi_aggregate_cohort_floor = 3;

Index Lowerer::lower_slice_borrow(const Expr& e, Scope& scope, const detail::ExprInfo& meta) {
    const Expr& operand = e.args.front();
    const bool has_range = operand.kind == Expr::Kind::Index && operand.args.size() == 2 &&
                           operand.args[1].kind == Expr::Kind::Range;
    const Expr& base = has_range ? operand.args[0] : operand;
    const bool is_mut = e.text == "&mut";
    const detail::Type& base_detail = analysis_.exprs.at(&base).type.referent();
    const Type base_mir = types_.lower(base_detail, base.pos);
    Index base_slot = none;
    if (base.kind == Expr::Kind::Name) {
        const Index local = *scope.find(base.text);
        if (is_mut && base_detail.kind == detail::Kind::Array && !types_.owns(base_mir) &&
            fn_.slots.at(local).kind == Type::Array) {
            append(Op::ArrayDetach, base.pos, local, {local});
        }
        base_slot = local;
    } else if (base.kind == Expr::Kind::Unary && base.text == "*") {
        const detail::Type& star_inner = analysis_.exprs.at(&base.args.front()).type;
        if (!star_inner.is_ref() && engine_detail::is_box(star_inner)) {
            const Index box_slot = expression(base.args.front(), scope, true);
            if (!live_) return none;
            const detail::Type unwrapped = engine_detail::box_payload(star_inner);
            base_slot = slot(types_.lower(unwrapped, base.pos), true);
            fn_.code[append(Op::Field, base.pos, base_slot, {box_slot})].target = 0;
        } else {
            base_slot = expression(base.args.front(), scope, true);
            if (!live_) return none;
        }
    } else if (base.kind == Expr::Kind::Field || base.kind == Expr::Kind::Index) {
        std::vector<const Expr*> steps;
        const Expr* root_expr = &base;
        while (root_expr->kind == Expr::Kind::Field || root_expr->kind == Expr::Kind::Index) {
            steps.push_back(root_expr);
            root_expr = &root_expr->args.front();
        }
        std::reverse(steps.begin(), steps.end());
        const Index root_slot = root_expr->kind == Expr::Kind::Unary && root_expr->text == "*"
            ? expression(root_expr->args.front(), scope, true)
            : *scope.find(root_expr->text);
        if (!live_) return none;
        std::vector<Index> containers(steps.size() + 1, none);
        std::vector<Index> indices(steps.size(), none);
        containers[0] = root_slot;
        for (std::size_t k = 0; k < steps.size(); ++k) {
            const Expr& step = *steps[k];
            const auto& step_info = analysis_.exprs.at(&step);
            const Type step_type = types_.lower(step_info.type, step.pos);
            const Index next_slot = place_ref_slot(step_type);
            if (step.kind == Expr::Kind::Field) {
                fn_.code[append(Op::Field, step.pos, next_slot, {containers[k]})].target = step_info.field_index;
            } else {
                indices[k] = expression(step.args[1], scope);
                if (!live_) return none;
                const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                                : (seq.kind == detail::Kind::Struct && seq.structure->is_vector()
                                       ? Op::VecIndex
                                       : Op::IndexArray);
                append(get_op, step.pos, next_slot, {containers[k], indices[k]});
            }
            containers[k + 1] = next_slot;
        }
        if (is_mut && base_detail.kind == detail::Kind::Array && !types_.owns(base_mir)) {
            Index written = slot(base_mir);
            append(Op::ArrayDetach, base.pos, written, {containers.back()});
            for (std::size_t k = steps.size(); k-- > 0; ) {
                const Expr& step = *steps[k];
                if (step.kind == Expr::Kind::Field) {
                    const auto& step_info = analysis_.exprs.at(&step);
                    fn_.code[append(Op::StoreField, step.pos, none, {containers[k], written})].target =
                        step_info.field_index;
                    break;
                }
                const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                if (seq.kind == detail::Kind::Slice) {
                    append(Op::SliceSet, step.pos, none, {containers[k], indices[k], written});
                    break;
                }
                if (seq.kind == detail::Kind::Struct && seq.structure->is_vector()) {
                    append(Op::VecSet, step.pos, none, {containers[k], indices[k], written});
                    break;
                }
                const Type arr_type = fn_.slots.at(containers[k]);
                if (types_.owns(arr_type)) {
                    append(Op::ArraySet, step.pos, none, {containers[k], indices[k], written});
                    break;
                }
                const Index dst = (k == 0) ? root_slot : slot(arr_type);
                append(Op::ArraySet, step.pos, dst, {containers[k], indices[k], written});
                if (k == 0) break;
                written = dst;
            }
            Index cur = root_slot;
            for (std::size_t k = 0; k < steps.size(); ++k) {
                const Expr& step = *steps[k];
                const auto& step_info = analysis_.exprs.at(&step);
                const Type step_type = types_.lower(step_info.type, step.pos);
                const Index next_slot = place_ref_slot(step_type);
                if (step.kind == Expr::Kind::Field) {
                    fn_.code[append(Op::Field, step.pos, next_slot, {cur})].target = step_info.field_index;
                } else {
                    const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                    const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                                    : (seq.kind == detail::Kind::Struct && seq.structure->is_vector()
                                           ? Op::VecIndex
                                           : Op::IndexArray);
                    append(get_op, step.pos, next_slot, {cur, indices[k]});
                }
                cur = next_slot;
            }
            base_slot = cur;
        } else {
            base_slot = containers.back();
        }
    } else {
        base_slot = expression(base, scope, true);
        if (!live_) return none;
    }
    const auto emit_base_len = [&]() -> Index {
        if (base_detail.kind == detail::Kind::Array) {
            return integer(Type::I32, base_detail.length, e.pos);
        }
        const Index len = slot(Type::I32);
        const Op len_op = base_detail.kind == detail::Kind::Slice ? Op::SliceLen : Op::VecLen;
        append(len_op, e.pos, len, {base_slot});
        return len;
    };
    Index lo = none;
    Index hi = none;
    bool inclusive = false;
    if (has_range) {
        const Expr& range = operand.args[1];
        inclusive = is_inclusive_range(range.text);
        std::size_t arg_idx = 0;
        lo = range.range_open_start ? integer(Type::I32, 0, e.pos)
                                    : expression(range.args[arg_idx++], scope);
        if (!live_) return none;
        hi = range.range_open_end ? emit_base_len()
                                  : expression(range.args[arg_idx++], scope);
        if (!live_) return none;
    } else {
        lo = integer(Type::I32, 0, e.pos);
        hi = emit_base_len();
    }
    const Type slice_mir = types_.lower(meta.type, e.pos);
    const Index dst = slot(slice_mir, true);
    Instruction& inst = fn_.code[append(Op::MakeSlice, e.pos, dst, {base_slot, lo, hi})];
    // Bit 0: inclusive (`..=`), bit 1: mutable slice (metadata for MIR inspection).
    inst.integer = (inclusive ? 1 : 0) | (is_mut ? 2 : 0);
    return dst;
}

Index Lowerer::vector_clear(const Expr& e, Scope& scope) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index one = integer(Type::I32, 1, e.pos);
    const Index head = fn_.code.size();
    const Index len = slot(Type::I32);
    append(Op::VecLen, e.pos, len, {vector});
    const Index test = compare_branch(len, zero, e.pos, ">");
    fn_.code[test].target = fn_.code.size();
    const Index iter_mark = active_.size();
    const Index last = slot(Type::I32);
    fn_.code[append(Op::Binary, e.pos, last, {len, one})].text = "-";
    const Index removed = slot(elem_type);
    append(Op::VecRemove, e.pos, removed, {vector, last});
    close(iter_mark, e.pos);
    fn_.code[append(Op::Jump, e.pos)].target = head;
    fn_.code[test].otherwise = fn_.code.size();
    return none;
}

Index Lowerer::vector_fold(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Index init_val = expression(e.args[1], scope);
    if (!live_) return none;
    const Type acc_type = types_.lower(info.type, e.pos);
    const Index acc = slot(acc_type);
    copy(acc, init_val, e.pos);
    const auto& cb = *info.closure;
    const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
    const Index index = slot(Type::I32);
    const Index one = slot(Type::I32);
    const Index end = slot(Type::I32);
    fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
    fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
    append(Op::VecLen, e.pos, end, {vector});

    const Index head = fn_.code.size();
    const Index more = slot(Type::Bool);
    fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
    const Index test = append(Op::Branch, e.pos, none, {more});
    fn_.code[test].target = fn_.code.size();
    const Index iter_mark = active_.size();
    const Index item = slot(elem_type, true);
    append(Op::VecElement, e.pos, item, {vector, index});
    std::vector<Index> args;
    args.reserve(cb.captures.size() + 2);
    for (const auto& capture : cb.captures) args.push_back(*scope.find(capture.name));
    args.push_back(acc);
    args.push_back(item);
    const Index next_acc = slot(acc_type);
    auto& call = fn_.code[append(Op::Call, e.pos, next_acc, std::move(args))];
    call.target = ids_.at(&cb.body);
    call.local_closure_call = true;
    copy(acc, next_acc, e.pos);
    close(iter_mark, e.pos);

    fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
    fn_.code[append(Op::Jump, e.pos)].target = head;
    fn_.code[test].otherwise = fn_.code.size();
    return acc;
}

Index Lowerer::vector_quantifier(const Expr& e, Scope& scope, const detail::ExprInfo& info, bool is_any) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Index res = slot(Type::Bool);
    fn_.code[append(Op::Boolean, e.pos, res)].integer = !is_any ? 1 : 0;
    const auto& predicate = *info.closure;
    const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
    const Index index = slot(Type::I32);
    const Index one = slot(Type::I32);
    const Index end = slot(Type::I32);
    fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
    fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
    append(Op::VecLen, e.pos, end, {vector});

    const Index head = fn_.code.size();
    const Index more = slot(Type::Bool);
    fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
    const Index test = append(Op::Branch, e.pos, none, {more});
    fn_.code[test].target = fn_.code.size();
    const Index item = slot(elem_type, true);
    append(Op::VecElement, e.pos, item, {vector, index});
    std::vector<Index> args;
    args.reserve(predicate.captures.size() + 1);
    for (const auto& capture : predicate.captures) args.push_back(*scope.find(capture.name));
    args.push_back(item);
    const Index matched = slot(Type::Bool);
    auto& call = fn_.code[append(Op::Call, e.pos, matched, std::move(args))];
    call.target = ids_.at(&predicate.body);
    call.local_closure_call = true;
    const Index check_match = append(Op::Branch, e.pos, none, {matched});
    Index early_exit = none;
    if (is_any) {
        fn_.code[check_match].target = fn_.code.size();
        fn_.code[append(Op::Boolean, e.pos, res)].integer = 1;
        early_exit = append(Op::Jump, e.pos);
        fn_.code[check_match].otherwise = fn_.code.size();
    } else {
        fn_.code[check_match].otherwise = fn_.code.size();
        fn_.code[append(Op::Boolean, e.pos, res)].integer = 0;
        early_exit = append(Op::Jump, e.pos);
        fn_.code[check_match].target = fn_.code.size();
    }
    fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
    fn_.code[append(Op::Jump, e.pos)].target = head;
    const Index done = fn_.code.size();
    fn_.code[test].otherwise = done;
    fn_.code[early_exit].target = done;
    return res;
}

void Lowerer::finish_return(Position pos, Index value) {
    if (!persist_repl_bindings_) {
        std::vector<Index> params;
        for (Index i : fn_.owners) {
            if (i >= fn_.parameters) break;
            params.push_back(i);
        }
        if (!params.empty()) {
            std::reverse(params.begin(), params.end());
            append(Op::Drop, pos, none, std::move(params));
        }
    }
    append(Op::Return, pos, none, operand(value));
}

void Lowerer::exit(Index value, Position pos) {
    if (result_ != none) {
        copy(result_, value, pos);
        value = result_;
    }
    drop_from(0, pos);
    if (has_post_) {
        exits_.push_back(append(Op::Jump, pos));
    } else {
        finish_return(pos, value);
    }
    live_ = false;
}

Index Lowerer::statements(
    const std::vector<Statement>& stmts, Scope& scope, Type type, Position pos,
    bool borrowed_result) {
    // 결과는 블록 정리 후에도 살아남는다. let 바인딩도 마찬가지로 소멸자가 패닉하더라도
    // 초기화 식이 만든 임시 값보다 오래 산다.
    const Index saved = (types_.owns(type) && !borrowed_result) ? slot(type) : none;
    const Index block = active_.size();
    const Visible restore(visible_);
    Index tail = none;
    for (const Statement& st : stmts) {
        if (st.kind != Statement::Kind::LocalStructure && st.kind != Statement::Kind::LocalFunction) site(st.pos);
        if (st.kind == Statement::Kind::LetElse) {
            pattern_let(st, scope);
            if (!live_) break;
            continue;
        }
        Index local = none;
        if (st.kind == Statement::Kind::Let && analysis_.locals.at(&st).kind == detail::Kind::Closure) {
            const auto* closure = analysis_.locals.at(&st).closure;
            if (closure->access != CaptureAccess::Consume && !analysis_.passed_callbacks.contains(closure)) {
                auto& storage = closure_slots_[closure];
                storage.clear();
                for (const auto& capture : closure->captures) {
                    const Index source = *scope.find(capture.name);
                    const Index captured = slot(fn_.slots.at(source));
                    append(Op::Bind, st.pos, captured, {source});
                    storage.push_back(captured);
                }
                continue;
            }
        }
        const bool borrowed_let = st.kind == Statement::Kind::Let && analysis_.locals.at(&st).is_borrowed_value();
        if (st.kind == Statement::Kind::Let) {
            const Position init_pos = st.values.empty() ? st.pos : st.values.front().pos;
            const auto& local_type = analysis_.locals.at(&st);
            local = slot(types_.lower(local_type, init_pos), borrowed_let);
        }
        const Index temps = active_.size();
        const Index v = st.values.empty() ? none : expression(st.values.front(), scope);
        if (!live_) break;
        switch (st.kind) {
        case Statement::Kind::Let: {
            append(Op::Bind, st.pos, local, {v});
            scope.locals.emplace(st.name, local);
            if (&st == repl_root_ && repl_binding_outputs_) {
                if (persist_repl_bindings_) std::erase(active_, local);
                repl_binding_outputs_->push_back(local);
            }
            bind(st.name, local, analysis_.locals.at(&st));
            break;
        }
        case Statement::Kind::Tail: tail = v; break;
        case Statement::Kind::Expression: break;
        case Statement::Kind::LocalStructure: break;
        case Statement::Kind::LocalFunction: break;
        case Statement::Kind::LetElse: break; // 위에서 자체 임시 스코프와 함께 이미 낮춰졌다.
        case Statement::Kind::Return:
            exit(v, st.pos);
            active_.resize(block);
            return none;
        }
        if (st.kind != Statement::Kind::Tail) close(temps, st.pos);
    }
    if (live_ && saved != none) copy(saved, tail, pos);
    close(block, pos);
    return saved == none ? tail : saved;
}

Index Lowerer::branch(const Expr& e, Scope& scope, Type type, bool borrowed_result) {
    const Index condition = expression(e.args[0], scope);
    if (!live_) return none;
    const Index at = append(Op::Branch, e.pos, none, {condition});
    const Index result = slot(type, borrowed_result);
    fn_.code[at].target = fn_.code.size();
    const Index yes = expression(e.args[1], scope);
    Index skip = none;
    if (live_) {
        copy(result, yes, e.pos);
        skip = append(Op::Jump, e.pos);
    }
    fn_.code[at].otherwise = fn_.code.size();
    live_ = true;
    const Index no = e.args.size() == 3 ? expression(e.args[2], scope) : none;
    if (live_) copy(result, no, e.pos);
    if (skip != none) {
        fn_.code[skip].target = fn_.code.size();
        live_ = true;
    }
    return result;
}

Index Lowerer::compare_branch(Index subject, Index literal, Position pos, const char* op) {
    const Index test = slot(Type::Bool);
    fn_.code[append(Op::Binary, pos, test, {subject, literal})].text = op;
    return append(Op::Branch, pos, none, {test});
}

Index Lowerer::pattern_branch(Index subject, const Pattern& p, std::int32_t bound, const char* op) {
    const bool boolean = p.kind == Pattern::Kind::Boolean;
    const Type subject_type = fn_.slots.at(subject);
    const Index literal = slot(boolean ? Type::Bool : subject_type);
    fn_.code[append(boolean ? Op::Boolean : Op::Integer, p.pos, literal)].integer = bound;
    return compare_branch(subject, literal, p.pos, op);
}

void Lowerer::patch_misses(std::vector<Index>& branches) {
    for (Index at : branches) fn_.code[at].otherwise = fn_.code.size();
    branches.clear();
}

bool Lowerer::nested_pattern(const Pattern& pattern) const {
    return std::ranges::any_of(pattern.fields, [&](const PatternField& field) {
        return analysis_.tests_pattern_value(field.pattern);
    });
}

Index Lowerer::borrowed_payload(Index subject, detail::PatternStep step, Position pos) {
    const Index dst = slot(types_.lower(step.type(), pos), true);
    auto& load = fn_.code[append(Op::Field, pos, dst, {subject})];
    load.target = step.slot();
    if (step.variant) load.integer = step.variant->tag;
    return dst;
}

Index Lowerer::test_scalar(Index subject, const Pattern& p, std::vector<Index>& misses) {
    if (p.kind == Pattern::Kind::String) {
        const Index literal = slot(Type::Text);
        fn_.code[append(Op::String, p.pos, literal)].text = p.literal;
        return compare_branch(subject, literal, p.pos, "==");
    }
    if (p.lo != p.hi) {
        const Index lower = pattern_branch(subject, p, p.lo, ">=");
        fn_.code[lower].target = fn_.code.size();
        misses.push_back(lower);
    }
    return pattern_branch(subject, p, p.hi, p.lo == p.hi ? "==" : "<=");
}

void Lowerer::test_variant(Index subject, Index tag, const Pattern& p, std::vector<Index>& misses) {
    const auto& info = analysis_.patterns.at(&p);
    const auto test = pattern_branch(tag, p, info.variant->tag, "==");
    fn_.code[test].target = fn_.code.size();
    misses.push_back(test);
    for (std::size_t i = 0; i < p.fields.size(); ++i) {
        const Pattern& child = p.fields[i].pattern;
        if (!analysis_.tests_pattern_value(child)) continue;
        const std::size_t field = info.fields[i];
        const Index value = borrowed_payload(subject, {info.variant, field}, child.pos);
        if (analysis_.pattern_variant(child)) {
            test_variant(value, pattern_tag(info.variant->fields[field], value, child.pos), child, misses);
        } else {
            const Index last = test_scalar(value, child, misses);
            fn_.code[last].target = fn_.code.size();
            misses.push_back(last);
        }
    }
}

void Lowerer::match_patterns(Index value, Index subject, const std::vector<Pattern>& patterns, std::vector<Index>& misses) {
    std::vector<Index> hits;
    std::vector<Index> jumps;
    for (const Pattern& p : patterns) {
        patch_misses(misses);
        if (!analysis_.tests_pattern_value(p)) break;
        if (nested_pattern(p)) {
            test_variant(value, subject, p, misses);
            jumps.push_back(append(Op::Jump, p.pos));
            continue;
        }
        Index hit;
        if (const auto* variant = analysis_.pattern_variant(p)) {
            hit = pattern_branch(subject, p, variant->tag, "==");
        } else {
            hit = test_scalar(subject, p, misses);
        }
        hits.push_back(hit);
        misses.push_back(hit);
    }
    for (Index at : hits) fn_.code[at].target = fn_.code.size();
    for (Index at : jumps) fn_.code[at].target = fn_.code.size();
}

Index Lowerer::pattern_tag(const Expr& init, Index subject) {
    return pattern_tag(analysis_.exprs.at(&init).type, subject, init.pos);
}

Index Lowerer::pattern_tag(const detail::Type& raw_t, Index subject, Position pos) {
    const detail::Type& t = raw_t.referent();
    if (t.kind != detail::Kind::Struct || t.structure->variants.empty()) return subject;
    const Index tag = slot(Type::I32);
    fn_.code[append(Op::Field, pos, tag, {subject})].target = 0;
    return tag;
}

std::vector<Index> Lowerer::binding_slots(const Pattern& p, bool guard, Index subject) {
    std::vector<Index> slots;
    const auto entry = analysis_.patterns.find(&p);
    if (entry != analysis_.patterns.end()) for (const auto& b : entry->second.bindings) {
        slots.push_back(guard && b.path.empty() ? subject : slot(types_.lower(b.type, p.pos), guard));
    }
    return slots;
}

void Lowerer::publish_bindings(const Pattern& first, const std::vector<Index>& slots, Scope& scope) {
    for (Index i = 0; i < slots.size(); ++i) {
        const auto& b = analysis_.patterns.at(&first).bindings[i];
        scope.locals.emplace(b.name, slots[i]);
        bind(b.name, slots[i], b.type);
    }
}

void Lowerer::project(const std::vector<Pattern>& patterns, const std::vector<Index>& slots, Index subject, Index tag, bool guard) {
    if (slots.empty()) return;
    // 대안들은 같은 지역 변수를 공유하지만 서로 다른 오프셋을 투영할 수 있다.
    std::vector<Index> exits;
    for (const Pattern& p : patterns) {
        const auto& info = analysis_.patterns.at(&p);
        if (p.kind == Pattern::Kind::Binding) {
            if (slots.front() != subject) copy(slots.front(), subject, p.pos);
            break;
        }
        std::vector<Index> misses;
        if (info.variant && &p != &patterns.back()) test_variant(subject, tag, p, misses);
        for (Index i = 0; i < slots.size(); ++i) {
            const Index dst = slots[i];
            const Type dst_t = fn_.slots.at(dst);
            const bool move = !guard && types_.owns(dst_t);
            const auto& path = info.bindings[i].path;
            Index parent = subject;
            for (std::size_t depth = 0; depth + 1 < path.size(); ++depth)
                parent = borrowed_payload(parent, path[depth], p.pos);
            const auto& leaf = path.back();
            if (dst_t.kind == Type::Ref && !info.bindings[i].type.is_mut()) {
                const Type elem_t = types_.ref_element(dst_t);
                const Index val_slot = slot(elem_t, true);
                auto& load = fn_.code[append(Op::Field, p.pos, val_slot, {parent})];
                load.target = leaf.slot();
                if (leaf.variant) load.integer = leaf.variant->tag;
                append(Op::RefAddress, p.pos, dst, {val_slot});
            } else {
                auto& load = fn_.code[append(move ? Op::TakeField : Op::Field, p.pos, dst, {parent})];
                load.target = leaf.slot();
                if (leaf.variant) load.integer = leaf.variant->tag;
            }
        }
        if (!misses.empty()) {
            exits.push_back(append(Op::Jump, p.pos));
            patch_misses(misses);
        }
        if (!info.variant) break;
    }
    for (Index at : exits) fn_.code[at].target = fn_.code.size();
}

void Lowerer::pattern_let(const Statement& st, Scope& scope) {
    const auto slots = binding_slots(st.patterns.front());
    const Index temps = active_.size(); // 바인딩된 지역 변수는 초기화 식 정리 후에도 살아남는다.
    const Expr& init = st.values.front();
    const Index subject = expression(init, scope);
    if (!live_) return;
    const Index tag = pattern_tag(init, subject);
    std::vector<Index> misses;
    if (st.values.size() == 2) match_patterns(subject, tag, st.patterns, misses);
    project(st.patterns, slots, subject, tag, false);
    drop_from(temps, st.pos);
    if (!misses.empty()) {
        const Index success = append(Op::Jump, st.pos);
        patch_misses(misses);
        drop_from(temps, st.pos);
        active_.resize(temps);
        expression(st.values[1], scope); // 실패 경로는 발산하며 바깥 이름만 본다.
        fn_.code[success].target = fn_.code.size();
        live_ = true;
    }
    active_.resize(temps);
    publish_bindings(st.patterns.front(), slots, scope);
    if (&st == repl_root_ && repl_binding_outputs_) {
        for (Index s : slots) {
            if (persist_repl_bindings_) std::erase(active_, s);
            repl_binding_outputs_->push_back(s);
        }
    }
}

Index Lowerer::match(const Expr& e, Scope& scope, Type type, bool borrowed_result) {
    const bool conditional = e.kind == Expr::Kind::IfLet;
    const bool shared = analysis_.exprs.at(&e.args.front()).type.is_borrowed_value();
    Index result = conditional ? slot(type, borrowed_result) : none;
    const Index head = active_.size();
    const Index subject = expression(e.args.front(), scope);
    if (!live_) return none;
    if (e.arms.empty()) {
        append(Op::Unreachable, e.pos);
        live_ = false;
        return none;
    }
    const Index tag = pattern_tag(e.args.front(), subject);
    if (!conditional) result = slot(type, borrowed_result);
    std::vector<Index> exits, misses;
    for (const MatchArm& arm : e.arms) {
        patch_misses(misses);
        // 완전성 검사는 마지막 arm에 도달하면 일치함을 증명한다.
        const bool fallback = &arm == &e.arms.back();
        if (!fallback) match_patterns(subject, tag, arm.patterns, misses);
        else if (conditional) drop_from(head, e.pos);
        if (arm.guard) {
            const Visible restore(visible_);
            Scope local{&scope, {}};
            const auto slots = binding_slots(arm.patterns.front(), true, subject);
            project(arm.patterns, slots, subject, tag, true);
            publish_bindings(arm.patterns.front(), slots, local);
            const Expr& guard = e.args[*arm.guard];
            site(guard.pos);
            const Index value = expression(guard, local);
            if (live_) {
                const Index at = append(Op::Branch, guard.pos, none, {value});
                fn_.code[at].target = fn_.code.size();
                misses.push_back(at);
            }
        }
        if (live_) {
            const Visible restore(visible_);
            Scope local{&scope, {}};
            const Index mark = active_.size();
            const auto slots = binding_slots(arm.patterns.front(), shared, subject);
            project(arm.patterns, slots, subject, tag, shared);
            publish_bindings(arm.patterns.front(), slots, local);
            const Expr& body = e.args[arm.value];
            if (!(e.implicit_else && fallback)) site(body.pos);
            const Index value = expression(body, local);
            if (live_) copy(result, value, body.pos);
            if (conditional || !slots.empty()) close(mark, body.pos);
            if (live_) {
                if (conditional && !fallback) drop_from(head, body.pos);
                exits.push_back(append(Op::Jump, body.pos));
            }
        }
        live_ = !misses.empty();
        if (!live_) break;
    }
    for (Index at : exits) fn_.code[at].target = fn_.code.size();
    live_ = !exits.empty();
    if (conditional) active_.resize(head);
    return result;
}

Index Lowerer::logical(const Expr& e, Scope& scope) {
    const Index left = expression(e.args[0], scope);
    if (!live_) return none;
    const Index result = slot(Type::Bool);
    copy(result, left, e.pos); // 왼쪽 값은 우회 경로에서의 결과이기도 하다.
    const Index at = append(Op::Branch, e.pos, none, {left});
    const Index rhs = fn_.code.size();
    // 오른쪽 임시 값은 둘러싼 문장에 속한다. 우회된
    // 소유 슬롯은 빈 채로 남고 일반 문장 정리는 이를 건너뛴다.
    const Index right = expression(e.args[1], scope);
    if (live_) copy(result, right, e.pos);
    const Index end = fn_.code.size();
    const bool conjunction = e.text == "&&";
    fn_.code[at].target = conjunction ? rhs : end;
    fn_.code[at].otherwise = conjunction ? end : rhs;
    live_ = true; // 반환하는 오른쪽 피연산자라도 우회 경로는 살아 있게 남긴다.
    return result;
}

std::string Lowerer::display_unit(const Expr& shown_expr) const {
    return unit_suffix(analysis_.exprs.at(&shown_expr).type);
}

Index Lowerer::integer(Type type, std::int64_t value, Position pos) {
    const Index dst = slot(type);
    fn_.code[append(Op::Integer, pos, dst)].integer = value;
    return dst;
}

Index Lowerer::make_variant(Type type, std::int32_t tag, std::vector<Index> payload, Position pos) {
    payload.insert(payload.begin(), integer(Type::I32, tag, pos));
    const Index dst = slot(type);
    fn_.code[append(Op::MakeStruct, pos, dst, std::move(payload))].integer = tag;
    return dst;
}

Index Lowerer::float32(float value, Position pos) {
    const Index dst = slot(Type::F32);
    fn_.code[append(Op::Float, pos, dst)].number32 = value;
    return dst;
}

Index Lowerer::code_parse(const Expr& e, Scope& scope, Type type, std::int32_t system) {
    const Index text = expression(e.args.front(), scope);
    if (!live_) return none;
    const Index result = slot(type);
    const Index ok = slot(Type::Bool);
    fn_.code[append(Op::CodeValid, e.pos, ok, {text})].integer = system;
    const Index branch = append(Op::Branch, e.pos, none, {ok});
    fn_.code[branch].target = fn_.code.size();
    const Index mark = active_.size();
    copy(result, make_variant(type, 0, {text}, e.pos), e.pos);
    close(mark, e.pos);
    const Index end_ok = append(Op::Jump, e.pos);

    fn_.code[branch].otherwise = fn_.code.size();
    const Type parse_error = types_.lower(detail::parse_error_type(), e.pos);
    const Index invalid = make_variant(parse_error, 0, {}, e.pos);
    copy(result, make_variant(type, 1, {invalid}, e.pos), e.pos);
    close(mark, e.pos);
    fn_.code[end_ok].target = fn_.code.size();
    return result;
}

Index Lowerer::integer_unit_convert(const Expr& e, Scope& scope, Type type, const detail::ExprInfo& meta) {
    const Index value = expression(e.args.front(), scope);
    if (!live_) return none;
    const bool round = meta.method == detail::Method::RoundConvert;
    std::vector<Index> operands{value};
    if (round) {
        const Index mode = expression(e.args[1], scope);
        if (!live_) return none;
        operands.push_back(mode);
    }
    const Type target = fn_.slots.at(value);
    const Index result = slot(type);
    const Index ok = slot(Type::Bool);
    auto& ok_inst = fn_.code[append(Op::IntUnitConvertOk, e.pos, ok, operands)];
    ok_inst.unit_ratio_num = meta.unit_ratio_num;
    ok_inst.unit_ratio_den = meta.unit_ratio_den;
    ok_inst.integer = meta.unit_ratio_overflow;

    const Index branch = append(Op::Branch, e.pos, none, {ok});
    fn_.code[branch].target = fn_.code.size();
    const Index mark = active_.size();
    const Index converted = slot(target);
    auto& val_inst = fn_.code[append(Op::IntUnitConvertValue, e.pos, converted, std::move(operands))];
    val_inst.unit_ratio_num = meta.unit_ratio_num;
    val_inst.unit_ratio_den = meta.unit_ratio_den;
    val_inst.integer = meta.unit_ratio_overflow;
    copy(result, make_variant(type, 0, {converted}, e.pos), e.pos);
    close(mark, e.pos);
    const Index end_ok = append(Op::Jump, e.pos);

    fn_.code[branch].otherwise = fn_.code.size();
    copy(result, make_variant(type, 1, {}, e.pos), e.pos);
    close(mark, e.pos);
    fn_.code[end_ok].target = fn_.code.size();
    return result;
}

Index Lowerer::checked_div(const Expr& e, Scope& scope, Type type) {
    const Index lhs = expression(e.args[0], scope);
    if (!live_) return none;
    const Index rhs = expression(e.args[1], scope);
    if (!live_) return none;
    const Type scalar = fn_.slots.at(lhs);
    const Index result = slot(type);
    const Index mark = active_.size();

    if (scalar == Type::F64 || scalar == Type::F32) {
        Index zero = none;
        if (scalar == Type::F32) {
            zero = float32(0.0f, e.pos);
        } else {
            zero = slot(Type::F64);
            fn_.code[append(Op::Float, e.pos, zero)].number = 0.0;
        }
        const Index lt = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, lt, {rhs, zero})].text = "<";
        const Index br_lt = append(Op::Branch, e.pos, none, {lt});

        fn_.code[br_lt].otherwise = fn_.code.size();
        const Index gt = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, gt, {rhs, zero})].text = ">";
        const Index br_gt = append(Op::Branch, e.pos, none, {gt});

        const Index div_pc = fn_.code.size();
        fn_.code[br_lt].target = div_pc;
        fn_.code[br_gt].target = div_pc;
        const Index q = slot(scalar);
        auto& d_inst = fn_.code[append(Op::Binary, e.pos, q, {lhs, rhs})];
        d_inst.text = "/";
        d_inst.integer = 1;
        Index q64 = q;
        if (scalar == Type::F32) {
            q64 = slot(Type::F64);
            append(Op::ToFloat, e.pos, q64, {q});
        }
        const Index fin = slot(Type::Bool);
        append(Op::FloatIsFinite, e.pos, fin, {q64});
        const Index br_fin = append(Op::Branch, e.pos, none, {fin});

        fn_.code[br_fin].target = fn_.code.size();
        copy(result, make_variant(type, 0, {q}, e.pos), e.pos);
        close(mark, e.pos);
        const Index end_some = append(Op::Jump, e.pos);

        const Index none_pc = fn_.code.size();
        fn_.code[br_gt].otherwise = none_pc;
        fn_.code[br_fin].otherwise = none_pc;
        copy(result, make_variant(type, 1, {}, e.pos), e.pos);
        close(mark, e.pos);
        fn_.code[end_some].target = fn_.code.size();
        return result;
    }

    const Index zero = integer(scalar, 0, e.pos);
    const Index nz = slot(Type::Bool);
    fn_.code[append(Op::Binary, e.pos, nz, {rhs, zero})].text = "!=";
    const Index br_nz = append(Op::Branch, e.pos, none, {nz});

    Index br_ov = none;
    const bool is_signed =
        scalar == Type::I8 || scalar == Type::I16 || scalar == Type::I32 || scalar == Type::I64;
    if (is_signed) {
        std::int64_t min_val = 0;
        if (scalar == Type::I8) min_val = -128;
        else if (scalar == Type::I16) min_val = -32768;
        else if (scalar == Type::I32) min_val = -2147483648LL;
        else min_val = std::numeric_limits<std::int64_t>::min();

        fn_.code[br_nz].target = fn_.code.size();
        const Index min_slot = integer(scalar, min_val, e.pos);
        const Index is_min = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, is_min, {lhs, min_slot})].text = "==";
        const Index br_min = append(Op::Branch, e.pos, none, {is_min});

        fn_.code[br_min].target = fn_.code.size();
        const Index neg1 = integer(scalar, -1, e.pos);
        const Index is_neg1 = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, is_neg1, {rhs, neg1})].text = "==";
        br_ov = append(Op::Branch, e.pos, none, {is_neg1});

        const Index div_pc = fn_.code.size();
        fn_.code[br_min].otherwise = div_pc;
        fn_.code[br_ov].otherwise = div_pc;
    } else {
        fn_.code[br_nz].target = fn_.code.size();
    }

    const Index q = slot(scalar);
    fn_.code[append(Op::Binary, e.pos, q, {lhs, rhs})].text = "/";
    copy(result, make_variant(type, 0, {q}, e.pos), e.pos);
    close(mark, e.pos);
    const Index end_some = append(Op::Jump, e.pos);

    const Index none_pc = fn_.code.size();
    fn_.code[br_nz].otherwise = none_pc;
    if (br_ov != none) fn_.code[br_ov].target = none_pc;
    copy(result, make_variant(type, 1, {}, e.pos), e.pos);
    close(mark, e.pos);
    fn_.code[end_some].target = fn_.code.size();
    return result;
}

Index Lowerer::bounded_range_from_str(const Expr& e, Scope& scope, Type type, const detail::BoundedRange& range) {
    const Index text = expression(e.args.front(), scope);
    if (!live_) return none;
    std::int32_t scalar_kind = -1;
    switch (range.base.kind) {
    case detail::Kind::UInt8: scalar_kind = 0; break;
    case detail::Kind::UInt16: scalar_kind = 1; break;
    case detail::Kind::UInt32: scalar_kind = 2; break;
    case detail::Kind::Int32: scalar_kind = 3; break;
    case detail::Kind::Int64: scalar_kind = 4; break;
    case detail::Kind::Float32: scalar_kind = 5; break;
    case detail::Kind::Int8: scalar_kind = 6; break;
    case detail::Kind::Int16: scalar_kind = 7; break;
    default: unsupported(e.pos, "range deserialization");
    }
    const Index result = slot(type);
    const Index ok = slot(Type::Bool);
    fn_.code[append(Op::TextParseIntOk, e.pos, ok, {text})].integer = scalar_kind;
    const Index parsed_branch = append(Op::Branch, e.pos, none, {ok});
    fn_.code[parsed_branch].target = fn_.code.size();

    const Type base = types_.lower(range.base, e.pos);
    const Index raw = slot(base);
    fn_.code[append(Op::TextParseIntValue, e.pos, raw, {text})].integer = scalar_kind;
    Index minimum, maximum;
    bool inclusive = true;
    if (const auto* floating = std::get_if<detail::RangeBounds<float>>(&range.bounds)) {
        minimum = float32(floating->lower, e.pos);
        maximum = float32(floating->upper, e.pos);
        inclusive = floating->inclusive;
    } else {
        const auto& bounds = std::get<detail::RangeBounds<std::int64_t>>(range.bounds);
        minimum = integer(base, bounds.lower, e.pos);
        maximum = integer(base, bounds.upper, e.pos);
        inclusive = bounds.inclusive;
    }
    const Index low = compare_branch(raw, minimum, e.pos, ">=");
    fn_.code[low].target = fn_.code.size();
    const Index high = compare_branch(raw, maximum, e.pos, inclusive ? "<=" : "<");
    fn_.code[high].target = fn_.code.size();
    const Index mark = active_.size();
    copy(result, make_variant(type, 0, {raw}, e.pos), e.pos);
    close(mark, e.pos);
    const Index end_ok = append(Op::Jump, e.pos);

    fn_.code[low].otherwise = fn_.code[high].otherwise = fn_.code.size();
    const Type parse_error = types_.lower(detail::parse_error_type(), e.pos);
    const Index oob = make_variant(parse_error, 1, {}, e.pos);
    copy(result, make_variant(type, 1, {oob}, e.pos), e.pos);
    close(mark, e.pos);
    const Index end_oob = append(Op::Jump, e.pos);

    fn_.code[parsed_branch].otherwise = fn_.code.size();
    const Index invalid = make_variant(parse_error, 0, {}, e.pos);
    copy(result, make_variant(type, 1, {invalid}, e.pos), e.pos);
    close(mark, e.pos);
    fn_.code[end_ok].target = fn_.code[end_oob].target = fn_.code.size();
    return result;
}

Index Lowerer::checked_range(const Expr& e, Scope& scope, Type type, const detail::BoundedRange* range) {
    const Index input = expression(e.args.front(), scope);
    if (!live_) return none;
    const Index result = slot(type);
    Index minimum, maximum;
    bool inclusive = true;
    if (!range) {
        minimum = integer(Type::I32, 0, e.pos);
        maximum = integer(Type::I32, 255, e.pos);
    } else if (const auto* floating = std::get_if<detail::RangeBounds<float>>(&range->bounds)) {
        minimum = float32(floating->lower, e.pos);
        maximum = float32(floating->upper, e.pos);
        inclusive = floating->inclusive;
    } else {
        const auto& bounds = std::get<detail::RangeBounds<std::int64_t>>(range->bounds);
        const Type base = fn_.slots.at(input);
        minimum = integer(base, bounds.lower, e.pos);
        maximum = integer(base, bounds.upper, e.pos);
        inclusive = bounds.inclusive;
    }
    const Index low = compare_branch(input, minimum, e.pos, ">=");
    fn_.code[low].target = fn_.code.size();
    const Index high = compare_branch(input, maximum, e.pos, inclusive ? "<=" : "<");
    fn_.code[high].target = fn_.code.size();
    const Index mark = active_.size();
    Index value = input;
    if (!range) {
        value = slot(Type::U8);
        append(Op::NarrowI32U8, e.pos, value, {input});
    }
    copy(result, make_variant(type, 0, {value}, e.pos), e.pos);
    close(mark, e.pos);
    const Index end = append(Op::Jump, e.pos);

    fn_.code[low].otherwise = fn_.code[high].otherwise = fn_.code.size();
    const Type error = types_.lower(detail::checked_error_type(), e.pos);
    const Index file = integer(Type::I64, e.pos.file, e.pos);
    const Index line = integer(Type::I64, e.pos.line, e.pos);
    const Index column = integer(Type::I64, e.pos.column, e.pos);
    const Index problem = make_variant(error, 0, {file, line, column}, e.pos);
    copy(result, make_variant(type, 1, {problem}, e.pos), e.pos);
    close(mark, e.pos);
    fn_.code[end].target = fn_.code.size();
    return result;
}

Index Lowerer::propagate(const Expr& e, Scope& scope, Type type) {
    const Expr& operand = e.args.front();
    const Index value = expression(operand, scope);
    if (!live_) return none;
    return unwrap_result(operand, value, type, e.pos);
}

Index Lowerer::unwrap_result(const Expr& operand, Index value, Type type, Position pos) {
    const Index tag = pattern_tag(operand, value);
    const Index ok = integer(Type::I32, 0, pos);
    const Index test = compare_branch(tag, ok, pos, "==");

    fn_.code[test].otherwise = fn_.code.size();
    const Index mark = active_.size();
    Index err = value;
    if (fn_.slots.at(value) != fn_.result) {
        const auto& result = *analysis_.exprs.at(&operand).type.structure;
        const Index error = slot(types_.lower(detail::result_error_type(result), pos));
        auto& field = fn_.code[append(Op::TakeField, pos, error, {value})];
        field.target = 1;
        field.integer = 1;
        err = make_variant(fn_.result, 1, {error}, pos);
    }
    exit(err, pos);
    active_.resize(mark);

    fn_.code[test].target = fn_.code.size();
    live_ = true;
    if (type == Type::Unit) return none;
    return take_first_payload(value, type, pos);
}

Index Lowerer::take_first_payload(Index value, Type type, Position pos) {
    const Index success = slot(type);
    auto& extract = fn_.code[append(types_.owns(type) ? Op::TakeField : Op::Field, pos, success, {value})];
    extract.target = 1;
    extract.integer = 0;
    return success;
}

Index Lowerer::coalesce(const Expr& e, Scope& scope, Type type) {
    const Expr& operand = e.args.front();
    const Index value = expression(operand, scope);
    if (!live_) return none;
    const Index result = slot(type);
    const Index tag = pattern_tag(operand, value);
    const Index some = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, some, e.pos, "==");
    fn_.code[test].target = fn_.code.size();
    copy(result, take_first_payload(value, type, e.pos), e.pos);
    const Index skip = append(Op::Jump, e.pos);
    fn_.code[test].otherwise = fn_.code.size();
    const Index fallback = expression(e.args.back(), scope);
    if (live_) copy(result, fallback, e.pos);
    fn_.code[skip].target = fn_.code.size();
    live_ = true; // 우변이 언제나 반환해도 Some 간선은 계산을 이어 간다.
    return result;
}

Index Lowerer::optional_chain(const Expr& e, Scope& scope, Type type) {
    const Expr& receiver = e.args.front();
    const Index carrier = expression(receiver, scope);
    if (!live_) return none;
    const auto& checked = analysis_.exprs.at(&e);
    const auto& input = *analysis_.exprs.at(&receiver).type.structure;
    Scope active{&scope, {}};
    if (checked.propagation_result) {
        const Type payload = types_.lower(detail::result_success_type(input), e.pos);
        active.locals.emplace(std::string(), unwrap_result(receiver, carrier, payload, e.pos));
        return expression(e.args.back(), active);
    }
    const Type payload = types_.lower(detail::option_payload(input), e.pos);
    const Index result = slot(type);
    const Index tag = pattern_tag(receiver, carrier);
    const Index some = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, some, e.pos, "==");
    fn_.code[test].target = fn_.code.size();
    active.locals.emplace(std::string(), take_first_payload(carrier, payload, e.pos));
    Index value = expression(e.args.back(), active);
    Index skip = none;
    if (live_) {
        if (checked.chain_wraps) value = make_variant(type, 0, {value}, e.pos);
        copy(result, value, e.pos);
        skip = append(Op::Jump, e.pos);
    }
    fn_.code[test].otherwise = fn_.code.size();
    live_ = true; // None 간선은 성공 갈래의 탈출과 무관하다.
    copy(result, make_variant(type, 1, {}, e.pos), e.pos);
    if (skip != none) fn_.code[skip].target = fn_.code.size();
    return result;
}

void Lowerer::emit_value_equal(const detail::Type& raw_type, Index a, Index b, Index result, Position pos, bool equal_op) {
    const detail::Type& type = raw_type.referent();
    if (detail::is_unit_enum(type)) {
        const Index ta = pattern_tag(type, a, pos);
        const Index tb = pattern_tag(type, b, pos);
        fn_.code[append(Op::Binary, pos, result, {ta, tb})].text = equal_op ? "==" : "!=";
        return;
    }
    if (detail::is_option(type)) {
        const Index ta = pattern_tag(type, a, pos);
        const Index tb = pattern_tag(type, b, pos);
        const Index same_tag = compare_branch(ta, tb, pos, "==");
        fn_.code[same_tag].target = fn_.code.size();
        const Index some = integer(Type::I32, 0, pos);
        const Index is_some = compare_branch(ta, some, pos, "==");
        fn_.code[is_some].target = fn_.code.size();
        const detail::PatternStep step{&type.structure->variants.front(), 0};
        const Index pa = borrowed_payload(a, step, pos);
        const Index pb = borrowed_payload(b, step, pos);
        emit_value_equal(detail::option_payload(*type.structure), pa, pb, result, pos, equal_op);
        const Index some_end = append(Op::Jump, pos);
        fn_.code[is_some].otherwise = fn_.code.size();
        fn_.code[append(Op::Boolean, pos, result)].integer = equal_op;
        const Index none_end = append(Op::Jump, pos);
        fn_.code[same_tag].otherwise = fn_.code.size();
        fn_.code[append(Op::Boolean, pos, result)].integer = !equal_op;
        fn_.code[some_end].target = fn_.code[none_end].target = fn_.code.size();
        return;
    }
    if (detail::is_checked_result(type)) {
        const Index ta = pattern_tag(type, a, pos);
        const Index tb = pattern_tag(type, b, pos);
        const Index same_tag = compare_branch(ta, tb, pos, "==");
        fn_.code[same_tag].target = fn_.code.size();
        const Index ok = integer(Type::I32, 0, pos);
        const Index is_ok = compare_branch(ta, ok, pos, "==");
        fn_.code[is_ok].target = fn_.code.size();
        const detail::Type& ok_type = detail::result_success_type(*type.structure);
        if (ok_type.kind == detail::Kind::Void) {
            fn_.code[append(Op::Boolean, pos, result)].integer = equal_op;
        } else {
            const detail::PatternStep ok_step{&type.structure->variants.front(), 0};
            const Index pa = borrowed_payload(a, ok_step, pos);
            const Index pb = borrowed_payload(b, ok_step, pos);
            emit_value_equal(ok_type, pa, pb, result, pos, equal_op);
        }
        const Index ok_end = append(Op::Jump, pos);
        fn_.code[is_ok].otherwise = fn_.code.size();
        const detail::PatternStep err_step{&type.structure->variants.at(1), 0};
        const Index ea = borrowed_payload(a, err_step, pos);
        const Index eb = borrowed_payload(b, err_step, pos);
        emit_value_equal(detail::result_error_type(*type.structure), ea, eb, result, pos, equal_op);
        const Index err_end = append(Op::Jump, pos);
        fn_.code[same_tag].otherwise = fn_.code.size();
        fn_.code[append(Op::Boolean, pos, result)].integer = !equal_op;
        fn_.code[ok_end].target = fn_.code[err_end].target = fn_.code.size();
        return;
    }
    fn_.code[append(Op::Binary, pos, result, {a, b})].text = equal_op ? "==" : "!=";
}

Index Lowerer::value_comparison(const Expr& e, Scope& scope) {
    Index left = expression(e.args.front(), scope, true);
    if (!live_) return none;
    Index right = expression(e.args.back(), scope, true);
    if (!live_) return none;
    const Index result = slot(Type::Bool);
    emit_value_equal(analysis_.exprs.at(&e.args.front()).type, left, right, result, e.pos, e.text == "==");
    return result;
}

Index Lowerer::default_argument(const salus::Function& value, bool predicate) {
    Scope declared;
    const bool previous = std::exchange(default_predicate_, default_predicate_ || predicate);
    const Index caller_scope = std::exchange(visible_, none);
    const Index result = expression(value.default_expression(), declared);
    visible_ = caller_scope;
    default_predicate_ = previous;
    return result;
}

Index Lowerer::await_future(const Expr& e, Scope& scope, Type result, const detail::ClosureInfo& closure) {
    const Index source = expression(e.args.front(), scope);
    if (!live_) return none;
    const auto& captures = closure.future->info.fields;
    std::vector<Index> arguments;
    for (std::size_t i = 0; i < captures.size(); ++i) {
        const Type type = types_.lower(captures[i], e.pos);
        const Index argument = slot(type);
        const Op op = types_.owns(type) ? Op::TakeField : Op::Field;
        fn_.code[append(op, e.pos, argument, {source})].target = i;
        arguments.push_back(argument);
    }
    const Index dst = slot(result);
    auto& call = fn_.code[append(Op::Call, e.pos, dst, std::move(arguments))];
    call.target = ids_.at(&closure.body);
    call.local_closure_call = true;
    check(e.pos);
    return dst;
}

Index Lowerer::expression(const Expr& e, Scope& scope, bool borrow) {
    using K = Expr::Kind;
    using B = detail::Builtin;
    const detail::ExprInfo& meta = analysis_.exprs.at(&e);
    const Type type = types_.lower(meta.type, e.pos);
    if (meta.type.kind == detail::Kind::FnPtr && meta.callee &&
        (e.kind == K::Name || e.kind == K::Closure)) {
        const Index dst = slot(type);
        fn_.code[append(Op::FnRef, e.pos, dst)].target = ids_.at(meta.callee);
        return dst;
    }
    if (e.kind == K::Propagate) return propagate(e, scope, type);
    if (e.kind == K::Coalesce) return coalesce(e, scope, type);
    if (e.kind == K::OptionalChain) return optional_chain(e, scope, type);
    if (e.kind == K::ChainValue) return *scope.find(e.text);
    if (e.kind == K::AsyncMove || e.kind == K::MoveClosure || e.kind == K::Closure) {
        std::vector<Index> captures;
        for (const auto& capture : meta.closure->captures) captures.push_back(*scope.find(capture.name));
        const Index value = slot(type);
        append(Op::MakeStruct, e.pos, value, std::move(captures));
        return value;
    }
    if (e.kind == K::Await && meta.closure) return await_future(e, scope, type, *meta.closure);
    if (e.kind == K::Binary && is_comparison(e.text)) {
        const detail::Type& lhs_type = analysis_.exprs.at(&e.args.front()).type;
        if (detail::is_option(lhs_type) || detail::is_checked_result(lhs_type) || detail::is_unit_enum(lhs_type))
            return value_comparison(e, scope);
    }
    if (meta.builtin == B::TryFromU8) return checked_range(e, scope, type, nullptr);
    if (meta.builtin == B::BoundedRangeNew) {
        // 함수 반환처럼 이탈하는 인자는 범위 검사보다 먼저 실행한다.
        if (meta.type.kind == detail::Kind::Never) return expression(e.args.front(), scope);
        const auto* range = detail::result_success_type(*meta.type.structure).structure->bounded_range();
        return checked_range(e, scope, type, range);
    }
    if (meta.builtin == B::CodeParse) {
        if (meta.type.kind == detail::Kind::Never) return expression(e.args.front(), scope);
        const std::int32_t system = e.text == "loinc::parse" ? 0 : e.text == "snomed::parse" ? 1 : 2;
        return code_parse(e, scope, type, system);
    }
    if (meta.builtin == B::BoundedRangeFromStr) {
        if (meta.type.kind == detail::Kind::Never) return expression(e.args.front(), scope);
        const auto* range = detail::result_success_type(*meta.type.structure).structure->bounded_range();
        return bounded_range_from_str(e, scope, type, *range);
    }
    if (meta.unit_result_argument) {
        const Index value = expression(e.args.front(), scope);
        return live_ && meta.variant ? make_variant(type, meta.variant->tag, {}, e.pos) : value;
    }
    if (meta.variant || e.kind == K::Construct || e.kind == K::Tuple) {
        const Index header = meta.variant ? 1 : 0;
        const Index explicit_count = e.args.size() - e.update_base.has_value();
        std::vector<Index> fields(header + explicit_count + meta.inherited_fields.size());
        if (meta.variant) {
            fields[0] = slot(Type::I32);
            fn_.code[append(Op::Integer, e.pos, fields[0])].integer = meta.variant->tag;
        }
        for (Index i = 0; i < explicit_count; ++i) {
            const Index value = expression(e.args[i], scope);
            if (!live_) return none;
            fields.at(header + meta.field_indices.at(i)) = value;
        }
        if (e.update_base) {
            const Expr& base = e.args.back();
            const Index source = expression(base, scope, true);
            if (!live_) return none;
            const auto& layout = analysis_.exprs.at(&base).type.referent().structure->fields;
            for (const auto index : meta.inherited_fields) {
                const Type field_type = types_.lower(layout.at(index), base.pos);
                const Index field = slot(field_type);
                const auto op = types_.owns(field_type) ? Op::TakeField : Op::Field;
                fn_.code[append(op, base.pos, field, {source})].target = index;
                fields.at(index) = field;
            }
        }
        const Index dst = slot(type);
        const Index at = append(Op::MakeStruct, e.pos, dst, std::move(fields));
        if (meta.variant) fn_.code[at].integer = meta.variant->tag;
        return dst;
    }
    if (meta.i8_literal || meta.i16_literal || meta.char_literal) {
        const Index dst = slot(type);
        fn_.code[append(Op::Integer, e.pos, dst)].integer =
            meta.i8_literal ? static_cast<std::int64_t>(*meta.i8_literal) :
            meta.i16_literal ? static_cast<std::int64_t>(*meta.i16_literal) :
            static_cast<std::int64_t>(*meta.char_literal);
        return dst;
    }
    if (meta.i64_literal) {
        const Index dst = slot(type);
        fn_.code[append(Op::Integer, e.pos, dst)].integer = *meta.i64_literal;
        return dst;
    }
    if (meta.i32_literal || meta.unsigned_literal) {
        const Index dst = slot(type);
        const Index at = append(Op::Integer, e.pos, dst);
        fn_.code[at].integer = meta.unsigned_literal
            ? static_cast<std::int64_t>(*meta.unsigned_literal) : *meta.i32_literal;
        return dst;
    }
    if (meta.f32_literal) return float32(*meta.f32_literal, e.pos);
    if (meta.explicit_nonfinite) {
        const Index dst = slot(type);
        auto& value = fn_.code[append(Op::ExplicitNonfinite, e.pos, dst)];
        if (type == Type::F32) value.number32 = std::get<float>(meta.constant_scalar);
        else value.number = std::get<double>(meta.constant_scalar);
        return dst;
    }
    if (meta.constant) {
        const Index dst = slot(type);
        if (const auto* number = std::get_if<double>(&meta.constant_scalar))
            fn_.code[append(Op::Float, e.pos, dst)].number = *number;
        else if (const auto* number = std::get_if<float>(&meta.constant_scalar))
            fn_.code[append(Op::Float, e.pos, dst)].number32 = *number;
        else if (const auto* boolean = std::get_if<bool>(&meta.constant_scalar))
            fn_.code[append(Op::Boolean, e.pos, dst)].integer = *boolean;
        else
            fn_.code[append(Op::String, e.pos, dst)].text = std::get<std::string>(meta.constant_scalar);
        return dst;
    }
    switch (e.kind) {
    case K::Block: {
        Scope local{&scope, {}};
        return statements(e.body, local, type, e.pos, meta.type.is_borrowed_value());
    }
    case K::Assign: {
        const Expr& target = e.args.front();
        if (target.kind == K::Unary && target.text == "*") {
            const detail::Type& inner_dt = analysis_.exprs.at(&target.args.front()).type;
            const auto& checked = analysis_.exprs.at(&target);
            const Type bound = types_.lower(checked.type, target.pos);
            if (inner_dt.kind == detail::Kind::RawPtr) {
                const Index ptr_slot = expression(target.args.front(), scope, true);
                if (!live_) return none;
                Index left = none;
                if (e.text != "=") {
                    left = slot(bound);
                    append(Op::RawPtrRead, target.pos, left, {ptr_slot});
                }
                Index value = expression(e.args[1], scope);
                if (!live_) return none;
                if (left != none) {
                    const Index result = slot(bound);
                    fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                    value = result;
                }
                append(Op::RawPtrWrite, e.pos, none, {ptr_slot, value});
                return none;
            }
            Index ref_slot = expression(target.args.front(), scope, true);
            if (!live_) return none;
            if (!inner_dt.is_ref() && engine_detail::is_box(inner_dt)) {
                const Index box_ref = slot(types_.ref_slot_type(bound, true), true);
                fn_.code[append(Op::RefField, target.pos, box_ref, {ref_slot})].target = 0;
                ref_slot = box_ref;
            }
            Index left = none;
            if (e.text != "=") {
                left = slot(bound);
                append(Op::RefRead, target.pos, left, {ref_slot});
            }
            Index value = expression(e.args[1], scope);
            if (!live_) return none;
            if (left != none) {
                const Index result = slot(bound);
                fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                value = result;
            }
            append(Op::RefWrite, e.pos, none, {ref_slot, value});
            return none;
        }
        const bool field = target.kind == K::Field;
        const bool indexed = target.kind == K::Index;
        const auto& checked = analysis_.exprs.at(&target);
        const Index local = (field || indexed) ? none : *scope.find(target.text);
        const Type bound = (field || indexed) ? types_.lower(checked.type, target.pos) : fn_.slots.at(local);
        if (indexed) {
            std::vector<const Expr*> steps;
            const Expr* root_expr = &target;
            while (root_expr->kind == K::Field || root_expr->kind == K::Index) {
                steps.push_back(root_expr);
                root_expr = &root_expr->args.front();
            }
            std::reverse(steps.begin(), steps.end());
            const bool has_box_deref = std::ranges::any_of(steps, [&](const Expr* s) {
                return analysis_.exprs.at(s).box_deref_depth > 0;
            });
            const bool star_box = root_expr->kind == K::Unary && root_expr->text == "*" &&
                !analysis_.exprs.at(&root_expr->args.front()).type.is_ref() &&
                engine_detail::is_box(analysis_.exprs.at(&root_expr->args.front()).type);
            const bool use_ref_chain = has_box_deref || star_box ||
                (root_expr->kind == K::Unary && root_expr->text == "*" &&
                 analysis_.exprs.at(&root_expr->args.front()).type.kind == detail::Kind::Ref &&
                 !uses_borrowed_struct_mir(analysis_.exprs.at(&root_expr->args.front()).type));
            if (use_ref_chain) {
                Index cur_ref = none;
                detail::Type cur_dt;
                if (root_expr->kind == K::Unary && root_expr->text == "*") {
                    cur_ref = expression(root_expr->args.front(), scope, true);
                    cur_dt = analysis_.exprs.at(&root_expr->args.front()).type;
                    if (!live_) return none;
                    if (star_box) {
                        cur_dt = engine_detail::box_payload(cur_dt);
                        const Index next_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, root_expr->pos), true), true);
                        fn_.code[append(Op::RefField, root_expr->pos, next_ref, {cur_ref})].target = 0;
                        cur_ref = next_ref;
                    }
                } else if (root_expr->kind == K::Name) {
                    cur_ref = *scope.find(root_expr->text);
                    cur_dt = analysis_.exprs.at(root_expr).type;
                } else {
                    cur_ref = expression(*root_expr, scope, true);
                    cur_dt = analysis_.exprs.at(root_expr).type;
                    if (!live_) return none;
                }
                for (const Expr* step : steps) {
                    const auto& step_info = analysis_.exprs.at(step);
                    for (std::size_t d = 0; d < step_info.box_deref_depth; ++d) {
                        cur_dt = engine_detail::box_payload(cur_dt.referent());
                        const Index peeled_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, step->pos), true), true);
                        fn_.code[append(Op::RefField, step->pos, peeled_ref, {cur_ref})].target = 0;
                        cur_ref = peeled_ref;
                    }
                    const Type step_elem = types_.lower(step_info.type, step->pos);
                    const Index next_ref = slot(types_.ref_slot_type(step_elem, true), true);
                    if (step->kind == K::Field) {
                        fn_.code[append(Op::RefField, step->pos, next_ref, {cur_ref})].target = step_info.field_index;
                    } else {
                        const Index idx = expression(step->args[1], scope);
                        if (!live_) return none;
                        fn_.code[append(Op::RefIndex, step->pos, next_ref, {cur_ref, idx})].integer = 1;
                    }
                    cur_ref = next_ref;
                    cur_dt = step_info.type;
                }
                Index left = none;
                if (e.text != "=") {
                    left = slot(bound);
                    append(Op::RefRead, target.pos, left, {cur_ref});
                }
                Index value = expression(e.args[1], scope);
                if (!live_) return none;
                if (left != none) {
                    const Index result = slot(bound);
                    fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                    value = result;
                }
                append(Op::RefWrite, e.pos, none, {cur_ref, value});
                return none;
            }
            const Index root_slot = (root_expr->kind == K::Unary && root_expr->text == "*")
                ? expression(root_expr->args.front(), scope, true)
                : *scope.find(root_expr->text);
            if (!live_) return none;
            std::vector<Index> containers(steps.size(), none);
            std::vector<Index> indices(steps.size(), none);
            containers[0] = root_slot;
            for (std::size_t k = 0; k + 1 < steps.size(); ++k) {
                const Expr& step = *steps[k];
                const auto& step_info = analysis_.exprs.at(&step);
                const Type step_type = types_.lower(step_info.type, step.pos);
                const Index next_slot = slot(step_type, true);
                if (step.kind == K::Field) {
                    fn_.code[append(Op::Field, step.pos, next_slot, {containers[k]})].target = step_info.field_index;
                } else {
                    indices[k] = expression(step.args[1], scope);
                    if (!live_) return none;
                    const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                    const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                        : ((seq.kind == detail::Kind::Struct && seq.structure->is_vector())
                            ? Op::VecIndex : Op::IndexArray);
                    append(get_op, step.pos, next_slot, {containers[k], indices[k]});
                }
                containers[k + 1] = next_slot;
            }
            const std::size_t leaf = steps.size() - 1;
            indices[leaf] = expression(target.args[1], scope);
            if (!live_) return none;
            Index left = none;
            if (e.text != "=") {
                left = slot(bound, true);
                const auto& seq = analysis_.exprs.at(&target.args.front()).type.referent();
                const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                    : ((seq.kind == detail::Kind::Struct && seq.structure->is_vector())
                        ? Op::VecIndex : Op::IndexArray);
                append(get_op, target.pos, left, {containers[leaf], indices[leaf]});
            }
            Index value = expression(e.args[1], scope);
            if (!live_) return none;
            if (left != none) {
                const Index result = slot(bound);
                fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                value = result;
            }
            Index written = value;
            for (std::size_t k = steps.size(); k-- > 0; ) {
                const Expr& step = *steps[k];
                if (step.kind == K::Field) {
                    const auto& step_info = analysis_.exprs.at(&step);
                    fn_.code[append(Op::StoreField, e.pos, none, {containers[k], written})].target = step_info.field_index;
                    break;
                }
                const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                if (seq.kind == detail::Kind::Slice) {
                    append(Op::SliceSet, step.pos, none, {containers[k], indices[k], written});
                    break;
                }
                if (seq.kind == detail::Kind::Struct && seq.structure->is_vector()) {
                    append(Op::VecSet, step.pos, none, {containers[k], indices[k], written});
                    break;
                }
                const Type arr_type = fn_.slots.at(containers[k]);
                if (types_.owns(arr_type)) {
                    append(Op::ArraySet, step.pos, none, {containers[k], indices[k], written});
                    break;
                }
                const Index dst = (k == 0) ? root_slot : slot(arr_type);
                append(Op::ArraySet, step.pos, dst, {containers[k], indices[k], written});
                if (k == 0) break;
                written = dst;
            }
            return none;
        }
        if (field) {
            const Index receiver = lower_method_receiver(target, scope, true);
            if (!live_) return none;
            Index left = none;
            if (e.text != "=") {
                left = slot(bound, true);
                fn_.code[append(Op::Field, target.pos, left, {receiver})].target = checked.field_index;
            }
            Index value = expression(e.args[1], scope);
            if (!live_) return none;
            if (left != none) {
                const Index result = slot(bound);
                fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                value = result;
            }
            fn_.code[append(Op::StoreField, e.pos, none, {receiver, value})].target = checked.field_index;
            return none;
        }
        const Index left = e.text == "=" ? none : expression(target, scope);
        Index value = expression(e.args[1], scope);
        if (!live_) return none;
        if (left != none) {
            const Index result = slot(bound);
            fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
            value = result;
        }
        if (types_.owns(bound) && !checked.type.is_borrowed_value()) append(Op::Drop, e.pos, none, {local});
        append(Op::Bind, e.pos, local, {value});
        return none;
    }
    case K::If: return branch(e, scope, type, meta.type.is_borrowed_value());
    case K::While: case K::WhileLet: return while_loop(e, scope);
    case K::For: return for_loop(e, scope);
    case K::Loop: return loop_expression(e, scope, type, meta.type.is_borrowed_value());
    case K::Break: case K::Continue: return loop_jump(e, scope);
    case K::Return: {
        const Index value = e.args.empty() ? none : expression(e.args.front(), scope);
        if (live_) exit(value, e.pos);
        return none;
    }
    case K::Match: case K::IfLet: return match(e, scope, type, meta.type.is_borrowed_value());
    case K::Await: return expression(e.args.front(), scope);
    case K::Scope: case K::Timeout: return task_scope(e, scope);
    case K::Name: {
        const Index* local = scope.find(e.text);
        if (!local) throw std::logic_error("checked local missing during MIR lowering");
        const bool borrowed_val = meta.type.is_borrowed_value();
        // Copy var를 쓸 수 있는 이후 피연산자를 평가하기 전에 그 값을 포착한다.
        if ((types_.owns(type) && !borrow && !borrowed_val) ||
            (!types_.owns(type) && meta.mutable_binding) ||
            (borrowed_val && meta.mutable_binding)) {
            const Index value = slot(type, borrowed_val);
            copy(value, *local, e.pos);
            return value;
        }
        return *local;
    }
    case K::Unit: return none;
    case K::CodeLiteral: {
        const Index dst = slot(type);
        const std::string& text = (e.text == "include_data" &&
                                   std::holds_alternative<std::string>(meta.constant_scalar))
            ? std::get<std::string>(meta.constant_scalar)
            : e.args.front().text;
        fn_.code[append(Op::String, e.pos, dst)].text = text;
        return dst;
    }
    case K::Char: {
        const Index dst = slot(type);
        fn_.code[append(Op::Integer, e.pos, dst)].integer = static_cast<std::int64_t>(e.char_value);
        return dst;
    }
    case K::Number: case K::String: case K::Boolean: {
        const Index dst = slot(type);
        const Op op = e.kind == K::Number ? Op::Float : e.kind == K::String ? Op::String : Op::Boolean;
        Instruction& i = fn_.code[append(op, e.pos, dst)];
        if (op == Op::Float) {
            i.number = meta.number;
            i.number32 = meta.number32;
        }
        if (op == Op::String) i.text = e.text;
        if (op == Op::Boolean) i.integer = e.text == "true";
        return dst;
    }
    case K::Binary:
        if (is_short_circuit(e.text)) return logical(e, scope);
        break;
    case K::Unary: case K::Cast: case K::Call: case K::Method:
    case K::Array: case K::Repeat: case K::Index: case K::Range: case K::Construct: case K::Tuple:
    case K::Field: case K::Format: break;
    default: unsupported(e.pos, "this expression");
    }

    if (meta.builtin == B::CellNew) return expression(e.args.front(), scope);
    if (meta.builtin == B::StringFrom) {
        const Index source = expression(e.args.front(), scope, true);
        if (!live_) return none;
        const Index owned = slot(type);
        copy(owned, source, e.pos);
        return owned;
    }
    if (e.kind == K::Unary && e.text == "*") {
        const detail::Type& inner_detail = analysis_.exprs.at(&e.args.front()).type;
        if (inner_detail.kind == detail::Kind::RawPtr) {
            const Index ptr_slot = expression(e.args.front(), scope, true);
            if (!live_) return none;
            const Index dst = slot(type);
            append(Op::RawPtrRead, e.pos, dst, {ptr_slot});
            return dst;
        }
        if (!inner_detail.is_ref() && engine_detail::is_box(inner_detail)) {
            if (engine_detail::is_copy_type(meta.type)) {
                const Index box_slot = expression(e.args.front(), scope, true);
                if (!live_) return none;
                const Index ref_slot = slot(types_.ref_slot_type(type, false), true);
                fn_.code[append(Op::RefField, e.pos, ref_slot, {box_slot})].target = 0;
                const Index dst = slot(type);
                append(Op::RefRead, e.pos, dst, {ref_slot});
                return dst;
            }
            const Index box_slot = expression(e.args.front(), scope);
            if (!live_) return none;
            const Index dst = slot(type);
            const Op op = types_.owns(type) ? Op::TakeField : Op::Field;
            fn_.code[append(op, e.pos, dst, {box_slot})].target = 0;
            return dst;
        }
        if (inner_detail.kind == detail::Kind::Ref) {
            const Index ref_slot = expression(e.args.front(), scope, true);
            if (!live_) return none;
            const Index dst = slot(type);
            append(Op::RefRead, e.pos, dst, {ref_slot});
            return dst;
        }
        return expression(e.args.front(), scope);
    }
    if (e.kind == K::Unary && (e.text == "&" || e.text == "&mut")) {
        if (meta.type.kind == detail::Kind::Slice ||
            meta.slice_source != detail::ExprInfo::SliceSource::None)
            return lower_slice_borrow(e, scope, meta);
        const bool is_mut = e.text == "&mut";
        const Expr& operand = e.args.front();
        if (meta.type.is_cell_ref()) {
            const Index local = *scope.find(operand.text);
            if (fn_.slots.at(local) == Type::CellRef) return local;
            const Index address = slot(Type::CellRef);
            append(Op::CellAddress, e.pos, address, {local});
            return address;
        }
        if (meta.type.is_str_ref() || meta.type.kind == detail::Kind::Text)
            return expression(operand, scope, true);
        if (operand.kind == K::Unary && operand.text == "*") {
            std::vector<const Expr*> stars;
            const Expr* base = &operand;
            while (base->kind == K::Unary && base->text == "*") {
                stars.push_back(base);
                base = &base->args.front();
            }
            std::reverse(stars.begin(), stars.end());
            Index cur = expression(*base, scope, true);
            if (!live_) return none;
            detail::Type cur_dt = analysis_.exprs.at(base).type;
            for (std::size_t i = 0; i < stars.size(); ++i) {
                const bool last = (i + 1 == stars.size());
                const Expr* star = stars[i];
                if (cur_dt.is_ref()) {
                    cur_dt = engine_detail::strip_borrow(cur_dt);
                    if (!last && fn_.slots.at(cur).kind == Type::Ref && cur_dt.is_ref()) {
                        const Index next = slot(types_.lower(cur_dt, star->pos), true);
                        append(Op::RefRead, star->pos, next, {cur});
                        cur = next;
                    }
                } else if (engine_detail::is_box(cur_dt)) {
                    cur_dt = engine_detail::box_payload(cur_dt);
                    if (last && uses_borrowed_struct_mir(meta.type) &&
                        fn_.slots.at(cur).kind == Type::Struct) {
                        const Index dst = slot(type, true);
                        fn_.code[append(Op::Field, star->pos, dst, {cur})].target = 0;
                        cur = dst;
                    } else if (last && !uses_borrowed_struct_mir(meta.type)) {
                        const Index dst = slot(type, true);
                        fn_.code[append(Op::RefField, star->pos, dst, {cur})].target = 0;
                        cur = dst;
                    } else {
                        const Index next = slot(
                            types_.ref_slot_type(types_.lower(cur_dt, star->pos), is_mut), true);
                        fn_.code[append(Op::RefField, star->pos, next, {cur})].target = 0;
                        cur = next;
                    }
                }
            }
            if (fn_.slots.at(cur) == type) return cur;
            const Index dst = slot(type, true);
            if (fn_.slots.at(cur).kind == Type::Ref && uses_borrowed_struct_mir(meta.type)) {
                append(Op::RefRead, e.pos, dst, {cur});
            } else {
                copy(dst, cur, e.pos);
            }
            return dst;
        }
        if (uses_borrowed_struct_mir(meta.type)) {
            if (is_mut && operand.kind == K::Index) {
                const detail::Type& arr_dt = analysis_.exprs.at(&operand.args.front()).type.referent();
                if (arr_dt.kind == detail::Kind::Array && operand.args.front().kind == K::Name) {
                    const Index local = *scope.find(operand.args.front().text);
                    if (!types_.owns(fn_.slots.at(local)) && fn_.slots.at(local).kind == Type::Array) {
                        append(Op::ArrayDetach, operand.pos, local, {local});
                    }
                }
            }
            return expression(operand, scope, true);
        }
        if (operand.kind == K::Name) {
            const Index local = *scope.find(operand.text);
            if (fn_.slots.at(local).kind == Type::Ref) {
                if (fn_.slots.at(local) == type) return local;
                const Index dst = slot(type, true);
                copy(dst, local, e.pos);
                return dst;
            }
            if (is_mut && analysis_.exprs.at(&operand).type.kind == detail::Kind::Array &&
                !types_.owns(fn_.slots.at(local)) && fn_.slots.at(local).kind == Type::Array) {
                append(Op::ArrayDetach, operand.pos, local, {local});
            }
            const Index dst = slot(type, true);
            append(Op::RefAddress, e.pos, dst, {local});
            return dst;
        }
        if (operand.kind == K::Field || operand.kind == K::Index) {
            std::vector<const Expr*> steps;
            const Expr* root_expr = &operand;
            while (root_expr->kind == K::Field || root_expr->kind == K::Index) {
                steps.push_back(root_expr);
                root_expr = &root_expr->args.front();
            }
            std::reverse(steps.begin(), steps.end());
            Index cur = none;
            detail::Type cur_dt;
            if (root_expr->kind == K::Name) {
                cur = *scope.find(root_expr->text);
                cur_dt = analysis_.exprs.at(root_expr).type;
                const detail::Type& root_dt = cur_dt.referent();
                if (is_mut && root_dt.kind == detail::Kind::Array &&
                    !types_.owns(fn_.slots.at(cur)) && fn_.slots.at(cur).kind == Type::Array) {
                    append(Op::ArrayDetach, root_expr->pos, cur, {cur});
                }
            } else if (root_expr->kind == K::Unary && root_expr->text == "*") {
                cur = expression(root_expr->args.front(), scope, true);
                cur_dt = analysis_.exprs.at(&root_expr->args.front()).type;
                if (!live_) return none;
                if (!cur_dt.is_ref() && engine_detail::is_box(cur_dt)) {
                    cur_dt = engine_detail::box_payload(cur_dt);
                    const Index unwrapped_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, root_expr->pos), is_mut), true);
                    fn_.code[append(Op::RefField, root_expr->pos, unwrapped_ref, {cur})].target = 0;
                    cur = unwrapped_ref;
                }
            } else {
                cur = expression(*root_expr, scope, true);
                cur_dt = analysis_.exprs.at(root_expr).type;
                if (!live_) return none;
            }
            for (std::size_t k = 0; k < steps.size(); ++k) {
                const Expr& step = *steps[k];
                const auto& step_info = analysis_.exprs.at(&step);
                for (std::size_t d = 0; d < step_info.box_deref_depth; ++d) {
                    cur_dt = engine_detail::box_payload(cur_dt.referent());
                    const Index peeled_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, step.pos), is_mut), true);
                    fn_.code[append(Op::RefField, step.pos, peeled_ref, {cur})].target = 0;
                    cur = peeled_ref;
                }
                const bool last = k + 1 == steps.size();
                const Type step_type = types_.lower(step_info.type, step.pos);
                const Index dst = last ? slot(type, true) : slot(types_.ref_slot_type(step_type, is_mut), true);
                if (step.kind == K::Field) {
                    if (is_mut && step_info.type.kind == detail::Kind::Array &&
                        !types_.owns(step_type) && fn_.slots.at(cur).kind != Type::Ref) {
                        const Index cur_arr = slot(step_type, true);
                        fn_.code[append(Op::Field, step.pos, cur_arr, {cur})].target = step_info.field_index;
                        const Index det = slot(step_type);
                        append(Op::ArrayDetach, step.pos, det, {cur_arr});
                        fn_.code[append(Op::StoreField, step.pos, none, {cur, det})].target = step_info.field_index;
                    }
                    fn_.code[append(Op::RefField, step.pos, dst, {cur})].target = step_info.field_index;
                } else {
                    const Index idx_slot = expression(step.args[1], scope);
                    if (!live_) return none;
                    fn_.code[append(Op::RefIndex, step.pos, dst, {cur, idx_slot})].integer = is_mut ? 1 : 0;
                }
                cur = dst;
                cur_dt = step_info.type;
            }
            return cur;
        }
        unsupported(e.pos, "this reference place expression");
    }
    // get의 정수 사본은 다음 인자의 set과 독립적이다.
    if (meta.method == detail::Method::CellGet) {
        const Index receiver = *scope.find(e.args.front().text);
        const Index result = slot(type);
        if (fn_.slots.at(receiver) == Type::CellRef) append(Op::CellRead, e.pos, result, {receiver});
        else copy(result, receiver, e.pos);
        return result;
    }
    if (meta.method == detail::Method::CellSet) {
        const Index receiver = *scope.find(e.args.front().text);
        const Index value = expression(e.args[1], scope);
        if (live_) {
            if (fn_.slots.at(receiver) == Type::CellRef) {
                append(Op::CellWrite, e.pos, none, {receiver, value});
            } else {
                if (types_.owns(fn_.slots.at(receiver))) {
                    append(Op::Drop, e.pos, none, {receiver});
                }
                append(Op::Bind, e.pos, receiver, {value});
            }
        }
        return none;
    }
    if (meta.method == detail::Method::CellReplace) {
        const Index receiver = *scope.find(e.args.front().text);
        const Index value = expression(e.args[1], scope);
        if (!live_) return none;
        const Index result = slot(type);
        if (fn_.slots.at(receiver) == Type::CellRef) {
            append(Op::CellSwap, e.pos, result, {receiver, value});
        } else {
            copy(result, receiver, e.pos);
            append(Op::Bind, e.pos, receiver, {value});
        }
        return result;
    }
    if (meta.method == detail::Method::CellIntoInner) {
        const Index receiver = *scope.find(e.args.front().text);
        const Index result = slot(type);
        copy(result, receiver, e.pos);
        return result;
    }
    if (meta.method == detail::Method::VecRetain) return vector_retain(e, scope, meta);
    if (meta.method == detail::Method::PhiMap) return phi_map(e, scope, meta);
    if (meta.method == detail::Method::OptionMap) return option_map(e, scope, meta);
    if (meta.method == detail::Method::OptionIsSome) return variant_tag_check(e, scope, true);
    if (meta.method == detail::Method::OptionIsNone) return variant_tag_check(e, scope, false);
    if (meta.method == detail::Method::OptionUnwrapOr) return variant_unwrap_or(e, scope, meta);
    if (meta.method == detail::Method::OptionAndThen) return option_and_then(e, scope, meta);
    if (meta.method == detail::Method::ResultMap) return result_map(e, scope, meta);
    if (meta.method == detail::Method::ResultMapOr) return result_map_or(e, scope, meta);
    if (meta.method == detail::Method::ResultIsOk) return variant_tag_check(e, scope, true);
    if (meta.method == detail::Method::ResultIsErr) return variant_tag_check(e, scope, false);
    if (meta.method == detail::Method::ResultUnwrapOr) return variant_unwrap_or(e, scope, meta);
    if (meta.method == detail::Method::ResultAndThen) return result_and_then(e, scope, meta);
    if (meta.method == detail::Method::ResultMapErr) return result_map_err(e, scope, meta);
    if (meta.method == detail::Method::VecMap) return vector_map(e, scope, meta);
    if (meta.method == detail::Method::VecFilter) return vector_filter(e, scope, meta);
    if (meta.method == detail::Method::VecClone || meta.method == detail::Method::OptionClone ||
        meta.method == detail::Method::PhiClone || meta.method == detail::Method::BoxClone)
        return cloned_receiver(e, scope);
    if (meta.method == detail::Method::VecIsEmpty) return vector_is_empty(e, scope);
    if (meta.method == detail::Method::VecPop) return vector_pop(e, scope, meta);
    if (meta.method == detail::Method::SliceLen) return slice_len(e, scope);
    if (meta.method == detail::Method::SliceIsEmpty) return slice_is_empty(e, scope);
    if (meta.method == detail::Method::SliceGet) return slice_get(e, scope, meta);
    if (meta.method == detail::Method::SliceFirst) return slice_first_or_last(e, scope, meta, true);
    if (meta.method == detail::Method::SliceLast) return slice_first_or_last(e, scope, meta, false);
    if (meta.method == detail::Method::VecClear) return vector_clear(e, scope);
    if (meta.method == detail::Method::VecFold) return vector_fold(e, scope, meta);
    if (meta.method == detail::Method::VecAny) return vector_quantifier(e, scope, meta, true);
    if (meta.method == detail::Method::VecAll) return vector_quantifier(e, scope, meta, false);
    if (meta.method == detail::Method::CheckedConvert || meta.method == detail::Method::RoundConvert)
        return integer_unit_convert(e, scope, type, meta);
    if (meta.method == detail::Method::CheckedDiv)
        return checked_div(e, scope, type);
    if (meta.method == detail::Method::SecretIsEmpty) {
        const Index recv = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index len = slot(Type::I32);
        append(Op::SecretByteLen, e.pos, len, {recv});
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index out = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, out, {len, zero})].text = "==";
        return out;
    }
    if (e.kind == K::Call && meta.builtin == B::PatientIdFromPhi) {
        Index phi = expression(e.args[0], scope, true);
        if (!live_) return none;
        if (fn_.slots.at(phi).kind == Type::Ref) {
            const Index unwrapped = slot(Type::Phi);
            append(Op::RefRead, e.pos, unwrapped, {phi});
            phi = unwrapped;
        }
        const Index out = slot(Type::PatientId);
        append(Op::PatientIdNew, e.pos, out, {phi});
        return out;
    }
    if (e.kind == K::Call && (meta.builtin == B::PhiAggregateCount || meta.builtin == B::PhiAggregateSumI32)) {
        const bool is_sum = meta.builtin == B::PhiAggregateSumI32;
        const Index slice = expression(e.args[0], scope, true);
        if (!live_) return none;
        const Index min_cohort = expression(e.args[1], scope);
        if (!live_) return none;
        const Index result = slot(type);
        const Index len = slot(Type::I32);
        append(Op::SliceLen, e.pos, len, {slice});
        const Index floor = integer(Type::I32, phi_aggregate_cohort_floor, e.pos);
        const Index ok_min = compare_branch(min_cohort, floor, e.pos, ">=");
        fn_.code[ok_min].target = fn_.code.size();
        const Index ok_len = compare_branch(len, min_cohort, e.pos, ">=");
        fn_.code[ok_len].target = fn_.code.size();
        const Index ok_mark = active_.size();
        Index value_slot = len;
        if (is_sum) {
            const Index zero = integer(Type::I32, 0, e.pos);
            const Index acc = slot(Type::I32);
            const Index idx = slot(Type::I32);
            const Index one = integer(Type::I32, 1, e.pos);
            copy(acc, zero, e.pos);
            copy(idx, zero, e.pos);
            const Index head = fn_.code.size();
            const Index loop_br = compare_branch(idx, len, e.pos, "<");
            fn_.code[loop_br].target = fn_.code.size();
            const Index elem = slot(Type::I32);
            append(Op::SliceIndex, e.pos, elem, {slice, idx});
            const Index next_acc = slot(Type::I32);
            fn_.code[append(Op::Binary, e.pos, next_acc, {acc, elem})].text = "+";
            copy(acc, next_acc, e.pos);
            const Index next_idx = slot(Type::I32);
            fn_.code[append(Op::Binary, e.pos, next_idx, {idx, one})].text = "+";
            copy(idx, next_idx, e.pos);
            fn_.code[append(Op::Jump, e.pos)].target = head;
            fn_.code[loop_br].otherwise = fn_.code.size();
            value_slot = acc;
        }
        const Index some_val = make_variant(type, 0, {value_slot}, e.pos);
        copy(result, some_val, e.pos);
        close(ok_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);
        const Index none_at = fn_.code.size();
        fn_.code[ok_min].otherwise = none_at;
        fn_.code[ok_len].otherwise = none_at;
        const Index empty_mark = active_.size();
        const Index none_val = make_variant(type, 1, {}, e.pos);
        copy(result, none_val, e.pos);
        close(empty_mark, e.pos);
        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    // 다음 피연산자를 낮추기 전에 한 피연산자를 완료한다. 인자나 블록 식 안에
    // 중첩된 조기 반환도 포함한다.
    std::vector<Index> args;
    if (meta.method == detail::Method::Spawn || meta.method == detail::Method::SpawnJob) {
        args.push_back(expression(e.args.front(), scope, true));
        const Expr& call = e.args.at(1);
        const auto& checked = analysis_.exprs.at(&call);
        args.resize(1 + call.args.size() + checked.default_arguments.size());
        for (Index n = 0; n < call.args.size(); ++n) {
            args[1 + checked.argument_slot(n)] = expression(call.args[n], scope);
            if (!live_) return none;
        }
        for (const auto& [slot, value] : checked.default_arguments) {
            args[1 + slot] = default_argument(*value, checked.predicate_call);
            if (!live_) return none;
        }
        const Op op = meta.method == detail::Method::SpawnJob ? Op::SpawnJob : Op::Spawn;
        if (op == Op::SpawnJob) {
            Index priority;
            if (e.args.size() == 3) {
                priority = expression(e.args[2], scope);
                if (!live_) return none;
            } else {
                priority = slot(Type::I32);
                fn_.code[append(Op::Integer, e.pos, priority)].integer = static_cast<int>(JobPriority::Normal);
            }
            args.push_back(priority);
        }
        const Index at = append(op, e.pos, none, std::move(args));
        fn_.code[at].target = ids_.at(checked.callee);
        fn_.code[at].local_closure_call = checked.callee->local;
        remember_call_requirements(fn_, call, checked);
        check(e.pos);
        return none;
    }
    if (e.kind == K::Call && meta.builtin == B::TaskSupervise) {
        const Index max_r = expression(e.args[0], scope);
        if (!live_) return none;
        const Index win_t = expression(e.args[1], scope);
        if (!live_) return none;
        const Expr& child = e.args[2];
        const detail::ExprInfo& checked = analysis_.exprs.at(&child);
        std::vector<Index> sup_args;
        sup_args.push_back(max_r);
        sup_args.push_back(win_t);
        const std::size_t param_count = child.args.size() + checked.default_arguments.size();
        sup_args.resize(2 + param_count);
        for (Index n = 0; n < child.args.size(); ++n) {
            sup_args[2 + checked.argument_slot(n)] = expression(child.args[n], scope);
            if (!live_) return none;
        }
        for (const auto& [slot_idx, value] : checked.default_arguments) {
            sup_args[2 + slot_idx] = default_argument(*value, checked.predicate_call);
            if (!live_) return none;
        }
        const Index dst = slot(Type::Bool);
        const Index at = append(Op::Supervise, e.pos, dst, std::move(sup_args));
        fn_.code[at].target = ids_.at(meta.callee);
        fn_.code[at].secondary_target = ids_.at(meta.secondary_callee);
        remember_call_requirements(fn_, child, checked);
        check(e.pos);
        return dst;
    }
    if (meta.indirect_call) {
        Index fn_slot = none;
        std::size_t arg_offset = 0;
        const detail::FnPtrSig* fp_sig = nullptr;
        if (e.indirect_call) {
            fn_slot = expression(e.args[0], scope);
            if (!live_) return none;
            fp_sig = analysis_.exprs.at(&e.args[0]).type.fn_sig.get();
            arg_offset = 1;
        } else if (meta.ref_field_call) {
            const Index recv_slot = lower_method_receiver(e, scope, true);
            if (!live_) return none;
            const auto& st = *effective_receiver_type(e).structure;
            const detail::Type& fty = st.fields[meta.field_index];
            fp_sig = fty.fn_sig.get();
            fn_slot = slot(types_.lower(fty, e.pos));
            fn_.code[append(Op::Field, e.pos, fn_slot, {recv_slot})].target = meta.field_index;
            arg_offset = 1;
        } else {
            const Index local = *scope.find(e.text);
            fn_slot = slot(fn_.slots.at(local));
            copy(fn_slot, local, e.pos);
        }
        std::vector<Index> call_args{fn_slot};
        for (std::size_t n = arg_offset; n < e.args.size(); ++n) {
            const bool arg_borrow = fp_sig && (n - arg_offset) < fp_sig->params.size()
                ? fp_sig->params[n - arg_offset].is_borrowed_value()
                : analysis_.exprs.at(&e.args[n]).type.is_borrowed_value();
            call_args.push_back(expression(e.args[n], scope, arg_borrow));
            if (!live_) return none;
        }
        const Index dst = slot(type, meta.type.is_borrowed_value());
        append(Op::CallIndirect, e.pos, dst, std::move(call_args));
        return dst;
    }
    const Index hidden = meta.closure ? meta.closure->captures.size() : 0;
    // 명령에 담는 순서는 매개변수 슬롯 순서다. 인자 식은 그와 별개로 소스 순서로
    // 낮추고, 탈출한 식 뒤에 있는 인자나 호출 명령을 만들지 않는다.
    args.resize(hidden + e.args.size() + meta.default_arguments.size());
    const bool projection = e.kind == K::Field || e.kind == K::Index;
    const bool borrowed_method = e.kind == K::Method &&
        meta.method != detail::Method::PhiReveal &&
        meta.method != detail::Method::MutexIntoInner &&
        meta.method != detail::Method::RwLockIntoInner &&
        (!meta.callee || !meta.callee->has_receiver() || meta.callee->borrowed_receiver());
    for (Index n = 0; n < e.args.size(); ++n) {
        if (meta.builtin == B::DurationFromSeconds && meta.argument_slot(n) == 1) continue;
        const bool receiver = n == 0 && (projection || borrowed_method);
        const bool borrowed = (n < meta.borrowed_args.size() && meta.borrowed_args[n]) ||
            (n == 1 && (meta.method == detail::Method::SecretCtEq ||
                        meta.method == detail::Method::PatientIdMatches));
        const Expr& arg_e = e.args[n];
        const bool call_raw_ptr_ref = e.kind == K::Call &&
            (meta.builtin == B::PtrFromRef || meta.builtin == B::PtrFromMut);
        Index value = none;
        if (n == 0 && (projection || e.kind == K::Method) &&
            (meta.box_deref_depth > 0 ||
             (receiver && arg_e.kind == K::Unary && arg_e.text == "*" && !arg_e.args.empty() &&
              !analysis_.exprs.at(&arg_e.args.front()).type.is_ref() &&
              engine_detail::is_box(analysis_.exprs.at(&arg_e.args.front()).type)))) {
            value = lower_method_receiver(e, scope, receiver || borrowed);
            if (!live_) return none;
        } else {
            const bool unwrap_deref = receiver && arg_e.kind == K::Unary && arg_e.text == "*" &&
                (analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Struct ||
                 (e.kind == K::Index &&
                  analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Array));
            value = unwrap_deref
                ? expression(arg_e.args.front(), scope, true)
                : expression(arg_e, scope, receiver || borrowed || call_raw_ptr_ref);
            if (!live_) return none;
        }
        if (n == 0 && meta.arc_receiver) {
            const detail::Type* inside = &effective_receiver_type(e);
            while (inside->kind == detail::Kind::Struct && inside->structure->is_arc()) {
                const Index box = slot(fn_.slots.at(value), true);
                append(Op::ArcBorrow, e.pos, box, {value});
                inside = &inside->structure->fields.front().referent();
                value = slot(types_.lower(*inside, e.pos), true);
                fn_.code[append(Op::Field, e.pos, value, {box})].target = 0;
            }
        }
        args[hidden + meta.argument_slot(n)] = value;
    }
    for (const auto& [slot, value] : meta.default_arguments) {
        args[hidden + slot] = default_argument(*value, meta.predicate_call);
        if (!live_) return none;
    }
    if (hidden != 0) {
        const bool consume = meta.closure->access == CaptureAccess::Consume;
        const bool boxed = consume || analysis_.passed_callbacks.contains(meta.closure);
        Index environment = boxed ? *scope.find(e.text) : none;
        if (consume) {
            const Index moved = slot(fn_.slots.at(environment));
            append(Op::Bind, e.pos, moved, {environment});
            environment = moved;
        }
        const auto* storage = boxed ? nullptr : &closure_slots_.at(meta.closure);
        const auto& signatures = analysis_.signatures.at(meta.callee).params;
        for (Index i = 0; i < hidden; ++i) {
            if (signatures[i].is_cell_ref()) {
                const Index address = slot(Type::CellRef);
                fn_.code[append(Op::CellAddress, e.pos, address, {boxed ? environment : (*storage)[i]})].target = boxed ? i : none;
                args[i] = address;
            } else if (boxed) {
                const Type parameter = types_.lower(signatures[i], e.pos);
                const bool take = consume && types_.owns(parameter) && !signatures[i].is_borrowed_value();
                const Index value = slot(parameter, !take);
                fn_.code[append(take ? Op::TakeField : Op::Field, e.pos, value, {environment})].target = i;
                args[i] = value;
            } else {
                args[i] = (*storage)[i];
            }
        }
    }
    if (meta.discarded_async_call) return none;
    Op op;
    if (e.kind == K::Format) {
        // 계산된 것을 포함해 단일 텍스트 부분은 이미 올바른 값을 가진다.
        if (args.size() == 1 && fn_.slots.at(args.front()) == Type::Text) return args.front();
        op = args.empty() ? Op::String : Op::Format;
    } else if (e.kind == K::Field) {
        op = types_.owns(type) && !borrow ? Op::TakeField : Op::Field;
    } else if (e.kind == K::Array) {
        op = Op::MakeArray;
    } else if (e.kind == K::Range) {
        op = Op::MakeRange;
    } else if (e.kind == K::Repeat) {
        op = Op::RepeatArray;
    } else if (e.kind == K::Index) {
        const auto& sequence = effective_receiver_type(e);
        op = sequence.kind == detail::Kind::Slice ? Op::SliceIndex
            : (sequence.kind == detail::Kind::Struct && sequence.structure->is_vector() ? Op::VecIndex : Op::IndexArray);
    } else if (e.kind == K::Binary &&
               analysis_.exprs.at(&e.args.front()).type.kind == detail::Kind::Affine) {
        // `transform * point`이며, 정적 왼쪽 피연산자 타입으로 선택된다. 두
        // 피연산자는 이미 왼쪽에서 오른쪽으로 평가되었다.
        op = Op::ApplyAffine;
    } else if (e.kind == K::Unary || e.kind == K::Binary) {
        op = e.kind == K::Unary ? Op::Unary : Op::Binary;
    } else if (e.kind == K::Cast) {
        if (meta.i32_scale != 1) {
            op = Op::ScaleI32;
        } else if (meta.i64_scale != 1) {
            op = Op::ScaleI64;
        } else if (fn_.slots.at(args.front()) == type) {
            if (type != Type::F64) return args.front();
            op = Op::Scale; // 따로 반올림되는 곱셈을 한 뒤 아핀 오프셋을 더한다.
        } else {
            const Type source = fn_.slots.at(args.front());
            op = type == Type::F32 || type == Type::F64 ? Op::ToFloat :
                is_signed_integer(source) ? Op::WidenSigned : Op::WidenUnsigned;
        }
    } else if (e.kind == K::Method && !meta.callee) {
        switch (meta.method) {
        case detail::Method::Clone: return args.front();
        case detail::Method::PhiMap:
        case detail::Method::OptionMap:
        case detail::Method::OptionIsSome:
        case detail::Method::OptionIsNone:
        case detail::Method::OptionUnwrapOr:
        case detail::Method::OptionAndThen:
        case detail::Method::ResultMap:
        case detail::Method::ResultMapOr:
        case detail::Method::ResultIsOk:
        case detail::Method::ResultIsErr:
        case detail::Method::ResultUnwrapOr:
        case detail::Method::ResultAndThen:
        case detail::Method::ResultMapErr:
        case detail::Method::VecMap:
        case detail::Method::VecFilter:
        case detail::Method::VecClone:
        case detail::Method::OptionClone:
        case detail::Method::PhiClone:
        case detail::Method::VecIsEmpty:
        case detail::Method::VecPop:
        case detail::Method::VecClear:
        case detail::Method::VecFold:
        case detail::Method::VecAny:
        case detail::Method::VecAll:
        case detail::Method::SliceLen:
        case detail::Method::SliceIsEmpty:
        case detail::Method::SliceGet:
        case detail::Method::SliceFirst:
        case detail::Method::SliceLast:
        case detail::Method::CheckedConvert:
        case detail::Method::RoundConvert:
        case detail::Method::CheckedDiv: return none; // Handled before operand lowering.
        case detail::Method::PhiReveal: {
            fn_.code[append(Op::Audit, e.pos, slot(Type::Unit), {args.at(1)})].text = "phi_reveal";
            if (fn_.slots.at(args.front()) == Type::Phi) {
                const Index out = slot(Type::Text);
                append(Op::Reveal, e.pos, out, {args.front()});
                return out;
            }
            return args.front();
        }
        case detail::Method::ArcClone: op = Op::ArcClone; break;
        case detail::Method::Into: {
            const Type source = fn_.slots.at(args.front());
            if (source == type) return args.front();
            op = is_signed_integer(source) ? Op::WidenSigned : Op::WidenUnsigned;
            break;
        }
        case detail::Method::ChannelSend: op = Op::Send; break;
        case detail::Method::ChannelRecv: op = Op::Receive; break;
        case detail::Method::NextJob: op = Op::NextJob; break;
        case detail::Method::AtomicLoad: op = Op::AtomicLoad; break;
        case detail::Method::AtomicStore: op = Op::AtomicStore; break;
        case detail::Method::Distance: op = Op::Distance; break;
        case detail::Method::FloatMin: op = Op::FloatMin; break;
        case detail::Method::FloatMax: op = Op::FloatMax; break;
        case detail::Method::FloatIsNan: op = Op::FloatIsNan; break;
        case detail::Method::FloatIsFinite: op = Op::FloatIsFinite; break;
        case detail::Method::Len:
            op = Op::Integer; // 수신자와 그 효과는 이미 평가되었다.
            args.clear();
            break;
        case detail::Method::VecLen: op = Op::VecLen; break;
        case detail::Method::VecPush: op = Op::VecPush; break;
        case detail::Method::VecRemove: op = Op::VecRemove; break;
        case detail::Method::VecSwapRemove: op = Op::VecSwapRemove; break;
        case detail::Method::MutexLock: op = Op::MutexLock; break;
        case detail::Method::MutexTryLock: op = Op::MutexTryLock; break;
        case detail::Method::MutexIsPoisoned: op = Op::MutexIsPoisoned; break;
        case detail::Method::MutexClearPoison: op = Op::MutexClearPoison; break;
        case detail::Method::MutexIntoInner: op = Op::MutexIntoInner; break;
        case detail::Method::RwLockRead: op = Op::RwLockRead; break;
        case detail::Method::RwLockTryRead: op = Op::RwLockTryRead; break;
        case detail::Method::RwLockWrite: op = Op::RwLockWrite; break;
        case detail::Method::RwLockTryWrite: op = Op::RwLockTryWrite; break;
        case detail::Method::RwLockIsPoisoned: op = Op::RwLockIsPoisoned; break;
        case detail::Method::RwLockClearPoison: op = Op::RwLockClearPoison; break;
        case detail::Method::RwLockIntoInner: op = Op::RwLockIntoInner; break;
        case detail::Method::GuardGet: op = Op::GuardGet; break;
        case detail::Method::GuardSet: op = Op::GuardSet; break;
        case detail::Method::GuardReplace: op = Op::GuardReplace; break;
        case detail::Method::PtrIsNull: op = Op::RawPtrIsNull; break;
        case detail::Method::PtrCast: return args.front();
        case detail::Method::SecretCtEq: op = Op::SecretCtEq; break;
        case detail::Method::SecretByteLen: op = Op::SecretByteLen; break;
        case detail::Method::SecretTryMlock: op = Op::SecretTryMlock; break;
        case detail::Method::PatientIdMatches: op = Op::PatientIdEq; break;
        case detail::Method::PatientIdIsEmpty: op = Op::PatientIdIsEmpty; break;
        case detail::Method::CodeAsStr: return args.front();
        default: unsupported(e.pos, "this method");
        }
    } else {
        switch (meta.builtin) {
        case B::DurationFromSeconds:
            args.resize(1); // 나머지 슬롯은 검사한 반올림 표기다.
            op = Op::DurationFromSeconds;
            break;
        case B::VecNew: op = Op::MakeStruct; break;
        case B::BoxNew: op = Op::MakeStruct; break;
        case B::SecretNew: op = Op::SecretNew; break;
        case B::PatientIdNew: op = Op::PatientIdNew; break;
        case B::PtrFromRef:
        case B::PtrFromMut: op = Op::RawPtrFromRef; break;
        case B::PtrNull:
        case B::PtrNullMut: op = Op::RawPtrNull; break;
        case B::SliceFromRawParts:
        case B::SliceFromRawPartsMut: op = Op::SliceFromRawParts; break;
        case B::MutexNew: op = Op::MutexNew; break;
        case B::RwLockNew: op = Op::RwLockNew; break;
        case B::ArcNew: {
            const Index box = slot(type);
            append(Op::MakeStruct, e.pos, box, std::move(args));
            const Index handle = slot(type);
            append(Op::ArcWrap, e.pos, handle, {box});
            return handle;
        }
        case B::Println: case B::LogInfo: op = Op::Print; break;
        case B::TraceAudit: op = Op::Audit; break;
        case B::DevBreakpointIf: op = Op::DevBreakpointIf; break;
        case B::DevTrace: op = Op::DevTrace; break;
        case B::Assert: op = Op::Guard; break;
        case B::ChannelBounded: op = Op::ChannelNew; break;
        case B::PhiNew:
            if (meta.type.element) return args.front();
            op = Op::Protect;
            break;
        case B::SleepUntil: op = Op::SleepUntil; break;
        case B::ClockNow: op = Op::ClockNow; break;
        case B::AtomicNew: op = Op::AtomicNew; break;
        case B::CellNew: unsupported(e.pos, "unexpected Cell constructor lowering");
        case B::PointNew: op = Op::MakePoint; break;
        case B::AffineFlip: op = Op::AffineFlip; break;
        case B::LiveIo: op = Op::LiveIo; break;
        case B::LiveDrop: op = Op::Drop; break;
        case B::ReadLine: op = Op::ReadLine; break;
        case B::TextField: op = Op::TextField; break;
        case B::TextFieldCount: op = Op::TextFieldCount; break;
        case B::TextByteLen: op = Op::TextByteLen; break;
        case B::TextContainsOnly: op = Op::TextContainsOnly; break;
        case B::TextTrim: op = Op::TextTrim; break;
        case B::TextContains: op = Op::TextContains; break;
        case B::TextStartsWith: op = Op::TextStartsWith; break;
        case B::TextEndsWith: op = Op::TextEndsWith; break;
        case B::TextReplace: op = Op::TextReplace; break;
        case B::TextByteAt: op = Op::TextByteAt; break;
        case B::TextSlice: op = Op::TextSlice; break;
        case B::TextIndexOf: op = Op::TextIndexOf; break;
        case B::TextParseI32Ok: op = Op::TextParseIntOk; break;
        case B::TextParseI32: op = Op::TextParseIntValue; break;
        case B::TextParseI64Ok: op = Op::TextParseIntOk; break;
        case B::TextParseI64: op = Op::TextParseIntValue; break;
        case B::FromAbsolute:
            // 검사된 비율 수량은 이미 한 번 평가되었다.
            // 정확한 변환은 캐스트가 사용하는 것과 같은 Scale이다.
            if (fn_.slots.at(args.front()) != Type::F64 || type != Type::F64) {
                throw std::logic_error("checked from_absolute operand must be f64");
            }
            if (meta.number == 1.0 && meta.offset == 0.0) return args.front();
            op = Op::Scale;
            break;
        case B::None:
            op = !meta.extern_callee.empty() ? Op::ExternCall : Op::Call;
            break;
        default: unsupported(e.pos, "this built-in function");
        }
    }
    const Index dst = slot(type, op == Op::Field || op == Op::IndexArray || op == Op::VecIndex ||
                                     op == Op::SliceIndex || meta.type.is_borrowed_value());
    Instruction& i = fn_.code[append(op, e.pos, dst, std::move(args))];
    if (op == Op::LiveIo) i.integer = static_cast<std::int32_t>(meta.live_op);
    if (op == Op::SecretNew) i.integer = analysis_.exprs.at(&e.args.front()).type.owned_text ? 1 : 0;
    if (meta.builtin == B::TextParseI32Ok || meta.builtin == B::TextParseI32) i.integer = 3;
    if (meta.builtin == B::TextParseI64Ok || meta.builtin == B::TextParseI64) i.integer = 4;
    if (op == Op::Unary || op == Op::Binary) i.text = e.text;
    if (op == Op::MakeRange) i.integer = is_inclusive_range(e.text);
    if (op == Op::ExternCall) {
        const Index id = types_.extern_id(meta.extern_callee);
        if (id == none) unsupported(e.pos, "unknown extern \"C\" function");
        i.target = id;
    }
    if (op == Op::Call) {
        remember_call_requirements(fn_, e, meta);
        i.target = ids_.at(meta.callee);
        i.predicate_call = meta.predicate_call || default_predicate_;
        // 셀로 복제된 기본식은 검사한 모듈 판의 특수화로 디스패치한다.
        i.local_closure_call = meta.closure != nullptr ||
            (meta.callee->local && !(repl_root_ && meta.method_template));
        i.direct_repl_call = repl_root_ && repl_root_->kind == Statement::Kind::Tail &&
                             &e == &repl_root_->values.front();
    }
    if (op == Op::Field || op == Op::TakeField) i.target = meta.field_index;
    if (op == Op::Guard) i.text = "assert";
    if (op == Op::Scale) {
        i.number = meta.number;
        i.offset = meta.offset;
    }
    if (op == Op::ScaleI32) i.integer = meta.i32_scale;
    if (op == Op::ScaleI64) i.i64_scale = meta.i64_scale;
    if (op == Op::Integer) i.integer = effective_receiver_type(e).length;
    if (op == Op::Print) i.text = display_unit(e.args.front());
    if (op == Op::Format) {
        for (const Expr& part : e.args) i.format_units.push_back(display_unit(part));
    }
    if (op == Op::Guard && meta.type.kind == detail::Kind::Never) {
        append(Op::Unreachable, e.pos); // 정적으로 거짓인 단언은 항상 패닉한다.
        live_ = false;
    }
    if (op == Op::Send || op == Op::Receive || op == Op::NextJob || op == Op::SleepUntil ||
        (op == Op::Call && meta.callee->is_async))
        check(e.pos);
    return dst;
}

} // namespace salus::mir::lower_detail
