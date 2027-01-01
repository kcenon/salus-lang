#include "mir_lower_internal.hpp"

namespace salus::mir {
namespace lower_detail {

bool uses_borrowed_struct_mir(const detail::Type& ref_ty) {
    return ref_ty.kind == detail::Kind::Ref && !ref_ty.is_str_ref() && !ref_ty.is_cell_ref() &&
           ref_ty.element &&
           (ref_ty.element->kind == detail::Kind::Struct ||
            ref_ty.element->kind == detail::Kind::Closure ||
            ref_ty.element->kind == detail::Kind::PatientId ||
            ref_ty.element->kind == detail::Kind::Secret) &&
           !(ref_ty.is_mut() && ref_ty.element->structure &&
             (ref_ty.element->structure->is_arc() || ref_ty.element->structure->is_box()));
}

[[noreturn]] void unsupported(Position pos, const std::string& what) {
    throw Diagnostic{pos, "E_MIR", "the MIR backend does not yet support " + what};
}

// 값의 정적 표시 접미사: 수량이면 그 단위, 아니면 빈 값이다.
std::string unit_suffix(const detail::Type& raw) {
    const detail::Type& type = raw.referent();
    const auto& unit = type.kind == detail::Kind::RangeValue ? type.structure->bounded_range()->base.unit : type.unit;
    if (!unit.symbols.empty()) return unit_text(unit);
    return {};
}

// 두 엔진은 배열이 함수에 전달되거나 그 자체가 원소인 경우를 포함해

// 같은 판에 고정된 호출은 피호출자의 서명과 몸체도 함께 남으므로 대상 이름에 조건을 걸지 않는다.
void remember_call_requirements(Function& caller, const Expr& expression, const detail::ExprInfo& checked) {
    if (checked.closure || checked.callee->local ||
        (checked.argument_slots.empty() && checked.excluded_text_sources.empty())) return;
    const auto target = std::pair{checked.callee->pos.file, checked.callee->name};
    if (!checked.argument_slots.empty()) {
        auto& names = caller.call_requirements.named[target];
        for (Index i = 0; i < expression.argument_labels.size(); ++i) {
            const auto& label = expression.argument_labels[i].name;
            if (!label.empty()) names.emplace(checked.argument_slot(i), label);
        }
    }
    if (!checked.excluded_text_sources.empty()) {
        auto& excluded = caller.call_requirements.excluded_text[target];
        excluded.insert(checked.excluded_text_sources.begin(), checked.excluded_text_sources.end());
    }
}

// 지역 함수와 클로저의 코드는 호출자의 판에 고정되지만, 그 안에서 부르는 모듈 함수는 새 판으로
// 바뀔 수 있다. 활성 프레임이 그 지역 코드를 나중에 실행하더라도 필요한 호출 조건을 미리 보존한다.
void inherit_local_requirements(Module& module) {
    // 암시적 drop은 Op::Call로 보이지 않는다. 소유 슬롯의 구조체·열거형·배열을 따라가며
    // 실제 정리 때 부를 수 있는 소멸자를 술어의 호출 그래프에 더한다.
    const auto add_destructors = [&](const Function& function, std::vector<Index>& pending_calls,
                                     FunctionNames& required) {
        std::vector<Type> pending;
        for (const Index owner : function.owners) pending.push_back(function.slots[owner]);
        std::set<Type> seen;
        while (!pending.empty()) {
            const Type type = pending.back();
            pending.pop_back();
            if (!seen.insert(type).second) continue;
            if (type.kind == Type::Array) {
                const auto& array = module.arrays[type.shape];
                if (array.length) pending.push_back(array.element);
            } else if (type.kind == Type::Struct) {
                const auto& shape = module.structures[type.shape];
                if (shape.destructor != none) {
                    const auto& destructor = module.functions[shape.destructor];
                    required.emplace(destructor.pos.file, destructor.name);
                    pending_calls.push_back(shape.destructor);
                }
                pending.insert(pending.end(), shape.fields.begin(), shape.fields.end());
                if (shape.vector_element) pending.push_back(*shape.vector_element);
                for (const auto& variant : shape.variants)
                    pending.insert(pending.end(), variant.begin(), variant.end());
            }
        }
    };
    // CPU 잡은 이미지 전체에 고정된다. 나머지 지역 호출의 순환은 함수 인덱스로 끊는다.
    const auto visit_local_code = [&](std::vector<Index> pending, auto visit) {
        if (pending.empty()) return;
        std::vector<bool> seen(module.functions.size());
        while (!pending.empty()) {
            const Index index = pending.back();
            pending.pop_back();
            if (seen[index]) continue;
            seen[index] = true;
            const auto& function = module.functions[index];
            visit(index, function);
            for (const auto& inst : function.code)
                if (inst.local_closure_call && inst.op != Op::SpawnJob) pending.push_back(inst.target);
        }
    };
    for (auto& function : module.functions) {
        std::vector<Index> pending;
        for (const auto& inst : function.code)
            if (inst.local_closure_call && inst.predicate_call) pending.push_back(inst.target);
        if (pending.empty()) continue;
        std::vector<bool> seen(module.functions.size());
        auto& required = function.call_requirements.pure_targets;
        // 이전 판의 모듈 함수가 이미 호출 스택에 있을 수 있다. 후보가 그 함수를 더 단순한
        // 순수 구현으로 바꿔도, 이전 본문에서 이어질 호출의 효과 제약을 지켜야 한다.
        while (!pending.empty()) {
            const Index index = pending.back();
            pending.pop_back();
            if (seen[index]) continue;
            seen[index] = true;
            const auto& restricted = module.functions[index];
            for (const auto& inst : restricted.code) {
                if (inst.op != Op::Call) continue;
                const auto& target = module.functions[inst.target];
                if (!inst.local_closure_call) required.emplace(target.pos.file, target.name);
                pending.push_back(inst.target);
            }
            add_destructors(restricted, pending, required);
        }
    }
    for (Index index = 0; index < module.functions.size(); ++index) {
        auto& function = module.functions[index];
        std::vector<Index> pinned_calls;
        for (const auto& inst : function.code)
            if (inst.local_closure_call && inst.op != Op::SpawnJob) pinned_calls.push_back(inst.target);
        auto& requirements = function.call_requirements;
        visit_local_code(std::move(pinned_calls), [&](Index target, const Function& local) {
            if (target != index) requirements.include(local.call_requirements);
        });
    }
}


void Lowerer::body(const salus::Function& decl) {
    lower_body(decl);
    if (escape_.empty()) return;

    // 함수를 떠나는 취소: 정상 drop을 수행한 뒤 별도의 출구로 나간다.
    for (Index jump : escape_) fn_.code[jump].target = fn_.code.size();
    std::vector<Index> slots;
    for (auto it = fn_.owners.rbegin(); it != fn_.owners.rend(); ++it)
        if (*it != fn_.protected_result) slots.push_back(*it);
    if (fn_.protected_result != none) slots.push_back(fn_.protected_result);
    if (!slots.empty()) append(Op::Drop, decl.pos, none, std::move(slots));
    append(Op::CancelReturn, decl.pos);
}

void Lowerer::body_repl_cell(const Statement& cell, const std::vector<Parameter>& params,
                             const detail::Signature& signature, Position pos) {
    Scope param_scope;
    for (Index i = 0; i < params.size(); ++i) {
        param_scope.locals.emplace(params[i].name, i);
        bind(params[i].name, i, signature.params.at(i));
    }
    const bool owned_result = types_.owns(fn_.result) && !signature.result.is_borrowed_value();
    if (owned_result) {
        result_ = slot(fn_.result, signature.result.is_borrowed_value());
        fn_.protected_result = result_;
        active_.clear();
    }
    Scope locals{&param_scope, {}};
    const std::vector<Statement>* single_stmt_unused = nullptr;
    (void)single_stmt_unused;
    Index tail = none;
    const Index block = active_.size();
    if (cell.kind == Statement::Kind::LetElse) {
        pattern_let(cell, locals);
    } else {
        Index local = none;
        const bool borrowed_let = cell.kind == Statement::Kind::Let &&
            analysis_.locals.at(&cell).is_borrowed_value();
        if (cell.kind == Statement::Kind::Let) {
            const Position init_pos = cell.values.empty() ? cell.pos : cell.values.front().pos;
            local = slot(types_.lower(analysis_.locals.at(&cell), init_pos), borrowed_let);
        }
        const Index temps = active_.size();
        const Index v = cell.values.empty() ? none : expression(cell.values.front(), locals);
        if (live_) {
            if (cell.kind == Statement::Kind::Let) {
                append(Op::Bind, cell.pos, local, {v});
                locals.locals.emplace(cell.name, local);
                if (repl_binding_outputs_) {
                    if (persist_repl_bindings_) std::erase(active_, local);
                    repl_binding_outputs_->push_back(local);
                }
                bind(cell.name, local, analysis_.locals.at(&cell));
            } else if (cell.kind == Statement::Kind::Tail) {
                tail = v;
            }
            if (cell.kind != Statement::Kind::Tail) close(temps, cell.pos);
        }
    }
    if (live_) {
        if (result_ != none) {
            copy(result_, tail, pos);
            tail = result_;
        }
        close(block, pos);
        finish_return(pos, tail);
    }
    if (escape_.empty()) return;
    for (Index jump : escape_) fn_.code[jump].target = fn_.code.size();
    std::vector<Index> slots;
    for (auto it = fn_.owners.rbegin(); it != fn_.owners.rend(); ++it)
        if (*it != fn_.protected_result) slots.push_back(*it);
    if (fn_.protected_result != none) slots.push_back(fn_.protected_result);
    if (!slots.empty()) append(Op::Drop, pos, none, std::move(slots));
    append(Op::CancelReturn, pos);
}

void Lowerer::site(Position pos) {
    if (debug_ && live_) fn_.code[append(Op::Site, pos)].target = visible_;
}

void Lowerer::bind(const std::string& name, Index slot, const detail::Type& type) {
    if (!debug_) return;
    const bool masked = fn_.phi_map_body || detail::is_protected_type(type);
    fn_.bindings.push_back({name, slot, visible_, detail::type_spelling(type), unit_suffix(type), masked});
    visible_ = fn_.bindings.size() - 1;
}

void Lowerer::lower_body(const salus::Function& decl) {
    const detail::Signature& signature = analysis_.signatures.at(&decl);
    Scope params;
    for (Index i = 0; i < decl.params.size(); ++i) {
        params.locals.emplace(decl.params[i].name, i);
        bind(decl.params[i].name, i, signature.params.at(i));
    }
    for (const Contract& clause : decl.contracts)
        if (clause.kind == Contract::Kind::Post) has_post_ = true;
    const bool owned_result = types_.owns(fn_.result) && !signature.result.is_borrowed_value();
    if (has_post_ || owned_result) result_ = slot(fn_.result, signature.result.is_borrowed_value());
    if (owned_result) {
        fn_.protected_result = result_;
        active_.clear(); // 본문 정리와 사후조건을 거치는 동안 유지된다.
    }
    for (const Contract& clause : decl.contracts) {
        if (clause.kind == Contract::Kind::Pre) guard(clause, params, "pre");
    }
    Scope locals{&params, {}};
    const bool implicit_ok = detail::is_unit_result(signature.result) &&
        (decl.body.empty() || decl.body.back().kind != Statement::Kind::Tail ||
         analysis_.exprs.at(&decl.body.back().values.front()).type.kind == detail::Kind::Void);
    Index tail = statements(
        decl.body, locals, implicit_ok ? Type::Unit : fn_.result, decl.pos,
        !implicit_ok && signature.result.is_borrowed_value());
    if (live_) {
        const Position pos = decl.body.empty() ? decl.pos : decl.body.back().pos;
        if (implicit_ok) tail = make_variant(fn_.result, 0, {}, pos);
        exit(tail, pos);
    }
    if (!has_post_) return;

    // 모든 명시적 반환과 흘러내림은 같은 사후조건에 도달한다.
    for (Index jump : exits_) fn_.code[jump].target = fn_.code.size();
    live_ = true;
    for (const Contract& clause : decl.contracts) {
        if (clause.kind != Contract::Kind::Post) continue;
        const Visible restore(visible_);
        Scope post{&params, {}};
        if (!clause.binding.empty()) {
            post.locals.emplace(clause.binding, result_);
            bind(clause.binding, result_, signature.result);
        }
        guard(clause, post, "post");
    }
    finish_return(decl.pos, result_);
}

void Lowerer::check(Position pos) {
    if (!cancellable_ || !live_) return;
    handler_->push_back(append(Op::JumpCancelled, pos));
}

Index Lowerer::task_scope(const Expr& e, Scope& scope) {
    const bool timed = e.kind == Expr::Kind::Timeout;
    Index deadline = none;
    if (timed) { // 둘러싼 스코프에서 한 번 평가된다.
        deadline = expression(e.args.front(), scope);
        if (!live_) return none;
    }
    const Index group = slot(Type::TaskScope);
    const Index owners = fn_.owners.size();
    append(timed ? Op::TimedOpen : Op::ScopeOpen, e.pos, group, operand(deadline));
    check(e.pos);
    const Index expired = timed ? append(Op::JumpExpired, e.pos, none, {group}) : none;

    std::vector<Index> inner;
    std::vector<Index>* outer = std::exchange(handler_, &inner);
    Scope local{&scope, {{e.text, group}}};
    const Visible restore(visible_);
    detail::Type binder;
    binder.kind = detail::Kind::TaskScope;
    bind(e.text, group, binder);
    expression(e.args.back(), local);
    if (live_) {
        append(Op::ScopeJoin, e.pos, none, {group});
        check(e.pos);
    }
    handler_ = outer;

    // 취소 정리는 스코프 안에서 할당된 모든 소유자를 다룬다.
    std::vector<Index> cleanup(fn_.owners.rbegin(), fn_.owners.rend() - owners);
    Index skip = none;
    if (!inner.empty()) {
        if (live_ && !cleanup.empty()) skip = append(Op::Jump, e.pos);
        for (Index jump : inner) fn_.code[jump].target = fn_.code.size();
        if (!cleanup.empty()) append(Op::Drop, e.pos, none, std::move(cleanup));
        live_ = true;
    }
    if (skip != none) fn_.code[skip].target = fn_.code.size();
    if (expired != none) {
        fn_.code[expired].target = fn_.code.size();
        live_ = true;
    }
    if (!live_) return none;
    const Index done = timed ? slot(Type::Bool) : none;
    append(Op::ScopeClose, e.pos, done, {group});
    check(e.pos);
    return done;
}

std::vector<Index> Lowerer::operand(Index value) {
    return value == none ? std::vector<Index>{} : std::vector<Index>{value};
}

Index Lowerer::slot(Type t, bool borrowed) {
    if (t == Type::Unit) return none;
    const Index index = fn_.slots.size();
    fn_.slots.push_back(t);
    if (!borrowed && types_.owns(t)) {
        fn_.owners.push_back(index);
        active_.push_back(index);
    }
    return index;
}

Index Lowerer::place_ref_slot(Type t) {
    const Index index = slot(t, true);
    if (index != none && t.kind == Type::Array && !types_.owns(t)) {
        fn_.place_refs.push_back(index);
    }
    return index;
}

Index Lowerer::append(Op op, Position pos, Index dst, std::vector<Index> args) {
    Instruction i{};
    i.op = op;
    i.pos = pos;
    i.dst = dst;
    i.args = std::move(args);
    fn_.code.push_back(std::move(i));
    if (debug_) fn_.debug_scopes.push_back(visible_);
    return fn_.code.size() - 1;
}

void Lowerer::copy(Index dst, Index src, Position pos) {
    if (dst != none) append(Op::Copy, pos, dst, {src});
}

void Lowerer::guard(const Contract& clause, Scope& scope, const char* kind) {
    site(clause.pos);
    const Index mark = active_.size();
    const Index condition = expression(clause.predicate, scope);
    close(mark, clause.pos);
    const Index at = append(Op::Guard, clause.pos, none, {condition});
    fn_.code[at].text = kind;
}

void Lowerer::drop_from(Index mark, Position pos) {
    if (active_.size() > mark) {
        std::vector<Index> slots(active_.rbegin(), active_.rend() - mark);
        append(Op::Drop, pos, none, std::move(slots));
    }
}

void Lowerer::close(Index mark, Position pos) {
    if (live_) drop_from(mark, pos);
    active_.resize(mark);
}

Index Lowerer::loop_jump(const Expr& e, Scope& scope) {
    if (e.kind == Expr::Kind::Break && !e.args.empty()) {
        // 값을 결과 슬롯으로 옮긴 뒤 반복의 임시값을 정리한다.
        const Index value = expression(e.args.front(), scope);
        if (!live_) return none;
        copy(loop_->result, value, e.pos);
    }
    drop_from(loop_->mark, e.pos);
    const Index at = append(Op::Jump, e.pos);
    if (e.kind == Expr::Kind::Break) loop_->exits.push_back(at);
    else fn_.code[at].target = loop_->head;
    live_ = false;
    return none;
}

Index Lowerer::loop_site(Position pos) {
    const Index head = fn_.code.size();
    // 단독 문장에는 이미 이 바인딩을 가진 지점이 있다.
    if (debug_ && head && fn_.code.back().op == Op::Site && fn_.code.back().pos == pos &&
        fn_.code.back().target == visible_) return head - 1;
    site(pos);
    return head;
}

std::optional<Lowerer::BoundedLoopSlots> Lowerer::init_bounded_loop(const Expr& e) {
    if (!e.loop_bound) return std::nullopt;
    const Index counter = slot(Type::I64);
    const Index limit = slot(Type::I64);
    const Index one = slot(Type::I64);
    fn_.code[append(Op::Integer, e.pos, counter)].integer = 0;
    fn_.code[append(Op::Integer, e.pos, limit)].integer = *e.loop_bound;
    fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
    return BoundedLoopSlots{counter, limit, one};
}

void Lowerer::step_bounded_loop(const Expr& e, const std::optional<BoundedLoopSlots>& slots) {
    if (!slots) return;
    const Index ok = slot(Type::Bool);
    fn_.code[append(Op::Binary, e.pos, ok, {slots->counter, slots->limit})].text = "<";
    Instruction& guard = fn_.code[append(Op::Guard, e.pos, none, {ok})];
    guard.text = "bounded";
    guard.integer = *e.loop_bound;
    fn_.code[append(Op::Binary, e.pos, slots->counter, {slots->counter, slots->one})].text = "+";
}

Index Lowerer::while_loop(const Expr& e, Scope& scope) {
    const Index base = active_.size();
    const auto bound_slots = init_bounded_loop(e);
    const Index head = loop_site(e.pos);
    LoopTargets targets{base, head, {}};
    LoopTargets* outer = std::exchange(loop_, &targets);
    const bool patterned = e.kind == Expr::Kind::WhileLet;
    const bool shared = patterned && analysis_.exprs.at(&e.args.front()).type.is_borrowed_value();
    const auto slots = patterned ? binding_slots(e.arms.front().patterns.front(), shared) : std::vector<Index>{};
    const Index temps = active_.size();
    const Expr& init = e.args.front();
    const Index value = expression(init, scope);
    std::vector<Index> misses;
    if (live_) {
        const Visible restore(visible_);
        Scope body{&scope, {}};
        if (patterned) {
            const auto& patterns = e.arms.front().patterns;
            const Index tag = pattern_tag(init, value);
            if (!analysis_.exprs.at(&init).pattern_exhaustive) match_patterns(value, tag, patterns, misses);
            project(patterns, slots, value, tag, shared);
            publish_bindings(patterns.front(), slots, body);
        } else if (init.kind != Expr::Kind::Boolean || init.text != "true") {
            const Index at = append(Op::Branch, e.pos, none, {value});
            fn_.code[at].target = fn_.code.size();
            misses.push_back(at);
        }
        drop_from(temps, init.pos);
        step_bounded_loop(e, bound_slots);
        expression(e.args.back(), body);
        if (live_) {
            drop_from(base, e.pos);
            fn_.code[append(Op::Jump, e.pos)].target = head;
        }
    }
    const bool falls_through = !misses.empty();
    if (falls_through) {
        patch_misses(misses);
        drop_from(base, init.pos);
    }
    for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
    active_.resize(base);
    loop_ = outer;
    live_ = falls_through || !targets.exits.empty();
    return none;
}

Index Lowerer::loop_expression(const Expr& e, Scope& scope, Type type, bool borrowed_result) {
    const Index result = slot(type, borrowed_result);
    const Index base = active_.size();
    const auto bound_slots = init_bounded_loop(e);
    const Index head = loop_site(e.pos);
    LoopTargets targets{base, head, {}, result};
    LoopTargets* outer = std::exchange(loop_, &targets);
    {
        const Visible restore(visible_);
        Scope body{&scope, {}};
        step_bounded_loop(e, bound_slots);
        expression(e.args.front(), body);
        if (live_) {
            drop_from(base, e.pos);
            fn_.code[append(Op::Jump, e.pos)].target = head;
        }
    }
    for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
    active_.resize(base);
    loop_ = outer;
    live_ = !targets.exits.empty();
    return result;
}

Index Lowerer::for_await_loop(const Expr& e, Scope& scope) {
    loop_site(e.pos);
    const Expr& source = e.args.front();
    const auto& producer = analysis_.exprs.at(&source).type;
    if (producer.kind == detail::Kind::Never) return expression(source, scope);

    const Index base = active_.size();
    const Index snapshot = slot(types_.lower(producer, source.pos));
    const Index iteration = active_.size();
    const Index original = expression(source, scope);
    if (!live_) { active_.resize(base); return none; }
    copy(snapshot, original, source.pos);
    close(iteration, source.pos);

    const Position await = *e.for_await;
    const Index enter = debug_ ? append(Op::Jump, e.pos) : none;
    const Index head = loop_site(e.pos);
    if (enter != none) fn_.code[enter].target = fn_.code.size();
    const auto* method = analysis_.exprs.at(&e).callee;
    const auto& result = analysis_.signatures.at(method).result;
    const auto& element = detail::option_payload(*result.structure);
    const Index carrier = slot(types_.lower(result, await));
    fn_.code[append(Op::Call, await, carrier, {snapshot})].target = ids_.at(method);
    check(await);
    const Index tag = pattern_tag(result, carrier, await);
    const Index some = integer(Type::I32, 0, await);
    const Index test = compare_branch(tag, some, await, "==");
    fn_.code[test].target = fn_.code.size();

    LoopTargets targets{iteration, head, {}};
    LoopTargets* outer = std::exchange(loop_, &targets);
    {
        const Visible restore(visible_);
        Scope body{&scope, {}};
        const auto& patterns = e.arms.front().patterns;
        const auto slots = binding_slots(patterns.front());
        const Index temps = active_.size();
        const Index item = take_first_payload(carrier, types_.lower(element, await), await);
        project(patterns, slots, item, pattern_tag(element, item, await), false);
        close(temps, await);
        // None과 Some 양쪽에서 컨테이너를 정리한다. 항목은 이미 바인딩으로 이동했다.
        if (types_.owns(fn_.slots.at(carrier))) append(Op::Drop, await, none, {carrier});
        publish_bindings(patterns.front(), slots, body);
        expression(e.args.back(), body);
        if (live_) {
            drop_from(iteration, e.pos);
            fn_.code[append(Op::Jump, e.pos)].target = head;
        }
    }
    loop_ = outer;
    fn_.code[test].otherwise = fn_.code.size();
    live_ = true;
    drop_from(iteration, await);
    for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
    active_.resize(iteration);
    close(base, e.pos);
    return none;
}

Index Lowerer::for_loop(const Expr& e, Scope& scope) {
    if (e.for_await) return for_await_loop(e, scope);
    loop_site(e.pos);
    const Expr& iterable = e.args.front();
    const auto& sequence = analysis_.exprs.at(&iterable).type;
    if (sequence.kind == detail::Kind::Never) return expression(iterable, scope);
    const bool range = sequence.kind == detail::Kind::Range;
    const bool is_slice = sequence.kind == detail::Kind::Slice;
    const bool shared = sequence.is_borrowed_value();

    const Index base = active_.size();
    Index snapshot = shared ? none : slot(types_.lower(sequence, iterable.pos));
    const Index iteration = active_.size();
    const Index value = expression(iterable, scope);
    if (!live_) { active_.resize(base); return none; }
    if (shared) snapshot = value;
    else copy(snapshot, value, iterable.pos);
    close(iteration, iterable.pos); // 반복 가능 식보다 오래 사는 것은 스냅숏뿐이다.

    Index index = none, end = none, one = none;
    if (!range) {
        index = slot(Type::I32);
        end = slot(Type::I32);
        one = slot(Type::I32);
        fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
        if (is_slice) append(Op::SliceLen, e.pos, end, {snapshot});
        else if (shared) append(Op::VecLen, e.pos, end, {snapshot});
        else fn_.code[append(Op::Integer, e.pos, end)].integer = sequence.length;
        fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
    }
    const auto bound_slots = init_bounded_loop(e);
    // 문장 지점은 반복 가능 식의 평가보다 앞선다. 역방향 간선에서는 반복 가능 식을
    // 평가하거나 두 번 멈추지 않고 그 소스 위치를 다시 방문한다.
    const Index enter = debug_ ? append(Op::Jump, e.pos) : none;
    const Index head = fn_.code.size();
    site(e.pos);
    if (enter != none) fn_.code[enter].target = fn_.code.size();
    const Index more = slot(Type::Bool);
    if (range) append(Op::RangeHasNext, e.pos, more, {snapshot});
    else fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
    const Index test = append(Op::Branch, e.pos, none, {more});
    fn_.code[test].target = fn_.code.size();

    LoopTargets targets{iteration, head, {}};
    LoopTargets* outer = std::exchange(loop_, &targets);
    {
        const Visible restore(visible_);
        Scope body{&scope, {}};
        step_bounded_loop(e, bound_slots);
        const auto& patterns = e.arms.front().patterns;
        const detail::Type& seq_val = sequence.referent();
        const detail::Type* element =
            is_slice ? seq_val.element.get()
                     : (shared ? seq_val.structure->vector_element() : seq_val.element.get());
        const Type element_type = range ? Type(Type::I32) : types_.lower(*element, e.pos);
        // 소유 반복에서는 바인딩 슬롯이 임시 원소보다 오래 살아야 한다.
        const bool borrowed_elements = shared || is_slice;
        const auto owned_slots = borrowed_elements ? std::vector<Index>{} : binding_slots(patterns.front());
        const Index temps = active_.size();
        const Index item = slot(element_type, borrowed_elements);
        if (range) {
            append(Op::RangeTake, e.pos, item, {snapshot});
        } else {
            const Op get = is_slice ? Op::SliceIndex
                                    : (shared ? Op::VecElement
                                              : (types_.owns(element_type) ? Op::TakeElement : Op::IndexArray));
            append(get, e.pos, item, {snapshot, index});
            fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
        }
        const auto slots = borrowed_elements ? binding_slots(patterns.front(), true, item) : owned_slots;
        const Index tag = range ? item : pattern_tag(*element, item, e.pos);
        project(patterns, slots, item, tag, borrowed_elements);
        close(temps, e.pos);
        publish_bindings(patterns.front(), slots, body);
        expression(e.args.back(), body);
        if (live_) {
            drop_from(iteration, e.pos);
            fn_.code[append(Op::Jump, e.pos)].target = head;
        }
    }
    loop_ = outer;
    fn_.code[test].otherwise = fn_.code.size();
    for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
    active_.resize(iteration);
    live_ = true;
    close(base, e.pos); // break나 소진 시 방문하지 않은 이동 전용 원소를 drop한다.
    return none;
}

const detail::Type& Lowerer::effective_receiver_type(const Expr& call_expr) const {
    const auto& meta = analysis_.exprs.at(&call_expr);
    const Expr& recv_e = call_expr.args.front();
    const detail::Type* cur = &analysis_.exprs.at(&recv_e).type.referent();
    if (recv_e.kind == Expr::Kind::Unary && recv_e.text == "*" && !recv_e.args.empty()) {
        const detail::Type& star_inner = analysis_.exprs.at(&recv_e.args.front()).type;
        if (!star_inner.is_ref() && engine_detail::is_box(star_inner)) {
            cur = &engine_detail::box_payload(star_inner).referent();
        }
    }
    for (std::size_t d = 0; d < meta.box_deref_depth; ++d) {
        cur = &engine_detail::box_payload(cur->referent()).referent();
    }
    return *cur;
}

Index Lowerer::lower_method_receiver(const Expr& call_expr, Scope& scope, bool borrow) {
    const auto& meta = analysis_.exprs.at(&call_expr);
    const Expr& arg_e = call_expr.args.front();
    const bool arg_is_box_deref = arg_e.kind == Expr::Kind::Unary && arg_e.text == "*" && !arg_e.args.empty() &&
        !analysis_.exprs.at(&arg_e.args.front()).type.is_ref() &&
        engine_detail::is_box(analysis_.exprs.at(&arg_e.args.front()).type);
    if (arg_is_box_deref && !borrow && meta.box_deref_depth == 0) {
        return expression(arg_e, scope, false);
    }
    const bool unwrap_deref = borrow && arg_e.kind == Expr::Kind::Unary && arg_e.text == "*" &&
        !arg_e.args.empty() &&
        (analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Struct ||
         (call_expr.kind == Expr::Kind::Index &&
          analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Array));
    Index value = (arg_is_box_deref || unwrap_deref)
        ? expression(arg_e.args.front(), scope, true)
        : expression(arg_e, scope, borrow || meta.box_deref_depth > 0);
    if (!live_) return none;
    detail::Type cur_dt = analysis_.exprs.at(&arg_e).type;
    if (arg_is_box_deref) {
        const detail::Type unwrapped = engine_detail::box_payload(analysis_.exprs.at(&arg_e.args.front()).type);
        const Index inner_val = slot(types_.lower(unwrapped, arg_e.pos), true);
        fn_.code[append(Op::Field, arg_e.pos, inner_val, {value})].target = 0;
        value = inner_val;
        cur_dt = unwrapped;
    }
    for (std::size_t d = 0; d < meta.box_deref_depth; ++d) {
        const detail::Type next_dt = engine_detail::box_payload(cur_dt.referent());
        const Index next_val = slot(types_.lower(next_dt, arg_e.pos), true);
        fn_.code[append(Op::Field, arg_e.pos, next_val, {value})].target = 0;
        value = next_val;
        cur_dt = next_dt;
    }
    return value;
}

Index Lowerer::vector_retain(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const auto& predicate = info.closure->body;
    const Type element = types_.lower(analysis_.signatures.at(&predicate).params.front(), e.pos);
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
    const Type raw_elem = element.kind == Type::Ref ? types_.ref_element(element) : element;
    const Index raw_item = slot(raw_elem, true);
    append(Op::VecElement, e.pos, raw_item, {vector, index});
    Index item = raw_item;
    if (element.kind == Type::Ref) {
        item = slot(element, true);
        append(Op::RefAddress, e.pos, item, {raw_item});
    }
    const Index kept = slot(Type::Bool);
    auto& call = fn_.code[append(Op::Call, e.pos, kept, {item})];
    call.target = ids_.at(&predicate);
    call.local_closure_call = true;
    call.predicate_call = info.predicate_call;

    const Index choose = append(Op::Branch, e.pos, none, {kept});
    fn_.code[choose].target = fn_.code.size();
    append(Op::VecRetainKeep, e.pos, none, {vector, index});
    const Index advance = append(Op::Jump, e.pos);
    fn_.code[choose].otherwise = fn_.code.size();
    const Index mark = active_.size();
    const Index removed = types_.owns(raw_elem) ? slot(raw_elem) : none;
    append(Op::VecRetainReject, e.pos, removed, {vector, index});
    close(mark, e.pos);

    fn_.code[advance].target = fn_.code.size();
    fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
    fn_.code[append(Op::Jump, e.pos)].target = head;
    fn_.code[test].otherwise = fn_.code.size();
    append(Op::VecRetainFinish, e.pos, none, {vector});
    return none;
}

Index Lowerer::phi_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index receiver = lower_method_receiver(e, scope, false);
    if (!live_) return none;
    Index unwrapped = receiver;
    if (fn_.slots.at(receiver) == Type::Phi) {
        unwrapped = slot(Type::Text);
        append(Op::Reveal, e.pos, unwrapped, {receiver});
    }
    const auto& mapper = *info.closure;
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) {
        args.push_back(*scope.find(capture.name));
    }
    args.push_back(unwrapped);
    const Type result_type = types_.lower(info.type, e.pos);
    const bool wrap_text_phi = result_type == Type::Phi;
    const Type call_type = wrap_text_phi ? Type::Text : result_type;
    const Index mapped = slot(call_type);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    if (wrap_text_phi) {
        const Index out = slot(Type::Phi);
        append(Op::Protect, e.pos, out, {mapped});
        return out;
    }
    return mapped;
}

Index Lowerer::option_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index receiver = lower_method_receiver(e, scope, false);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const detail::Type& recv_t = effective_receiver_type(e);
    const Index tag = pattern_tag(recv_t, receiver, e.pos);
    const Index some = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, some, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index some_mark = active_.size();
    const Type in_type = types_.lower(
        recv_t.structure->variants.front().fields.front(), e.pos);
    const Index payload = slot(in_type);
    auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
    ext.target = 1;
    ext.integer = 0;
    const auto& mapper = *info.closure;
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
    args.push_back(payload);
    const Type out_inner = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
    const Index mapped = slot(out_inner);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    const Index wrapped = make_variant(result_type, 0, {mapped}, e.pos);
    copy(result, wrapped, e.pos);
    close(some_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    const Index none_mark = active_.size();
    const Index none_val = make_variant(result_type, 1, {}, e.pos);
    copy(result, none_val, e.pos);
    close(none_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::result_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index receiver = lower_method_receiver(e, scope, false);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const detail::Type& recv_t = effective_receiver_type(e);
    const Index tag = pattern_tag(recv_t, receiver, e.pos);
    const Index ok = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, ok, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index ok_mark = active_.size();
    const auto& src_struct = *recv_t.structure;
    const Type in_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
    const Index payload = slot(in_type);
    auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
    ext.target = 1;
    ext.integer = 0;
    const auto& mapper = *info.closure;
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
    args.push_back(payload);
    const Type out_inner = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
    const Index mapped = slot(out_inner);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    const Index wrapped = make_variant(result_type, 0, {mapped}, e.pos);
    copy(result, wrapped, e.pos);
    close(ok_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    const Index err_mark = active_.size();
    const Type err_type = types_.lower(src_struct.variants.at(1).fields.front(), e.pos);
    const Index err_val = slot(err_type);
    auto& err_ext = fn_.code[append(types_.owns(err_type) ? Op::TakeField : Op::Field, e.pos, err_val, {receiver})];
    err_ext.target = 1;
    err_ext.integer = 1;
    const Index wrapped_err = make_variant(result_type, 1, {err_val}, e.pos);
    copy(result, wrapped_err, e.pos);
    close(err_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::result_map_or(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const detail::Type& recv_t = effective_receiver_type(e);
    const auto& src_struct = *recv_t.structure;
    const Type in_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
    const bool borrow_receiver = !types_.owns(in_type);
    const Index receiver = lower_method_receiver(e, scope, borrow_receiver);
    if (!live_) return none;
    const Index fallback = expression(e.args[1], scope);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const Index tag = pattern_tag(recv_t, receiver, e.pos);
    const Index ok = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, ok, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index ok_mark = active_.size();
    const Index payload = slot(in_type);
    auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
    ext.target = 1;
    ext.integer = 0;
    const auto& mapper = *info.closure;
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
    args.push_back(payload);
    const Index mapped = slot(result_type);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    call.predicate_call = info.predicate_call;
    copy(result, mapped, e.pos);
    close(ok_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    copy(result, fallback, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::vector_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Type out_vec_type = types_.lower(info.type, e.pos);
    const Index out_vec = slot(out_vec_type);
    append(Op::MakeStruct, e.pos, out_vec, {});
    const auto& mapper = *info.closure;
    const Type in_elem = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
    const Type out_elem = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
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
    const Index item = slot(in_elem, true);
    append(Op::VecElement, e.pos, item, {vector, index});
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
    args.push_back(item);
    const Index mapped = slot(out_elem);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    append(Op::VecPush, e.pos, none, {out_vec, mapped});
    close(iter_mark, e.pos);

    fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
    fn_.code[append(Op::Jump, e.pos)].target = head;
    fn_.code[test].otherwise = fn_.code.size();
    return out_vec;
}

bool Lowerer::is_owned_detail(const detail::Type& type) {
    const detail::Type* cur = &type;
    while (cur->kind == detail::Kind::Array && cur->element) cur = cur->element.get();
    if (cur->kind == detail::Kind::Ref) {
        return !cur->is_cell_ref() && !cur->is_str_ref() && cur->element && is_owned_detail(*cur->element);
    }
    return cur->owned_text || cur->kind == detail::Kind::Phi || cur->kind == detail::Kind::Secret ||
           cur->kind == detail::Kind::PatientId ||
           cur->kind == detail::Kind::Struct || cur->kind == detail::Kind::Cell ||
           cur->kind == detail::Kind::Closure || cur->kind == detail::Kind::Bytes ||
           cur->kind == detail::Kind::TcpListener || cur->kind == detail::Kind::TcpStream ||
           cur->kind == detail::Kind::Terminal || cur->kind == detail::Kind::StrMap;
}

Index Lowerer::emit_clone_value(Index src_slot, const detail::Type& raw_type, Position pos) {
    const auto clone_scalar_or_read = [&](Type dst_type) {
        const Index out = slot(dst_type);
        if (fn_.slots.at(src_slot).kind == Type::Ref) append(Op::RefRead, pos, out, {src_slot});
        else copy(out, src_slot, pos);
        return out;
    };
    const detail::Type& type = raw_type.referent();
    if (type.kind == detail::Kind::Phi) {
        if (!type.element) return clone_scalar_or_read(Type::Phi);
        return emit_clone_value(src_slot, *type.element, pos);
    }
    if (type.kind == detail::Kind::PatientId || !is_owned_detail(type) ||
        (type.kind == detail::Kind::Text && type.owned_text)) {
        return clone_scalar_or_read(types_.lower(type, pos));
    }
    if (type.kind == detail::Kind::Struct && type.structure && type.structure->is_arc()) {
        const Index out = slot(types_.lower(type, pos));
        append(Op::ArcClone, pos, out, {src_slot});
        return out;
    }
    if (type.kind == detail::Kind::Struct && type.structure && type.structure->is_box()) {
        const Type box_type = types_.lower(type, pos);
        const detail::Type& elem_type = type.structure->fields.front();
        const Index elem_slot = slot(types_.lower(elem_type, pos), true);
        fn_.code[append(Op::Field, pos, elem_slot, {src_slot})].target = 0;
        const Index cloned_elem = emit_clone_value(elem_slot, elem_type, pos);
        const Index out_box = slot(box_type);
        append(Op::MakeStruct, pos, out_box, {cloned_elem});
        return out_box;
    }
    if (type.kind == detail::Kind::Struct && type.structure && type.structure->is_tuple()) {
        const Type tup_type = types_.lower(type, pos);
        std::vector<Index> cloned_fields;
        cloned_fields.reserve(type.structure->fields.size());
        for (Index i = 0; i < type.structure->fields.size(); ++i) {
            const detail::Type& ftype = type.structure->fields[i];
            const Index fslot = slot(types_.lower(ftype, pos), true);
            fn_.code[append(Op::Field, pos, fslot, {src_slot})].target = i;
            cloned_fields.push_back(emit_clone_value(fslot, ftype, pos));
        }
        const Index out_tup = slot(tup_type);
        append(Op::MakeStruct, pos, out_tup, std::move(cloned_fields));
        return out_tup;
    }
    if (detail::is_checked_result(type)) {
        const Type res_type = types_.lower(type, pos);
        const Index result = slot(res_type);
        const Index tag = pattern_tag(type, src_slot, pos);
        const Index ok_tag = integer(Type::I32, 0, pos);
        const Index test = compare_branch(tag, ok_tag, pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index ok_mark = active_.size();
        if (type.structure->variants.front().fields.empty()) {
            copy(result, make_variant(res_type, 0, {}, pos), pos);
        } else {
            const detail::Type& ok_type = detail::result_success_type(*type.structure);
            const Index payload = slot(types_.lower(ok_type, pos), true);
            auto& ext = fn_.code[append(Op::Field, pos, payload, {src_slot})];
            ext.target = 1;
            ext.integer = 0;
            const Index cloned_ok = emit_clone_value(payload, ok_type, pos);
            copy(result, make_variant(res_type, 0, {cloned_ok}, pos), pos);
        }
        close(ok_mark, pos);
        const Index skip = append(Op::Jump, pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index err_mark = active_.size();
        if (type.structure->variants.at(1).fields.empty()) {
            copy(result, make_variant(res_type, 1, {}, pos), pos);
        } else {
            const detail::Type& err_type = detail::result_error_type(*type.structure);
            const Index payload = slot(types_.lower(err_type, pos), true);
            auto& ext = fn_.code[append(Op::Field, pos, payload, {src_slot})];
            ext.target = 1;
            ext.integer = 1;
            const Index cloned_err = emit_clone_value(payload, err_type, pos);
            copy(result, make_variant(res_type, 1, {cloned_err}, pos), pos);
        }
        close(err_mark, pos);
        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }
    if (type.kind == detail::Kind::Array && type.element) {
        const Type arr_type = types_.lower(type, pos);
        const Type elem_mir = types_.lower(*type.element, pos);
        std::vector<Index> elems;
        elems.reserve(static_cast<std::size_t>(type.length));
        for (std::int32_t idx = 0; idx < type.length; ++idx) {
            const Index idx_slot = integer(Type::I32, idx, pos);
            const Index elem_slot = slot(elem_mir, true);
            append(Op::IndexArray, pos, elem_slot, {src_slot, idx_slot});
            elems.push_back(emit_clone_value(elem_slot, *type.element, pos));
        }
        const Index out_arr = slot(arr_type);
        append(Op::MakeArray, pos, out_arr, std::move(elems));
        return out_arr;
    }
    if (type.kind == detail::Kind::Struct && type.structure && type.structure->vector_element()) {
        const Type vec_type = types_.lower(type, pos);
        const Index out_vec = slot(vec_type);
        append(Op::MakeStruct, pos, out_vec, {});
        const auto& elem_type = *type.structure->vector_element();
        const Type elem_mir = types_.lower(elem_type, pos);
        const Index index = slot(Type::I32);
        const Index one = slot(Type::I32);
        const Index end = slot(Type::I32);
        fn_.code[append(Op::Integer, pos, index)].integer = 0;
        fn_.code[append(Op::Integer, pos, one)].integer = 1;
        append(Op::VecLen, pos, end, {src_slot});

        const Index head = fn_.code.size();
        const Index more = slot(Type::Bool);
        fn_.code[append(Op::Binary, pos, more, {index, end})].text = "<";
        const Index test = append(Op::Branch, pos, none, {more});
        fn_.code[test].target = fn_.code.size();
        const Index iter_mark = active_.size();
        const Index item = slot(elem_mir, true);
        append(Op::VecElement, pos, item, {src_slot, index});
        const Index cloned_item = emit_clone_value(item, elem_type, pos);
        append(Op::VecPush, pos, none, {out_vec, cloned_item});
        close(iter_mark, pos);

        fn_.code[append(Op::Binary, pos, index, {index, one})].text = "+";
        fn_.code[append(Op::Jump, pos)].target = head;
        fn_.code[test].otherwise = fn_.code.size();
        return out_vec;
    }
    if (detail::is_option(type)) {
        const Type opt_type = types_.lower(type, pos);
        const Index result = slot(opt_type);
        const Index tag = pattern_tag(type, src_slot, pos);
        const Index some = integer(Type::I32, 0, pos);
        const Index test = compare_branch(tag, some, pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index some_mark = active_.size();
        const detail::Type& payload_type = type.structure->variants.front().fields.front();
        const Index payload = slot(types_.lower(payload_type, pos), true);
        auto& ext = fn_.code[append(Op::Field, pos, payload, {src_slot})];
        ext.target = 1;
        ext.integer = 0;
        const Index cloned_payload = emit_clone_value(payload, payload_type, pos);
        const Index wrapped = make_variant(opt_type, 0, {cloned_payload}, pos);
        copy(result, wrapped, pos);
        close(some_mark, pos);
        const Index skip = append(Op::Jump, pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index none_mark = active_.size();
        const Index none_val = make_variant(opt_type, 1, {}, pos);
        copy(result, none_val, pos);
        close(none_mark, pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }
    if (type.kind == detail::Kind::Struct && type.structure) {
        if (const auto it = analysis_.element_clone_methods.find(type.structure);
            it != analysis_.element_clone_methods.end()) {
            const Index out = slot(types_.lower(type, pos));
            auto& call = fn_.code[append(Op::Call, pos, out, {src_slot})];
            call.target = ids_.at(it->second);
            return out;
        }
    }
    unsupported(pos, "cloning this value");
}

Index Lowerer::cloned_receiver(const Expr& e, Scope& scope) {
    const Index receiver = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    return emit_clone_value(receiver, effective_receiver_type(e), e.pos);
}

Index Lowerer::vector_filter(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Type out_vec_type = types_.lower(info.type, e.pos);
    const Index out_vec = slot(out_vec_type);
    append(Op::MakeStruct, e.pos, out_vec, {});
    const auto& predicate = *info.closure;
    const Type elem = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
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
    const Index item = slot(elem, true);
    append(Op::VecElement, e.pos, item, {vector, index});
    std::vector<Index> args;
    args.reserve(predicate.captures.size() + 1);
    for (const auto& capture : predicate.captures) args.push_back(*scope.find(capture.name));
    args.push_back(item);
    const Index kept = slot(Type::Bool);
    auto& call = fn_.code[append(Op::Call, e.pos, kept, std::move(args))];
    call.target = ids_.at(&predicate.body);
    call.local_closure_call = true;
    const Index choose = append(Op::Branch, e.pos, none, {kept});
    fn_.code[choose].target = fn_.code.size();
    append(Op::VecPush, e.pos, none, {out_vec, item});
    const Index advance = append(Op::Jump, e.pos);
    fn_.code[choose].otherwise = fn_.code.size();
    fn_.code[advance].target = fn_.code.size();

    fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
    fn_.code[append(Op::Jump, e.pos)].target = head;
    fn_.code[test].otherwise = fn_.code.size();
    return out_vec;
}

Index Lowerer::variant_tag_check(const Expr& e, Scope& scope, bool expect_zero) {
    const Index receiver = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Index tag = pattern_tag(effective_receiver_type(e), receiver, e.pos);
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index dst = slot(Type::Bool);
    fn_.code[append(Op::Binary, e.pos, dst, {tag, zero})].text = expect_zero ? "==" : "!=";
    return dst;
}

Index Lowerer::variant_unwrap_or(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index receiver = lower_method_receiver(e, scope, false);
    if (!live_) return none;
    const Index fallback = expression(e.args[1], scope);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const Index tag = pattern_tag(effective_receiver_type(e), receiver, e.pos);
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, zero, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index ok_mark = active_.size();
    const Index payload = slot(result_type);
    auto& ext = fn_.code[append(types_.owns(result_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
    ext.target = 1;
    ext.integer = 0;
    copy(result, payload, e.pos);
    close(ok_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    copy(result, fallback, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::option_and_then(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index receiver = lower_method_receiver(e, scope, false);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const detail::Type& recv_t = effective_receiver_type(e);
    const Index tag = pattern_tag(recv_t, receiver, e.pos);
    const Index some = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, some, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index some_mark = active_.size();
    const Type in_type = types_.lower(
        recv_t.structure->variants.front().fields.front(), e.pos);
    const Index payload = slot(in_type);
    auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
    ext.target = 1;
    ext.integer = 0;
    const auto& mapper = *info.closure;
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
    args.push_back(payload);
    const Index mapped = slot(result_type);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    copy(result, mapped, e.pos);
    close(some_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    const Index none_mark = active_.size();
    const Index none_val = make_variant(result_type, 1, {}, e.pos);
    copy(result, none_val, e.pos);
    close(none_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::result_and_then(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index receiver = lower_method_receiver(e, scope, false);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const detail::Type& recv_t = effective_receiver_type(e);
    const Index tag = pattern_tag(recv_t, receiver, e.pos);
    const Index ok = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, ok, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index ok_mark = active_.size();
    const auto& src_struct = *recv_t.structure;
    const Type in_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
    const Index payload = slot(in_type);
    auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
    ext.target = 1;
    ext.integer = 0;
    const auto& mapper = *info.closure;
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
    args.push_back(payload);
    const Index mapped = slot(result_type);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    copy(result, mapped, e.pos);
    close(ok_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    const Index err_mark = active_.size();
    const Type err_type = types_.lower(src_struct.variants.at(1).fields.front(), e.pos);
    const Index err_val = slot(err_type);
    auto& err_ext = fn_.code[append(types_.owns(err_type) ? Op::TakeField : Op::Field, e.pos, err_val, {receiver})];
    err_ext.target = 1;
    err_ext.integer = 1;
    const Index wrapped_err = make_variant(result_type, 1, {err_val}, e.pos);
    copy(result, wrapped_err, e.pos);
    close(err_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::result_map_err(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index receiver = lower_method_receiver(e, scope, false);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const detail::Type& recv_t = effective_receiver_type(e);
    const Index tag = pattern_tag(recv_t, receiver, e.pos);
    const Index ok = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(tag, ok, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index ok_mark = active_.size();
    const auto& src_struct = *recv_t.structure;
    if (src_struct.variants.front().fields.empty()) {
        const Index wrapped_ok = make_variant(result_type, 0, {}, e.pos);
        copy(result, wrapped_ok, e.pos);
    } else {
        const Type ok_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
        const Index ok_val = slot(ok_type);
        auto& ok_ext = fn_.code[append(types_.owns(ok_type) ? Op::TakeField : Op::Field, e.pos, ok_val, {receiver})];
        ok_ext.target = 1;
        ok_ext.integer = 0;
        const Index wrapped_ok = make_variant(result_type, 0, {ok_val}, e.pos);
        copy(result, wrapped_ok, e.pos);
    }
    close(ok_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    const Index err_mark = active_.size();
    const Type err_type = types_.lower(src_struct.variants.at(1).fields.front(), e.pos);
    const Index err_val = slot(err_type);
    auto& err_ext = fn_.code[append(types_.owns(err_type) ? Op::TakeField : Op::Field, e.pos, err_val, {receiver})];
    err_ext.target = 1;
    err_ext.integer = 1;
    const auto& mapper = *info.closure;
    std::vector<Index> args;
    args.reserve(mapper.captures.size() + 1);
    for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
    args.push_back(err_val);
    const Type out_err = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
    const Index mapped = slot(out_err);
    auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
    call.target = ids_.at(&mapper.body);
    call.local_closure_call = true;
    const Index wrapped_err = make_variant(result_type, 1, {mapped}, e.pos);
    copy(result, wrapped_err, e.pos);
    close(err_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::vector_is_empty(const Expr& e, Scope& scope) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Index len = slot(Type::I32);
    append(Op::VecLen, e.pos, len, {vector});
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index dst = slot(Type::Bool);
    fn_.code[append(Op::Binary, e.pos, dst, {len, zero})].text = "==";
    return dst;
}

Index Lowerer::vector_pop(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index vector = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const Index len = slot(Type::I32);
    append(Op::VecLen, e.pos, len, {vector});
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(len, zero, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index empty_mark = active_.size();
    const Index none_val = make_variant(result_type, 1, {}, e.pos);
    copy(result, none_val, e.pos);
    close(empty_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    const Index pop_mark = active_.size();
    const Index one = integer(Type::I32, 1, e.pos);
    const Index last = slot(Type::I32);
    fn_.code[append(Op::Binary, e.pos, last, {len, one})].text = "-";
    const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
    const Index removed = slot(elem_type);
    append(Op::VecRemove, e.pos, removed, {vector, last});
    const Index some_val = make_variant(result_type, 0, {removed}, e.pos);
    copy(result, some_val, e.pos);
    close(pop_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::slice_len(const Expr& e, Scope& scope) {
    const Index slice = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Index dst = slot(Type::I32);
    append(Op::SliceLen, e.pos, dst, {slice});
    return dst;
}

Index Lowerer::slice_is_empty(const Expr& e, Scope& scope) {
    const Index slice = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Index len = slot(Type::I32);
    append(Op::SliceLen, e.pos, len, {slice});
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index dst = slot(Type::Bool);
    fn_.code[append(Op::Binary, e.pos, dst, {len, zero})].text = "==";
    return dst;
}

Index Lowerer::slice_get(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
    const Index slice = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Index idx = expression(e.args.at(1), scope);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const Index len = slot(Type::I32);
    append(Op::SliceLen, e.pos, len, {slice});
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index in_lo = compare_branch(idx, zero, e.pos, ">=");
    fn_.code[in_lo].target = fn_.code.size();
    const Index in_hi = compare_branch(idx, len, e.pos, "<");

    fn_.code[in_hi].target = fn_.code.size();
    const Index some_mark = active_.size();
    const Type elem_type = types_.lower(*effective_receiver_type(e).element, e.pos);
    const Index elem = slot(elem_type, true);
    append(Op::SliceIndex, e.pos, elem, {slice, idx});
    const Index some_val = make_variant(result_type, 0, {elem}, e.pos);
    copy(result, some_val, e.pos);
    close(some_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    const Index none_at = fn_.code.size();
    fn_.code[in_lo].otherwise = none_at;
    fn_.code[in_hi].otherwise = none_at;
    const Index empty_mark = active_.size();
    const Index none_val = make_variant(result_type, 1, {}, e.pos);
    copy(result, none_val, e.pos);
    close(empty_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

Index Lowerer::slice_first_or_last(const Expr& e, Scope& scope, const detail::ExprInfo& info, bool first) {
    const Index slice = lower_method_receiver(e, scope, true);
    if (!live_) return none;
    const Type result_type = types_.lower(info.type, e.pos);
    const Index result = slot(result_type);
    const Index len = slot(Type::I32);
    append(Op::SliceLen, e.pos, len, {slice});
    const Index zero = integer(Type::I32, 0, e.pos);
    const Index test = compare_branch(len, zero, e.pos, "==");

    fn_.code[test].target = fn_.code.size();
    const Index empty_mark = active_.size();
    const Index none_val = make_variant(result_type, 1, {}, e.pos);
    copy(result, none_val, e.pos);
    close(empty_mark, e.pos);
    const Index skip = append(Op::Jump, e.pos);

    fn_.code[test].otherwise = fn_.code.size();
    const Index some_mark = active_.size();
    Index idx = zero;
    if (!first) {
        const Index one = integer(Type::I32, 1, e.pos);
        idx = slot(Type::I32);
        fn_.code[append(Op::Binary, e.pos, idx, {len, one})].text = "-";
    }
    const Type elem_type = types_.lower(*effective_receiver_type(e).element, e.pos);
    const Index elem = slot(elem_type, true);
    append(Op::SliceIndex, e.pos, elem, {slice, idx});
    const Index some_val = make_variant(result_type, 0, {elem}, e.pos);
    copy(result, some_val, e.pos);
    close(some_mark, e.pos);

    fn_.code[skip].target = fn_.code.size();
    live_ = true;
    return result;
}

} // namespace lower_detail

using namespace lower_detail;

void collect_param_ranges(const detail::Signature& sig, Function& fn) {
    const Index count = std::min<Index>(fn.parameters, sig.params.size());
    for (Index i = 0; i < count; ++i) {
        const auto& param = sig.params[i];
        if (param.is_borrowed_value() ||
            param.kind != detail::Kind::RangeValue || !param.structure || !param.structure->bounded_range()) {
            continue;
        }
        const auto& br = *param.structure->bounded_range();
        if (const auto* ib = std::get_if<detail::RangeBounds<std::int64_t>>(&br.bounds)) {
            int bits = 0;
            bool is_signed = true;
            switch (br.base.kind) {
            case detail::Kind::UInt8: bits = 8; is_signed = false; break;
            case detail::Kind::UInt16: bits = 16; is_signed = false; break;
            case detail::Kind::UInt32: bits = 32; is_signed = false; break;
            case detail::Kind::UInt64: bits = 64; is_signed = false; break;
            case detail::Kind::Int8: bits = 8; is_signed = true; break;
            case detail::Kind::Int16: bits = 16; is_signed = true; break;
            case detail::Kind::Int64: bits = 64; is_signed = true; break;
            case detail::Kind::Int32: bits = 32; is_signed = true; break;
            default: break;
            }
            if (bits != 0) {
                fn.param_ranges.push_back(IntRangeHint{i, ib->lower, ib->upper, ib->inclusive, is_signed, bits});
            }
        }
    }
}

Module lower(const salus::Program& program, bool debug, std::optional<char> safety_class, bool allow_precise_io) {
    return lower(program, detail::analyze(program, true, nullptr, nullptr, nullptr, safety_class),
                 debug, false, safety_class, allow_precise_io);
}

// 호출 명령과 소멸자에서 쓸 함수 인덱스를 먼저 정한다. 개별 본문을 변환할 때 아직 변환되지 않은 함수도 가리킬 수 있다.
Module lower(const salus::Program& program, const detail::Analysis& analysis, bool debug, bool retain_destructors,
             std::optional<char> safety_class, bool allow_precise_io) {
    Module module;
    FunctionIds ids;
    std::vector<const salus::Function*> declarations;
    for (const auto& f : program.functions) {
        if (f.type_parameter) continue;
        ids.emplace(&f, declarations.size());
        declarations.push_back(&f);
    }
    // 동명 선언도 서로 다른 함수 인덱스를 받는다. 호출은 검사에서 해석한 AST 선언을
    // 사용하므로 지역 함수의 이름을 모듈 수준의 리로드 대상에 등록할 필요가 없다.
    for (const auto* fn : analysis.local_functions) {
        ids.emplace(fn, declarations.size());
        declarations.push_back(fn);
    }
    for (const auto& closure : analysis.closures) {
        ids.emplace(&closure->body, declarations.size());
        declarations.push_back(&closure->body);
    }
    // 살아 있는 객체는 편집된 소스에서 그 타입의 마지막 생성보다 오래 남을 수 있다.
    if (debug || retain_destructors) {
        for (const auto& structure : program.structures) {
            if (!structure.destructor || structure.type_parameter) continue;
            ids.emplace(&*structure.destructor, declarations.size());
            declarations.push_back(&*structure.destructor);
        }
    }
    Types types(module, ids, declarations);
    for (const auto& [name, sig] : analysis.extern_functions) {
        Module::ExternDecl decl;
        decl.name = name;
        for (const auto& p : sig.params) {
            decl.params.push_back(types.lower(p, Position{}));
            decl.param_borrowed.push_back(p.is_borrowed_value());
            decl.param_exclusive.push_back(p.is_exclusive_borrow());
        }
        decl.result = types.lower(sig.result, Position{});
        module.externs.push_back(std::move(decl));
    }
    module.live_io = analysis.live_io;
    module.effectful_functions = analysis.effectful_functions;
    if (debug && module.live_io && !allow_precise_io)
        throw Diagnostic{analysis.main ? analysis.main->pos : Position{}, "E_RUNTIME",
                         "binary I/O is unavailable in debugging (salus debug runs pure Salus under MIR replay; "
                         "use runMode: \"native\" with noDebug: true, `salus run --engine native`, or `salus build` "
                         "for live I/O and C FFI)"};
    bool timed = false;
    for (const auto& [expr, info] : analysis.exprs) {
        if (info.parameter_default) continue;
        if (expr->kind == Expr::Kind::Timeout) timed = true;
        if (info.builtin == detail::Builtin::ClockNow) module.tasks = true; // 동기 진입점에서도 유효하다.
    }
    module.entry = analysis.main ? ids.at(analysis.main) : none;
    module.result_main = analysis.main && detail::is_main_result(analysis.signatures.at(analysis.main).result);
    // 명목 타입을 낮추면 필드를 통해 도달하는 것을 포함해 그 소멸자가 대기열에 들어간다.
    // 사용되지 않는 struct 선언에는 생성 코드가 필요 없다.
    for (Index n = 0; n < declarations.size(); ++n) {
        const auto& f = *declarations[n];
        if (f.is_async) module.tasks = true;
        const auto& sig = analysis.signatures.at(&f);
        if (!f.local && analysis.inferred_results.contains(&f))
            module.inferred_results.emplace(std::pair{f.pos.file, f.name}, detail::type_identity(sig.result));
        if (!f.local)
            for (const auto& loan : sig.returned_text)
                module.returned_text[{f.pos.file, f.name}].insert(loan.index);
        Function fn{f.name, f.pos, types.lower(sig.result, f.result.pos), f.params.size(), {}, {}, {}, none, {}, {}};
        const std::optional<char> mod_cls =
            f.pos.file < program.modules.size() ? program.modules[f.pos.file].safety_class : program.safety_class;
        fn.is_test_only = f.is_test || f.is_test_only;
        fn.class_c_no_alloc = (stricter_safety_class(mod_cls, safety_class) == 'C' && !f.is_init && !f.is_test &&
                               !f.is_test_only);
        fn.block_local = f.local;
        fn.method_specialization = f.type_parameter.has_value();
        fn.result_borrowed = uses_borrowed_struct_mir(sig.result);
        fn.is_async = f.is_async;
        fn.phi_map_body = std::ranges::any_of(analysis.closures, [&](const auto& c) {
            return c->is_phi_map && &c->body == &f;
        });
        collect_param_ranges(sig, fn);
        for (Index i = 0; i < f.params.size(); ++i) {
            const Type type = types.lower(sig.params[i], f.params[i].type.pos);
            fn.slots.push_back(type);
            if (types.owns(type) && !f.name.starts_with('~') && !sig.params[i].is_borrowed_value() &&
                !f.params[i].type.is_live_handle_borrow())
                fn.owners.push_back(i);
        }
        Lowerer(analysis, ids, types, fn, timed && f.is_async, debug).body(f);
        if (!module.tasks)
            module.tasks = std::ranges::any_of(fn.code, [](const Instruction& inst) { return inst.op == Op::ClockNow; });
        module.functions.push_back(std::move(fn));
    }
    inherit_local_requirements(module);
    verify_or_throw(module, false);
    return module;
}

static const salus::Expr* first_function_expr(const salus::Function& fn) {
    if (!fn.contracts.empty()) return &fn.contracts.front().predicate;
    for (const auto& st : fn.body) {
        if (!st.values.empty()) return &st.values.front();
        if (st.function) {
            if (const auto* found = first_function_expr(*st.function)) return found;
        }
    }
    return nullptr;
}

static bool has_analyzed_body(const salus::Function& fn, const detail::Analysis& analysis) {
    const salus::Expr* expr = first_function_expr(fn);
    return !expr || analysis.exprs.contains(expr);
}

Module lower_repl_cell(const salus::Function& cell, const detail::Analysis& analysis) {
    Module module;
    FunctionIds ids{{&cell, 0}};
    std::vector<const salus::Function*> declarations{&cell};
    for (const auto& [name, fn] : analysis.functions) {
        if (fn->type_parameter) continue;
        ids.emplace(fn, declarations.size());
        declarations.push_back(fn);
    }
    for (const auto& instance : analysis.method_instances) {
        ids.emplace(&instance->body, declarations.size());
        declarations.push_back(&instance->body);
    }
    for (const auto* fn : analysis.local_functions) {
        if (ids.try_emplace(fn, declarations.size()).second) declarations.push_back(fn);
    }
    for (const auto& closure : analysis.closures) {
        if (ids.try_emplace(&closure->body, declarations.size()).second) declarations.push_back(&closure->body);
    }
    Types types(module, ids, declarations);
    for (Index index = 0; index < declarations.size(); ++index) {
        const auto* decl = declarations[index]; // 명목 타입을 낮추는 과정에서 소멸자가 추가될 수 있다.
        const auto& signature = analysis.signatures.at(decl);
        Function fn{decl->name, decl->pos, types.lower(signature.result, decl->result.pos),
                    signature.params.size(), {}, {}, {}, none, {}, {}};
        fn.block_local = decl->local;
        fn.method_specialization = decl->type_parameter.has_value();
        fn.result_borrowed = uses_borrowed_struct_mir(signature.result);
        fn.is_async = decl->is_async;
        for (Index i = 0; i < fn.parameters; ++i) {
            const Type type = types.lower(signature.params[i], decl->params[i].type.pos);
            fn.slots.push_back(type);
            if (decl != &cell && types.owns(type) && !decl->name.starts_with('~') &&
                !signature.params[i].is_borrowed_value() && !decl->params[i].type.is_live_handle_borrow())
                fn.owners.push_back(i);
        }
        // 가져온 함수 본문은 현재 실행 중인 판에 남는다. 셀은 해당 함수의 서명만 사용한다.
        // 셀에서 새로 특수화된 소멸자·지역 함수는 셀 본문과 함께 낮춘다.
        if (decl == &cell) {
            for (Index i = 0; i < fn.parameters; ++i) module.repl_binding_outputs.push_back(i);
            Lowerer(analysis, ids, types, fn, false, false, &cell.body.front(), &module.repl_binding_outputs).body(cell);
        } else if (decl->local && has_analyzed_body(*decl, analysis)) {
            Lowerer(analysis, ids, types, fn, false, false).body(*decl);
        }
        if (!module.tasks)
            module.tasks = std::ranges::any_of(fn.code, [](const Instruction& inst) { return inst.op == Op::ClockNow; });
        module.functions.push_back(std::move(fn));
    }
    inherit_local_requirements(module);
    for (const Expr* expr : detail::cell_expressions(cell.body.front(), analysis))
        if (expr->kind == Expr::Kind::Timeout || analysis.exprs.at(expr).builtin == detail::Builtin::ClockNow) module.tasks = true;
    verify_or_throw(module, true);
    return module;
}

Module lower_mir_repl_cell(const salus::Program& program, const Statement& cell,
                           const std::vector<Parameter>& params,
                           const detail::Signature& signature, Position pos,
                           const detail::Analysis& analysis) {
    Module module;
    module.entry = 0;
    module.live_io = analysis.live_io;
    FunctionIds ids{};
    std::vector<const salus::Function*> declarations{nullptr}; // index 0 is <repl>
    for (const auto& f : program.functions) {
        if (f.type_parameter || !analysis.signatures.contains(&f)) continue;
        if (ids.try_emplace(&f, declarations.size()).second) declarations.push_back(&f);
    }
    for (const auto& [name, fn] : analysis.functions) {
        if (fn->type_parameter || !analysis.signatures.contains(fn)) continue;
        if (ids.try_emplace(fn, declarations.size()).second) declarations.push_back(fn);
    }
    for (const auto& instance : analysis.method_instances) {
        if (ids.try_emplace(&instance->body, declarations.size()).second) declarations.push_back(&instance->body);
    }
    for (const auto* fn : analysis.local_functions) {
        if (!analysis.signatures.contains(fn)) continue;
        if (ids.try_emplace(fn, declarations.size()).second) declarations.push_back(fn);
    }
    for (const auto& closure : analysis.closures) {
        if (ids.try_emplace(&closure->body, declarations.size()).second) declarations.push_back(&closure->body);
    }
    Types types(module, ids, declarations);
    for (const auto& [name, sig] : analysis.extern_functions) {
        Module::ExternDecl decl;
        decl.name = name;
        for (const auto& p : sig.params) {
            decl.params.push_back(types.lower(p, Position{}));
            decl.param_borrowed.push_back(p.is_borrowed_value());
            decl.param_exclusive.push_back(p.is_exclusive_borrow());
        }
        decl.result = types.lower(sig.result, Position{});
        module.externs.push_back(std::move(decl));
    }
    for (Index index = 0; index < declarations.size(); ++index) {
        if (index == 0) {
            Function fn{"<repl>", pos, types.lower(signature.result, pos),
                        params.size(), {}, {}, {}, none, {}, {}};
            fn.result_borrowed = uses_borrowed_struct_mir(signature.result);
            fn.is_async = true;
            for (Index i = 0; i < fn.parameters; ++i) {
                const Type type = types.lower(signature.params[i], pos);
                fn.slots.push_back(type);
                if (types.owns(type) && !signature.params[i].is_borrowed_value() &&
                    !params[i].type.is_live_handle_borrow()) {
                    fn.owners.push_back(i);
                }
                module.repl_binding_outputs.push_back(i);
            }
            Lowerer(analysis, ids, types, fn, true, false, &cell, &module.repl_binding_outputs, true)
                .body_repl_cell(cell, params, signature, pos);
            if (!module.tasks) {
                module.tasks = std::ranges::any_of(fn.code, [](const Instruction& inst) {
                    return inst.op == Op::ClockNow || inst.op == Op::SleepUntil ||
                           inst.op == Op::ScopeOpen || inst.op == Op::TimedOpen ||
                           inst.op == Op::ChannelNew || inst.op == Op::AtomicNew ||
                           inst.op == Op::Supervise;
                });
            }
            module.functions.push_back(std::move(fn));
            continue;
        }
        const auto* decl = declarations[index];
        const auto& fn_sig = analysis.signatures.at(decl);
        Function fn{decl->name, decl->pos, types.lower(fn_sig.result, decl->result.pos),
                    fn_sig.params.size(), {}, {}, {}, none, {}, {}};
        fn.block_local = decl->local;
        fn.method_specialization = decl->type_parameter.has_value();
        fn.result_borrowed = uses_borrowed_struct_mir(fn_sig.result);
        fn.is_async = decl->is_async;
        for (Index i = 0; i < fn.parameters; ++i) {
            const Type type = types.lower(fn_sig.params[i], decl->params[i].type.pos);
            fn.slots.push_back(type);
            if (types.owns(type) && !decl->name.starts_with('~') &&
                !fn_sig.params[i].is_borrowed_value() && !decl->params[i].type.is_live_handle_borrow()) {
                fn.owners.push_back(i);
            }
        }
        if (has_analyzed_body(*decl, analysis)) {
            Lowerer(analysis, ids, types, fn, true, false).body(*decl);
        }
        if (!module.tasks) {
            module.tasks = std::ranges::any_of(fn.code, [](const Instruction& inst) {
                return inst.op == Op::ClockNow || inst.op == Op::SleepUntil ||
                       inst.op == Op::ScopeOpen || inst.op == Op::TimedOpen ||
                       inst.op == Op::ChannelNew || inst.op == Op::AtomicNew ||
                       inst.op == Op::Supervise;
            });
        }
        module.functions.push_back(std::move(fn));
    }
    inherit_local_requirements(module);
    for (const Expr* expr : detail::cell_expressions(cell, analysis)) {
        if (expr->kind == Expr::Kind::Timeout || analysis.exprs.at(expr).builtin == detail::Builtin::ClockNow) {
            module.tasks = true;
        }
    }
    verify_or_throw(module, true);
    return module;
}

} // namespace salus::mir
