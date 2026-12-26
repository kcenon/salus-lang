#include "engine_checker.hpp"

namespace salus::engine_detail {

namespace {

template<class Map, class Arena>
const Map* clone_bindings_chain(const Map* node, Arena& arena) {
    if (!node) return nullptr;
    const Map* parent = clone_bindings_chain(node->parent, arena);
    auto copy = std::make_unique<Map>();
    copy->parent = parent;
    copy->locals = node->locals;
    const Map* ptr = copy.get();
    arena.push_back(std::move(copy));
    return ptr;
}

struct PrelimLocalDeclGuard {
    const Bindings<const StructInfo*>*& active_types;
    const Bindings<const Function*>*& active_functions;
    const Bindings<const StructInfo*>* saved_types;
    const Bindings<const Function*>* saved_functions;

    PrelimLocalDeclGuard(const Bindings<const StructInfo*>*& at,
                         const Bindings<const Function*>*& af,
                         const Bindings<const StructInfo*>* nt,
                         const Bindings<const Function*>* nf)
        : active_types(at), active_functions(af), saved_types(at), saved_functions(af) {
        if (nt) active_types = nt;
        if (nf) active_functions = nf;
    }

    ~PrelimLocalDeclGuard() {
        active_types = saved_types;
        active_functions = saved_functions;
    }
};

} // namespace

Checker::PrelimEnv Checker::snapshot_prelim_env(const Scope& scope) {
    PrelimEnv env;
    env.scope = clone_bindings_chain(&scope, prelim_scope_arena_);
    env.local_types = clone_bindings_chain(local_types_, prelim_type_arena_);
    env.local_functions = clone_bindings_chain(local_functions_, prelim_fn_arena_);
    return env;
}

Type Checker::prelim_check_literal_tree(const Expr& e, const Scope& scope) {
    using K = Expr::Kind;
    const auto record_prelim = [&](const Expr& node, Type t) -> Type {
        ExprInfo info;
        info.type = t;
        info.prelim_deferred = true;
        return record(node, std::move(info));
    };
    if (!may_be_retypable_literal_tree(e) && !may_diverge_expr(e)) {
        prelim_envs_[&e] = snapshot_prelim_env(scope);
        return record_prelim(e, number_type(Unit{}, false));
    }
    switch (e.kind) {
    case K::Number:
        return number_type(Unit{}, false);
    case K::Return:
    case K::Break:
    case K::Continue:
    case K::While:
    case K::WhileLet:
        return check_expr(e, scope, false, nullptr);
    case K::Unary:
        if (may_be_retypable_literal_tree(e)) {
            return prelim_check_literal_tree(e.args.front(), scope).kind == Kind::Never
                ? simple_type(Kind::Never)
                : number_type(Unit{}, false);
        }
        break;
    case K::Binary: {
        if (may_be_retypable_literal_tree(e) && !is_short_circuit(e.text) && !is_comparison(e.text)) {
            const Type lhs = prelim_check_literal_tree(e.args[0], scope);
            const Type rhs = prelim_check_literal_tree(e.args[1], scope);
            return (lhs.kind == Kind::Never || rhs.kind == Kind::Never)
                ? simple_type(Kind::Never)
                : number_type(Unit{}, false);
        }
        break;
    }
    case K::Block: {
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
        bool prefix_exits = false;
        if (e.is_unsafe) ++unsafe_depth_;
        Type type;
        try {
            type = check_statements(e.body, local, false, false, nullptr, nullptr, true, &prefix_exits, &e);
        } catch (...) {
            if (e.is_unsafe) --unsafe_depth_;
            throw;
        }
        if (e.is_unsafe) --unsafe_depth_;
        const std::size_t block_level = scope_level(local);
        if (!prefix_exits && !type.text_loans.empty()) {
            const Position tail = e.body.empty() ? e.pos : single_value(e.body.back()).pos;
            reject_local_text_escape(type, block_level, tail);
        }
        const bool has_tail = !e.body.empty() && e.body.back().kind == Statement::Kind::Tail;
        ExprInfo info;
        info.type = prefix_exits
            ? simple_type(Kind::Never)
            : (has_tail ? std::move(type) : void_type());
        info.prelim_deferred = true;
        info.prelim_statements_exit = prefix_exits;
        info.prelim_scope_level = block_level;
        return record(e, std::move(info));
    }
    case K::If:
        if (e.args.size() == 2) {
            prelim_envs_[&e] = snapshot_prelim_env(scope);
            const Type condition = check_expr(e.args[0], scope);
            require_assignable(simple_type(Kind::Bool), condition, e.args[0].pos, "`if` condition");
            (void)prelim_check_literal_tree(e.args[1], scope);
            return record_prelim(e, condition.kind == Kind::Never ? simple_type(Kind::Never) : void_type());
        }
        if (e.args.size() == 3) {
            prelim_envs_[&e] = snapshot_prelim_env(scope);
            const Type condition = check_expr(e.args[0], scope);
            require_assignable(simple_type(Kind::Bool), condition, e.args[0].pos, "`if` condition");
            const Type t1 = prelim_check_literal_tree(e.args[1], scope);
            const Type t2 = prelim_check_literal_tree(e.args[2], scope);
            Type res = (condition.kind == Kind::Never ||
                        (t1.kind == Kind::Never && t2.kind == Kind::Never))
                ? simple_type(Kind::Never)
                : number_type(Unit{}, false);
            if (res.kind != Kind::Never) {
                if (t1.kind != Kind::Never) merge_text_loans(res.text_loans, t1.text_loans);
                if (t2.kind != Kind::Never) merge_text_loans(res.text_loans, t2.text_loans);
            }
            return record_prelim(e, std::move(res));
        }
        break;
    case K::Match:
    case K::IfLet:
        return check_match(e, scope, false, nullptr, true);
    case K::Loop: {
        LoopBreaks inner;
        inner.takes_value = true;
        inner.defer_only = true;
        inner.level = scope_level(scope) + 1;
        const LoopTarget target(loop_break_, &inner);
        const Expr& block = e.args.front();
        require_assignable(void_type(), check_expr(block, scope), block.pos, "loop body");
        ExprInfo info;
        if (!inner.any || (inner.valued && !inner.value)) {
            info.type = simple_type(Kind::Never);
        } else {
            info.type = number_type(Unit{}, false);
            if (inner.value) merge_text_loans(info.type.text_loans, inner.value->text_loans);
        }
        info.prelim_deferred = true;
        info.prelim_scope_level = inner.level;
        return record(e, std::move(info));
    }
    default:
        break;
    }

    // Compound expression with a may_diverge_expr child: probe only the diverging child paths so
    // non-diverging contextual siblings (None ?? 2, None, Some(2), [2]) never resolve with expect=nullptr.
    prelim_envs_[&e] = snapshot_prelim_env(scope);
    bool diverges = false;
    const auto probe_child = [&](const Expr& child) {
        if (may_diverge_expr(child)) {
            if (prelim_check_literal_tree(child, scope).kind == Kind::Never) diverges = true;
        }
    };
    switch (e.kind) {
    case K::Call:
        if (e.text == "assert" && e.args.size() == 1 &&
            e.args.front().kind == K::Boolean && e.args.front().text == "false") {
            diverges = true;
        } else {
            for (const Expr& arg : e.args) probe_child(arg);
        }
        break;
    case K::For:
    case K::Timeout:
    case K::Coalesce:
    case K::OptionalChain:
        if (!e.args.empty()) probe_child(e.args.front());
        break;
    case K::Assign:
        if (e.args.size() >= 2) probe_child(e.args[1]);
        break;
    case K::Binary:
        if (!e.args.empty()) probe_child(e.args[0]);
        if (!is_short_circuit(e.text) && e.args.size() >= 2) probe_child(e.args[1]);
        break;
    default:
        for (const Expr& arg : e.args) probe_child(arg);
        break;
    }
    return record_prelim(e, diverges ? simple_type(Kind::Never) : number_type(Unit{}, false));
}

bool Checker::is_checked_diverging(const Expr& e) const {
    if (is_diverging_expr(e)) return true;
    const auto it = analysis_.exprs.find(&e);
    return it != analysis_.exprs.end() && it->second.type.kind == Kind::Never;
}

bool Checker::is_retypable_integer_literal_tree(const Expr& e) const {
    if (e.kind == Expr::Kind::Unary) {
        return (e.text == "-" || e.text == "+" || e.text == "~") && !e.args.empty() &&
               is_retypable_integer_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary && !is_comparison(e.text) && !is_short_circuit(e.text)) {
        return e.args.size() == 2 && is_retypable_integer_literal_tree(e.args[0]) &&
               is_retypable_integer_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.body.empty() && e.body.back().kind == Statement::Kind::Tail) {
        return !e.body.back().values.empty() &&
               is_retypable_integer_literal_tree(e.body.back().values.front());
    }
    if (e.kind == Expr::Kind::Loop) {
        return loop_breaks_match(
            e, [&](const Expr& v) { return is_retypable_integer_literal_tree(v); },
            [&](const Expr& v) { return is_checked_diverging(v); });
    }
    if (e.kind == Expr::Kind::If && e.args.size() == 3) {
        const bool a = is_retypable_integer_literal_tree(e.args[1]);
        const bool b = is_retypable_integer_literal_tree(e.args[2]);
        return (a && b) || (a && is_checked_diverging(e.args[2])) ||
               (is_checked_diverging(e.args[1]) && b);
    }
    if (e.kind == Expr::Kind::Match || e.kind == Expr::Kind::IfLet) {
        if (e.implicit_else || e.arms.empty()) return false;
        bool any_lit = false;
        for (const MatchArm& arm : e.arms) {
            if (arm.value >= e.args.size()) return false;
            const Expr& val = e.args[arm.value];
            if (is_retypable_integer_literal_tree(val)) any_lit = true;
            else if (!is_checked_diverging(val)) return false;
        }
        return any_lit;
    }
    return is_bare_integer(e);
}

bool Checker::is_retypable_float_literal_tree(const Expr& e) const {
    if (e.kind == Expr::Kind::Unary) {
        return (e.text == "-" || e.text == "+") && !e.args.empty() &&
               is_retypable_float_literal_tree(e.args.front());
    }
    if (e.kind == Expr::Kind::Binary &&
        (e.text == "+" || e.text == "-" || e.text == "*" || e.text == "/")) {
        return e.args.size() == 2 && is_retypable_float_literal_tree(e.args[0]) &&
               is_retypable_float_literal_tree(e.args[1]);
    }
    if (e.kind == Expr::Kind::Block && !e.body.empty() && e.body.back().kind == Statement::Kind::Tail) {
        return !e.body.back().values.empty() &&
               is_retypable_float_literal_tree(e.body.back().values.front());
    }
    if (e.kind == Expr::Kind::Loop) {
        return loop_breaks_match(
            e, [&](const Expr& v) { return is_retypable_float_literal_tree(v); },
            [&](const Expr& v) { return is_checked_diverging(v); });
    }
    if (e.kind == Expr::Kind::If && e.args.size() == 3) {
        const bool a = is_retypable_float_literal_tree(e.args[1]);
        const bool b = is_retypable_float_literal_tree(e.args[2]);
        return (a && b) || (a && is_checked_diverging(e.args[2])) ||
               (is_checked_diverging(e.args[1]) && b);
    }
    if (e.kind == Expr::Kind::Match || e.kind == Expr::Kind::IfLet) {
        if (e.implicit_else || e.arms.empty()) return false;
        bool any_lit = false;
        for (const MatchArm& arm : e.arms) {
            if (arm.value >= e.args.size()) return false;
            const Expr& val = e.args[arm.value];
            if (is_retypable_float_literal_tree(val)) any_lit = true;
            else if (!is_checked_diverging(val)) return false;
        }
        return any_lit;
    }
    return e.kind == Expr::Kind::Number;
}

Type Checker::retype_literal_expr(const Expr& e, bool want_i32, const Type* expect) {
    const bool prev = std::exchange(retyping_literal_tree_, true);
    try {
        Type type = check_expr(e, Scope{}, want_i32, expect);
        retyping_literal_tree_ = prev;
        return type;
    } catch (...) {
        retyping_literal_tree_ = prev;
        throw;
    }
}

Type Checker::check_expr(const Expr& e, const Scope& scope, bool want_i32,
                    const Type* expect) {
    using K = Expr::Kind;
    if (expect && e.kind != K::Coalesce && e.kind != K::OptionalChain && e.kind != K::If && e.kind != K::Match &&
        e.kind != K::IfLet && e.kind != K::Block && e.kind != K::Loop &&
        !(e.kind == K::Unary && expect->kind == Kind::Slice))
        expect = literal_context(*expect);
    // 노드는 항상 같은 어휘적 바인딩을 가진다. 정수 문맥에서 분기를 다시 방문할 때는
    // 문맥이 바뀐 결과만 타입을 다시 매기면 된다.
    // 특히 조건과 지역 let 초기화식은 확정된 상태로 유지된다.
    const auto known = analysis_.exprs.find(&e);
    if (known != analysis_.exprs.end()) {
        if (retyping_literal_tree_ && !known->second.prelim_deferred &&
            !is_retypable_integer_literal_tree(e) && !is_retypable_float_literal_tree(e) &&
            !integer_quantity_literal(e)) {
            return known->second.type;
        }
        if (!retyping_literal_tree_ && !known->second.prelim_deferred) {
            const bool same_context = known->second.i32_context == want_i32 &&
                                      expect == nullptr && !known->second.had_literal_context;
            const bool retypable_loop = e.kind == Expr::Kind::Loop &&
                                        (is_retypable_integer_literal_tree(e) ||
                                         is_retypable_float_literal_tree(e));
            // 루프와 즉시 호출한 클로저의 결과는 주변 값 문맥과 무관하다.
            if (same_context || e.closure_invocation || e.kind == Expr::Kind::AsyncMove ||
                e.kind == Expr::Kind::While || e.kind == Expr::Kind::WhileLet ||
                e.kind == Expr::Kind::For || (e.kind == Expr::Kind::Loop && !retypable_loop))
                return known->second.type;
        }
    }
    const Scope* effective_scope = &scope;
    const LocalTypes* env_types = nullptr;
    const LocalFunctions* env_functions = nullptr;
    if (scope.locals.empty() && !scope.parent) {
        if (const auto env_it = prelim_envs_.find(&e); env_it != prelim_envs_.end()) {
            if (env_it->second.scope) effective_scope = env_it->second.scope;
            env_types = env_it->second.local_types;
            env_functions = env_it->second.local_functions;
        }
    }
    const PrelimLocalDeclGuard decl_guard(local_types_, local_functions_, env_types, env_functions);
    const Type result = resolve_expr(e, *effective_scope, want_i32, expect);
    ExprInfo& info = analysis_.exprs.at(&e);
    if (current_function_ && current_function_->is_constexpr) {
        if (result.kind != Kind::Never && result.kind != Kind::Void && !constexpr_scalar(result))
            fail(e.pos, "E_TYPE", "constexpr fn requires a scalar value");
        if (info.constant && !info.constant->initializer)
            fail(e.pos, "E_TYPE", "an opaque documentation constant has no compile-time value");
    }
    info.i32_context = want_i32;
    info.had_literal_context = expect != nullptr;
    return result;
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

Type Checker::resolve_expr(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
    if (expect && is_i32_quantity(*expect)) {
        if (const auto* literal = integer_quantity_literal(e)) {
            Type type = *expect;
            if (is_blank(literal->unit)) fail_empty_unit(literal->pos);
            type.unit = parse_unit(literal->unit, literal->pos);
            return record_i32_literal(e, literal->text, e.kind == Expr::Kind::Unary && e.text == "-", std::move(type));
        }
    }
    if (expect && (expect->kind == Kind::Int8 || expect->kind == Kind::Int16)) {
        if (auto literal = check_narrow_signed_literal(e, *expect)) return *literal;
    }
    if (expect && expect->kind == Kind::Int64) {
        if (auto literal = check_i64_literal(e, *expect)) return *literal;
    }
    if (expect && is_unsigned_integer(expect->kind)) {
        if (auto literal = check_unsigned_literal(e, *expect)) return *literal;
    }
    switch (e.kind) {
    case Expr::Kind::Number:
        return check_number(e, want_i32, expect && expect->kind == Kind::Float32);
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
        return check_if(e, scope, want_i32, expect);
    case Expr::Kind::While: case Expr::Kind::WhileLet:
        return check_while(e, scope);
    case Expr::Kind::For:
        return check_for(e, scope);
    case Expr::Kind::Loop:
        return check_loop(e, scope, want_i32, expect);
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
        return check_match(e, scope, want_i32, expect);
    case Expr::Kind::Block: {
        if (e.omitted_block && !doc_omissions_)
            fail(*e.omitted_block, "E_SYNTAX", "an omitted block is only allowed during documentation checks");
        if (retyping_literal_tree_) {
            if (const auto prev = analysis_.exprs.find(&e);
                prev != analysis_.exprs.end() &&
                (prev->second.prelim_deferred ||
                 is_retypable_integer_literal_tree(e) || is_retypable_float_literal_tree(e))) {
                const bool was_deferred = prev->second.prelim_deferred;
                const bool prefix_exits = prev->second.prelim_statements_exit;
                const std::size_t block_level = prev->second.prelim_scope_level;
                const auto env_it = prelim_envs_.find(&e);
                const Scope& block_scope = (env_it != prelim_envs_.end() && env_it->second.scope)
                    ? *env_it->second.scope
                    : scope;
                const PrelimLocalDeclGuard block_decl_guard(
                    local_types_, local_functions_,
                    env_it != prelim_envs_.end() ? env_it->second.local_types : nullptr,
                    env_it != prelim_envs_.end() ? env_it->second.local_functions : nullptr);
                if (!e.body.empty() && e.body.back().kind == Statement::Kind::Tail) {
                    if (e.is_unsafe) ++unsafe_depth_;
                    Type type;
                    try {
                        type = check_expr(single_value(e.body.back()), block_scope, want_i32, expect);
                    } catch (...) {
                        if (e.is_unsafe) --unsafe_depth_;
                        throw;
                    }
                    if (e.is_unsafe) --unsafe_depth_;
                    if (was_deferred) {
                        for (const Statement& st : e.body) check_binding_use(st, block_scope);
                    }
                    if (!prefix_exits && !type.text_loans.empty() && block_level > 0) {
                        reject_local_text_escape(type, block_level, single_value(e.body.back()).pos);
                    }
                    ExprInfo info;
                    info.type = prefix_exits ? simple_type(Kind::Never) : std::move(type);
                    if (!prefix_exits) info.param_borrow = analysis_.exprs.at(&single_value(e.body.back())).param_borrow;
                    info.prelim_statements_exit = prefix_exits;
                    info.prelim_scope_level = block_level;
                    return record(e, std::move(info));
                }
                if (was_deferred || prefix_exits) {
                    ExprInfo info;
                    info.type = prefix_exits ? simple_type(Kind::Never) : void_type();
                    info.prelim_statements_exit = prefix_exits;
                    info.prelim_scope_level = block_level;
                    return record(e, std::move(info));
                }
            }
        }
        if (e.is_unsafe && in_phi_map_)
            fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot contain an unsafe block [CL-72]");
        if (e.is_unsafe && in_contract_)
            fail(e.pos, "E_TYPE", "a contract predicate cannot contain an unsafe block");
        if (e.is_unsafe && e.safety_rationale.find_first_not_of(" \t\r\n") == std::string::npos)
            fail(e.pos, "E_TYPE", "unsafe block requires a non-empty #[safety(\"...\")] rationale");
        if (e.is_unsafe && current_function_) unsafe_block_effects_.insert(current_function_);
        Scope local{&scope, {}};
        bool prefix_exits = false;
        if (e.is_unsafe) ++unsafe_depth_;
        Type type;
        try {
            type = check_statements(e.body, local, want_i32, false, expect, nullptr, false, &prefix_exits);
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
        info.prelim_statements_exit = prefix_exits;
        info.prelim_scope_level = scope_level(local);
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
        reject_omitted_closure(e);
        if (e.closure_async) check_async_captures(e, scope);
        fail(e.pos, "E_TYPE", "call a closure directly or bind it to a local let before calling it");
    case Expr::Kind::MoveClosure:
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
        return check_call(e, scope, want_i32, expect);
    case Expr::Kind::Propagate:
        return check_propagation(e, scope);
    case Expr::Kind::OptionalChain:
        return check_optional_chain(e, scope, want_i32, expect, false);
    case Expr::Kind::ChainValue:
        return record(e, *scope.find(e.text));
    case Expr::Kind::Coalesce:
        return check_coalesce(e, scope, want_i32, expect);
    case Expr::Kind::Method:
        return check_method(e, scope, expect);
    case Expr::Kind::Unary:
        return check_unary(e, scope, want_i32, expect);
    case Expr::Kind::Binary:
        return check_binary(e, scope, want_i32, e.text, expect);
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

Type Checker::check_optional_chain(const Expr& e, const Scope& scope, bool want_i32, const Type* expect, bool outer_option) {
    const Expr& receiver = e.args.front();
    const Type input = check_expr(receiver, scope);
    if (input.kind == Kind::Never) return record(e, input);
    const bool optional = is_option(input);
    ExprInfo info;
    if (!optional) {
        if (!is_checked_result(input))
            fail(e.pos, "E_TYPE", "`?.` expects an Option or Result receiver, got " + type_text(input));
        start_future_result(result_error_type(*input.structure), e.pos);
        const Type& returned = propagation_target(e);
        require_signature_type(result_error_type(*returned.structure), result_error_type(*input.structure), e.pos,
                               "`?.` error type");
        info.propagation_result = returned.structure;
    }
    const Type& payload = optional ? option_payload(*input.structure) : result_success_type(*input.structure);
    const Expr& continuation = e.args.back();
    Scope active{&scope, {}};
    active.locals.emplace(std::string(), BindingType(payload, false, e.pos));
    const bool nested = continuation.kind == Expr::Kind::OptionalChain;
    const bool lifted = outer_option || optional;
    const Type* expected_payload = expect && lifted && is_option(*expect) ? &option_payload(*expect->structure) : expect;
    Type value = nested ? check_optional_chain(continuation, active, want_i32, expect, lifted) :
        check_expr(continuation, active, want_i32, expected_payload);
    const bool inner_lifted = nested && analysis_.exprs.at(&continuation).chain_lifted;
    info.chain_lifted = optional || inner_lifted;
    info.chain_wraps = optional && !inner_lifted;
    if (info.chain_wraps) {
        if (value.kind == Kind::Never && expect && is_option(*expect)) value = option_payload(*expect->structure);
        require_storable_text(value, continuation.pos);
        if (!storable_option_payload(value))
            fail(continuation.pos, "E_TYPE", "an Option chain must produce a storable value");
        info.type = struct_type(option_type(value, e.pos));
    } else {
        info.type = std::move(value);
    }
    return record(e, std::move(info));
}

Type Checker::check_coalesce(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
    const Expr& left = e.args.front();
    const Expr& right = e.args.back();
    const Type* context = expect;
    std::optional<Type> fallback;
    if ((!context || !storable_option_payload(*context)) && is_builtin_none(left, scope)) {
        fallback = check_expr(right, scope, want_i32, expect);
        require_storable_text(*fallback, right.pos);
        if (!storable_option_payload(*fallback))
            fail(left.pos, "E_TYPE", "cannot infer an Option payload for `None ?? …`; give the expression a value type");
        context = &*fallback;
    }
    std::optional<Type> expected_option;
    if (context && storable_option_payload(*context))
        expected_option = struct_type(option_type(*context, left.pos));
    const Type optional = check_expr(left, scope, want_i32, expected_option ? &*expected_option : nullptr);
    if (optional.kind == Kind::Never) {
        if (!fallback) check_expr(right, scope, want_i32, expect);
        return record(e, optional);
    }
    if (!is_option(optional))
        fail(left.pos, "E_TYPE", "the left operand of `??` must be an Option, got " + type_text(optional));
    const Type& payload = option_payload(*optional.structure);
    if (!fallback) fallback = check_expected(right, scope, payload);
    require_signature_type(payload, *fallback, right.pos, "the fallback of `??`");
    return record(e, join_types(payload, *fallback));
}

Type Checker::check_if(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
    const Type condition = (retyping_literal_tree_ && analysis_.exprs.contains(&e.args[0]))
        ? analysis_.exprs.at(&e.args[0]).type
        : check_expr(e.args[0], scope);
    if (!(retyping_literal_tree_ && analysis_.exprs.contains(&e.args[0])))
        require_assignable(simple_type(Kind::Bool), condition, e.args[0].pos, "`if` condition");
    const Expr& then_arm = e.args[1];
    Type result = void_type();
    if (e.args.size() == 2) {
        require_assignable(result, check_expr(then_arm, scope, want_i32, expect), then_arm.pos, "`if` without `else`");
    } else {
        const Expr& else_arm = e.args[2];
        const auto check_arm = [&](const Expr& arm, bool integer, const Type* context) {
            Type type = check_expr(arm, scope, integer, context);
            if (expect) infer_result_from(*expect, type, arm.pos);
            return type;
        };
        const bool soft_expect = !expect || expect == cast_expect_;
        const auto shadows = expect && unresolved_result(*expect) ?
            result_shadowing(scope, e.pos) : ResultShadowing{};
        bool then_prelim_ran = false;
        if (soft_expect && !retyping_literal_tree_ &&
            !is_integer_literal_tree(then_arm) && !is_float_literal_tree(then_arm) &&
            may_be_retypable_literal_tree(then_arm) && !analysis_.exprs.contains(&then_arm)) {
            prelim_check_literal_tree(then_arm, scope);
            then_prelim_ran = true;
        }
        const bool then_is_int_lit = is_retypable_integer_literal_tree(then_arm);
        const bool then_is_flt_lit = is_retypable_float_literal_tree(then_arm);
        const bool literal_else_first = soft_expect &&
            then_is_int_lit && !is_retypable_integer_literal_tree(else_arm);
        const bool float_else_first = !literal_else_first && soft_expect &&
            then_is_flt_lit && !is_retypable_float_literal_tree(else_arm);
        const bool else_first = (expect && unresolved_result(*expect) &&
            needs_result_context(then_arm, shadows) && !needs_result_context(else_arm, shadows)) ||
            literal_else_first || float_else_first;
        Type second;
        if (else_first) second = check_arm(else_arm, want_i32, expect);
        const auto finalize_then = [&](bool integer, const Type* context) {
            Type type = then_prelim_ran
                ? retype_literal_expr(then_arm, integer, context)
                : check_expr(then_arm, scope, integer, context);
            if (expect) infer_result_from(*expect, type, then_arm.pos);
            return type;
        };
        Type first;
        if (literal_else_first &&
            (second.kind == Kind::Int8 || second.kind == Kind::Int16 || second.kind == Kind::Int64 ||
             (second.kind == Kind::Float32 && !second.quantity) ||
             is_unsigned_integer(second.kind) || is_i32_quantity(second))) {
            first = finalize_then(second.kind == Kind::Int32, &second);
        } else if (literal_else_first && second.kind == Kind::Int32 && !second.quantity) {
            first = finalize_then(true, nullptr);
        } else if (float_else_first &&
                   (second.kind == Kind::Float32 || is_i32_quantity(second) || is_i64_quantity(second))) {
            first = finalize_then(second.kind == Kind::Int32, &second);
        } else {
            first = finalize_then(want_i32, expect);
        }
        // 바깥 문맥이 없으면 배열·비리터럴 타입인 첫 분기가 둘째 분기를 안내한다.
        if (!else_first) {
            const bool provisional_first_int =
                soft_expect && first.kind == Kind::Int32 && !first.quantity &&
                is_retypable_integer_literal_tree(then_arm);
            const Type* else_expect =
                (first.kind == Kind::Never || first.kind == Kind::Void || provisional_first_int)
                    ? expect
                    : ((expect && (!soft_expect || first.kind == Kind::Number ||
                                   (want_i32 && is_retypable_integer_literal_tree(then_arm))))
                           ? expect
                           : &first);
            second = check_arm(else_arm,
                               want_i32 || (!provisional_first_int && first.kind == Kind::Int32),
                               else_expect);
        }
        if (soft_expect && (first.kind == Kind::Number || first.kind == Kind::Int32) &&
            !first.quantity && is_retypable_integer_literal_tree(then_arm)) {
            if (first.kind == Kind::Number && second.kind == Kind::Int32 && !second.quantity) {
                first = retype_literal_expr(then_arm, true, nullptr);
            } else if (second.kind == Kind::Int8 || second.kind == Kind::Int16 ||
                       second.kind == Kind::Int64 || (second.kind == Kind::Float32 && !second.quantity) ||
                       is_unsigned_integer(second.kind)) {
                first = retype_literal_expr(then_arm, second.kind == Kind::Int32, &second);
            }
        } else if (soft_expect && first.kind == Kind::Number &&
                   (second.kind == Kind::Float32 || is_i32_quantity(second) || is_i64_quantity(second)) &&
                   is_retypable_float_literal_tree(then_arm)) {
            first = retype_literal_expr(then_arm, second.kind == Kind::Int32, &second);
        }
        if (soft_expect && (second.kind == Kind::Number || second.kind == Kind::Int32) &&
            !second.quantity && is_retypable_integer_literal_tree(else_arm)) {
            if (second.kind == Kind::Number && first.kind == Kind::Int32 && !first.quantity) {
                second = retype_literal_expr(else_arm, true, nullptr);
            } else if (first.kind == Kind::Int8 || first.kind == Kind::Int16 ||
                       first.kind == Kind::Int64 || (first.kind == Kind::Float32 && !first.quantity) ||
                       is_unsigned_integer(first.kind)) {
                second = retype_literal_expr(else_arm, first.kind == Kind::Int32, &first);
            }
        } else if (soft_expect && second.kind == Kind::Number &&
                   (first.kind == Kind::Float32 || is_i32_quantity(first) || is_i64_quantity(first)) &&
                   is_retypable_float_literal_tree(else_arm)) {
            second = retype_literal_expr(else_arm, first.kind == Kind::Int32, &first);
        }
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
            result = join_types(first, second);
        }
    }
    ExprInfo if_info;
    if_info.type = condition.kind == Kind::Never ? condition : result;
    if (if_info.type.kind == Kind::Slice && e.args.size() == 3) {
        const auto& ti = analysis_.exprs.at(&e.args[1]);
        const auto& ei = analysis_.exprs.at(&e.args[2]);
        if_info.param_borrow = (ti.type.kind == Kind::Never || ti.param_borrow) &&
                               (ei.type.kind == Kind::Never || ei.param_borrow);
    }
    return record(e, std::move(if_info));
}

void Checker::check_scalar_pattern(const Pattern& p, const Type& t) {
    const Type& tv = t.referent();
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
    if (is_protected(t) && !is_enum(t))
        fail(p.pos, "E_PHI", "a pattern cannot inspect a protected value");
    require_result_pattern(p, t);
    require_option_pattern(p, t);
    fail(p.pos, "E_TYPE", is_enum(t) ? "expected a variant of `" + type_text(t) + "` or `_`" :
         tv.kind == Kind::Bool ? "expected a bool pattern" :
         tv.kind == Kind::Char ? "expected a character pattern" :
         is_i32_quantity(tv) ? "integer quantity patterns require a binding or wildcard" :
         tv.kind == Kind::Int8 ? "expected an i8 pattern" :
         tv.kind == Kind::Int16 ? "expected an i16 pattern" :
         tv.kind == Kind::Int32 ? "expected an i32 pattern" :
         tv.kind == Kind::Text ? "expected a string literal or `_`" : "cannot inspect " + type_text(t) + " with this pattern");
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
        } else {
            if (foreign) require_visible(type, child.pos, "nested pattern");
            check_scalar_pattern(child, type);
        }
    }
    if (!p.rest && p.fields.size() != v.fields.size())
        fail(p.pos, "E_TYPE", "missing payload in pattern `" + p.path + "`; bind or discard each field");
    return info;
}

PatternInfo Checker::resolve_tuple_pattern(const Pattern& pattern, const Type& subject, Scope& names) {
    const Type& subj = subject.referent();
    if (subj.kind != Kind::Struct || !subj.structure->tuple)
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
        } else if (p.kind == Pattern::Kind::Tuple) {
            analysis_.patterns[&p] = resolve_tuple_pattern(p, t, names);
        } else if (p.kind != Pattern::Kind::Wildcard) {
            if (is_enum(t) && (p.kind == Pattern::Kind::Variant || none_variant)) {
                PatternInfo info = resolve_variant_pattern(p, *t.structure, names);
                lo = hi = info.variant->tag;
                analysis_.patterns[&p] = std::move(info);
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
    if (target.defer_only) {
        const Type prelim = prelim_check_literal_tree(value, scope);
        require_value(prelim, value.pos, "`break`");
        reject_local_text_escape(prelim, target.level, value.pos);
        if (prelim.kind != Kind::Never) {
            if (!target.value) target.value = number_type(Unit{}, false);
            merge_text_loans(target.value->text_loans, prelim.text_loans);
        }
        return;
    }
    bool prelim_ran = false;
    if ((!target.expect || target.expect_is_cast_hint) && !target.value &&
        (is_retypable_integer_literal_tree(value) || is_retypable_float_literal_tree(value) ||
         (!retyping_literal_tree_ && may_be_retypable_literal_tree(value)))) {
        if (!retyping_literal_tree_ &&
            !is_pure_integer_literal_tree(value) && !is_pure_float_literal_tree(value) &&
            !analysis_.exprs.contains(&value)) {
            const Type prelim = prelim_check_literal_tree(value, scope);
            require_value(prelim, value.pos, "`break`");
            prelim_ran = true;
        }
        if (is_retypable_integer_literal_tree(value) || is_retypable_float_literal_tree(value)) {
            target.pending_literals.push_back(&value);
            return;
        }
    }
    const Type* context = (target.expect && !target.expect_is_cast_hint)
        ? target.expect
        : target.value ? &*target.value : target.expect;
    const Type type = prelim_ran
        ? retype_literal_expr(value, context ? context->kind == Kind::Int32 : target.want_i32, context)
        : (context ? check_expected(value, scope, *context) : check_expr(value, scope, target.want_i32));
    require_value(type, value.pos, "`break`");
    if (target.expect && !target.expect_is_cast_hint && type.kind != Kind::Never)
        require_assignable(*target.expect, type, value.pos, "`break` value");
    reject_local_text_escape(type, target.level, value.pos);
    if (type.kind == Kind::Never) return;
    if (target.value) {
        require_assignable(*target.value, type, value.pos, "`break` value");
        target.value = join_types(*target.value, type);
    } else {
        target.value = type;
    }
}

void Checker::recheck_loop_breaks(const Expr& node, const Scope& scope, LoopBreaks& breaks) {
    switch (node.kind) {
    case Expr::Kind::Loop:
    case Expr::Kind::While:
    case Expr::Kind::WhileLet:
    case Expr::Kind::Closure:
    case Expr::Kind::MoveClosure:
    case Expr::Kind::AsyncMove:
    case Expr::Kind::Scope:
        return;
    case Expr::Kind::For:
    case Expr::Kind::Timeout:
        if (!node.args.empty()) recheck_loop_breaks(node.args.front(), scope, breaks);
        return;
    case Expr::Kind::Break:
        check_break(node, scope, breaks);
        for (const Expr& arg : node.args) recheck_loop_breaks(arg, scope, breaks);
        return;
    default:
        break;
    }
    for (const Expr& arg : node.args) recheck_loop_breaks(arg, scope, breaks);
    for (const Statement& st : node.body) {
        if (st.kind == Statement::Kind::LocalFunction) continue;
        for (const Expr& v : st.values) recheck_loop_breaks(v, scope, breaks);
    }
}

Type Checker::check_loop(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
    const auto prev_loop = analysis_.exprs.find(&e);
    const std::size_t loop_level =
        (prev_loop != analysis_.exprs.end() && prev_loop->second.prelim_scope_level > 0)
            ? prev_loop->second.prelim_scope_level
            : scope_level(scope) + 1;
    LoopBreaks breaks;
    breaks.takes_value = true;
    breaks.want_i32 = want_i32;
    breaks.expect = expect && expect->kind != Kind::Void && expect->kind != Kind::Never ? expect : nullptr;
    breaks.expect_is_cast_hint = breaks.expect && expect == cast_expect_;
    breaks.level = loop_level;
    const LoopTarget target(loop_break_, &breaks);
    const Expr& block = e.args.front();
    if (analysis_.exprs.contains(&block)) {
        const bool prev_retype = std::exchange(retyping_literal_tree_, true);
        try {
            recheck_loop_breaks(block, Scope{}, breaks);
            retyping_literal_tree_ = prev_retype;
        } catch (...) {
            retyping_literal_tree_ = prev_retype;
            throw;
        }
    } else {
        require_assignable(void_type(), check_expr(block, scope), block.pos, "loop body");
    }
    if (!breaks.pending_literals.empty()) {
        const Type* hard_ctx = breaks.value ? &*breaks.value
            : (breaks.expect && !breaks.expect_is_cast_hint ? breaks.expect : nullptr);
        if (hard_ctx) {
            for (const Expr* lit : breaks.pending_literals) {
                const Type type = retype_literal_expr(*lit, hard_ctx->kind == Kind::Int32, hard_ctx);
                require_value(type, lit->pos, "`break`");
                if (type.kind == Kind::Never) continue;
                if (breaks.value) {
                    require_assignable(*breaks.value, type, lit->pos, "`break` value");
                    breaks.value = join_types(*breaks.value, type);
                } else {
                    breaks.value = type;
                }
            }
        } else {
            const Type* soft_ctx = breaks.expect;
            const bool base_want_i32 = want_i32 || (soft_ctx && soft_ctx->kind == Kind::Int32);
            std::vector<Type> literal_types;
            literal_types.reserve(breaks.pending_literals.size());
            bool inferred_i32 = base_want_i32;
            for (const Expr* lit : breaks.pending_literals) {
                const Type type = retype_literal_expr(*lit, base_want_i32, soft_ctx);
                if (type.kind == Kind::Int32 && !type.quantity) inferred_i32 = true;
                literal_types.push_back(type);
            }
            for (std::size_t i = 0; i < breaks.pending_literals.size(); ++i) {
                const Expr* lit = breaks.pending_literals[i];
                Type type = literal_types[i];
                if (inferred_i32 && type.kind == Kind::Number && !type.quantity &&
                    is_retypable_integer_literal_tree(*lit)) {
                    type = retype_literal_expr(*lit, true, nullptr);
                }
                require_value(type, lit->pos, "`break`");
                if (type.kind == Kind::Never) continue;
                if (breaks.value) {
                    require_assignable(*breaks.value, type, lit->pos, "`break` value");
                    breaks.value = join_types(*breaks.value, type);
                } else {
                    breaks.value = type;
                }
            }
        }
    }
    // break가 없거나 모든 break 값이 발산하면(`break return 1;`) loop도 발산한다.
    ExprInfo info;
    info.type = (!breaks.any || (breaks.valued && !breaks.value))
        ? simple_type(Kind::Never)
        : (breaks.value ? *breaks.value : void_type());
    info.prelim_scope_level = loop_level;
    return record(e, std::move(info));
}

Type Checker::check_while(const Expr& e, const Scope& scope) {
    LoopBreaks breaks;
    const LoopTarget target(loop_break_, &breaks);
    const Expr& head = e.args.front();
    const bool patterned = e.kind == Expr::Kind::WhileLet;
    const Type subject = check_expr(head, scope, patterned && integer_patterns(e.arms.front().patterns));
    Scope body{&scope, {}};
    bool always = head.kind == Expr::Kind::Boolean && head.text == "true";
    if (patterned) {
        if (subject.kind == Kind::Void) fail(head.pos, "E_TYPE", "a pattern requires a value");
        const auto& patterns = e.arms.front().patterns;
        Type type = subject;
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
        if (src_val.kind == Kind::Struct && src_val.structure->vector_element) {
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
        element = *seq_val.structure->vector_element;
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
            if (base_val && base_val->kind == Kind::Struct && base_val->structure && base_val->structure->vector_element) {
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
                 type_text(sequence));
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
    Type type = binding_type(st, scope, integer_patterns(st.patterns));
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

Type Checker::check_match(const Expr& e, const Scope& scope, bool want_i32, const Type* expect,
                          bool defer_arms) {
    const bool conditional = e.kind == Expr::Kind::IfLet;
    if (retyping_literal_tree_ && analysis_.exprs.contains(&e)) {
        const Type subject = analysis_.exprs.at(&e.args.front()).type;
        const std::size_t arm_scope_level = analysis_.exprs.at(&e).prelim_scope_level;
        if (e.arms.empty()) {
            ExprInfo info;
            info.type = subject;
            info.prelim_scope_level = arm_scope_level;
            return record(e, std::move(info));
        }
        std::vector<Type> values(e.arms.size());
        std::vector<std::size_t> order;
        for (std::size_t i = 0; i < e.arms.size(); ++i) order.push_back(i);
        const bool soft_expect = !expect || expect == cast_expect_;
        if (soft_expect && !e.implicit_else) {
            std::stable_partition(order.begin(), order.end(), [&](std::size_t i) {
                const Expr& arm_expr = e.args[e.arms[i].value];
                return !is_retypable_integer_literal_tree(arm_expr) &&
                       !is_retypable_float_literal_tree(arm_expr);
            });
        }
        const Type* context = expect;
        bool integer = want_i32;
        bool seen_provisional_i32 = false;
        for (const std::size_t i : order) {
            const Expr& expression = e.args[e.arms[i].value];
            const Type& value = values[i] = check_expr(expression, Scope{}, integer, context);
            if (arm_scope_level > 0) reject_local_text_escape(value, arm_scope_level, expression.pos);
            if (expect && !e.implicit_else) infer_result_from(*expect, value, expression.pos);
            const bool provisional_int =
                soft_expect && value.kind == Kind::Int32 && !value.quantity &&
                is_retypable_integer_literal_tree(expression);
            if (provisional_int) seen_provisional_i32 = true;
            else integer |= value.kind == Kind::Int32;
            if ((!context || context == cast_expect_) && value.kind == Kind::Array) {
                context = &analysis_.exprs.at(&expression).type;
            } else if ((!context || context == cast_expect_) && !e.implicit_else &&
                       (value.kind == Kind::Int8 || value.kind == Kind::Int16 || value.kind == Kind::Int32 ||
                        value.kind == Kind::Int64 || value.kind == Kind::Float32 ||
                        is_unsigned_integer(value.kind) || is_i32_quantity(value)) &&
                       !is_retypable_integer_literal_tree(expression) &&
                       !is_retypable_float_literal_tree(expression)) {
                context = &analysis_.exprs.at(&expression).type;
            }
        }
        Type result = simple_type(Kind::Never);
        if (e.implicit_else)
            require_assignable(void_type(), values.front(), e.args[1].pos, "`if let` without `else`");
        for (std::size_t i = 0; i < e.arms.size(); ++i) {
            const Expr& arm = e.args[e.arms[i].value];
            Type value = values[i];
            if (soft_expect && context && context != expect &&
                (value.kind == Kind::Number || value.kind == Kind::Int32) && !value.quantity &&
                ((value.kind == Kind::Number &&
                  (context->kind == Kind::Float32 || is_i32_quantity(*context) || is_i64_quantity(*context)) &&
                  is_retypable_float_literal_tree(arm)) ||
                 ((context->kind == Kind::Int8 || context->kind == Kind::Int16 ||
                   context->kind == Kind::Int64 ||
                   (context->kind == Kind::Float32 && !context->quantity) ||
                   is_unsigned_integer(context->kind)) &&
                  is_retypable_integer_literal_tree(arm)))) {
                value = check_expr(arm, Scope{}, context->kind == Kind::Int32, context);
            } else if ((integer || seen_provisional_i32) && value.kind == Kind::Number && !value.quantity &&
                       is_retypable_integer_literal_tree(arm)) {
                value = check_expr(arm, Scope{}, true);
            }
            if (value.kind == Kind::Never) continue;
            if (result.kind == Kind::Never) { result = value; continue; }
            if (is_protected(result) != is_protected(value))
                fail(arm.pos, "E_PHI", conditional ? "both branches of an `if let` must keep patient data protected" :
                                                   "all match arms must keep patient data protected");
            require_assignable(result, value, arm.pos, conditional ? "`if let` branch" : "match arm");
            result = join_types(result, value);
        }
        ExprInfo info;
        info.type = subject.kind == Kind::Never ? subject : result;
        info.prelim_scope_level = arm_scope_level;
        return record(e, std::move(info));
    }
    const Expr& input = e.args.front();
    const auto* bound = input.kind == Expr::Kind::Name ? scope.find(input.text) : nullptr;
    const bool shared = bound && bound->is_borrowed_value() && is_enum(*bound);
    const Type subject = shared ? check_name(input, scope, true) :
        check_expr(input, scope, !conditional || integer_patterns(e.arms.front().patterns));
    const Type& subj_val = subject.referent();
    const bool tuple = subj_val.kind == Kind::Struct && subj_val.structure->tuple;
    if (!conditional && is_protected(subject) && !is_enum(subject) && !tuple)
        fail(e.args.front().pos, "E_PHI", "match cannot inspect a protected subject");
    if (!conditional && subj_val.kind != Kind::Bool && subj_val.kind != Kind::Int8 &&
        subj_val.kind != Kind::Int16 && subj_val.kind != Kind::Int32 && subj_val.kind != Kind::Char &&
        subj_val.kind != Kind::Text && subject.kind != Kind::Never && subj_val.kind != Kind::JobPriority &&
        subj_val.kind != Kind::RoundingMode && !is_enum(subject) && !tuple)
        fail(e.args.front().pos, "E_TYPE",
             "match subject must be bool, i8, i16, i32, char, str or an enum, got " + type_text(subject));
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
    if (defer_arms) {
        bool any_value = false;
        Type merged_loans = number_type(Unit{}, false);
        for (std::size_t i = 0; i < e.arms.size(); ++i) {
            const MatchArm& arm = e.arms[i];
            const Scope& local = scopes[i];
            if (arm.guard) {
                const Expr& guard = e.args[*arm.guard];
                require_assignable(simple_type(Kind::Bool), check_expr(guard, local), guard.pos, "match guard");
            }
            const Expr& expression = e.args[arm.value];
            prelim_envs_[&expression] = snapshot_prelim_env(local);
            const Type value = prelim_check_literal_tree(expression, local);
            reject_local_text_escape(value, scope_level(local), expression.pos);
            if (value.kind != Kind::Never) {
                any_value = true;
                merge_text_loans(merged_loans.text_loans, value.text_loans);
            }
        }
        ExprInfo info;
        info.type = (subject.kind == Kind::Never || !any_value)
            ? simple_type(Kind::Never)
            : std::move(merged_loans);
        info.prelim_deferred = true;
        info.prelim_scope_level = scope_level(scope) + 1;
        return record(e, std::move(info));
    }

    std::vector<Type> values(e.arms.size());
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < e.arms.size(); ++i) order.push_back(i);
    std::vector<bool> guard_checked(e.arms.size(), false);
    std::vector<bool> arm_prelim_ran(e.arms.size(), false);
    const bool soft_expect = !expect || expect == cast_expect_;
    if (soft_expect && !retyping_literal_tree_ && !e.implicit_else &&
        !(expect && unresolved_result(*expect))) {
        for (std::size_t i = 0; i < e.arms.size(); ++i) {
            const MatchArm& arm = e.arms[i];
            const Expr& arm_expr = e.args[arm.value];
            if (!is_integer_literal_tree(arm_expr) && !is_float_literal_tree(arm_expr) &&
                may_be_retypable_literal_tree(arm_expr) && !analysis_.exprs.contains(&arm_expr)) {
                if (arm.guard) {
                    const Expr& guard = e.args[*arm.guard];
                    require_assignable(simple_type(Kind::Bool), check_expr(guard, scopes[i]),
                                       guard.pos, "match guard");
                    guard_checked[i] = true;
                }
                const Type prelim = prelim_check_literal_tree(arm_expr, scopes[i]);
                reject_local_text_escape(prelim, scope_level(scopes[i]), arm_expr.pos);
                arm_prelim_ran[i] = true;
            }
        }
    }
    if (expect && unresolved_result(*expect) && !e.implicit_else) {
        std::stable_partition(order.begin(), order.end(), [&](std::size_t i) {
            return !needs_result_context(e.args[e.arms[i].value], result_shadowing(scopes[i], e.pos));
        });
    } else if (soft_expect && !e.implicit_else) {
        std::stable_partition(order.begin(), order.end(), [&](std::size_t i) {
            const Expr& arm_expr = e.args[e.arms[i].value];
            return !is_retypable_integer_literal_tree(arm_expr) &&
                   !is_retypable_float_literal_tree(arm_expr);
        });
    }
    const Type* context = expect;
    bool integer = want_i32;
    bool seen_provisional_i32 = false;
    for (const std::size_t i : order) {
        const MatchArm& arm = e.arms[i];
        const Scope& local = scopes[i];
        if (arm.guard && !guard_checked[i]) {
            const Expr& guard = e.args[*arm.guard];
            require_assignable(simple_type(Kind::Bool), check_expr(guard, local), guard.pos, "match guard");
        }
        const Expr& expression = e.args[arm.value];
        const Type& value = values[i] = arm_prelim_ran[i]
            ? retype_literal_expr(expression, integer, context)
            : check_expr(expression, local, integer, context);
        reject_local_text_escape(value, scope_level(local), expression.pos);
        if (expect && !e.implicit_else) infer_result_from(*expect, value, expression.pos);
        const bool provisional_int =
            soft_expect && value.kind == Kind::Int32 && !value.quantity &&
            is_retypable_integer_literal_tree(expression);
        if (provisional_int) seen_provisional_i32 = true;
        else integer |= value.kind == Kind::Int32;
        if ((!context || context == cast_expect_) && (value.kind == Kind::Array || value.kind == Kind::Slice)) {
            context = &analysis_.exprs.at(&expression).type;
        } else if ((!context || context == cast_expect_) && !e.implicit_else &&
                   (value.kind == Kind::Int8 || value.kind == Kind::Int16 || value.kind == Kind::Int32 ||
                    value.kind == Kind::Int64 || value.kind == Kind::Float32 ||
                    is_unsigned_integer(value.kind) || is_i32_quantity(value)) &&
                   !is_retypable_integer_literal_tree(expression) &&
                   !is_retypable_float_literal_tree(expression)) {
            context = &analysis_.exprs.at(&expression).type;
        }
    }
    Type result = simple_type(Kind::Never);
    if (e.implicit_else)
        require_assignable(void_type(), values.front(), e.args[1].pos, "`if let` without `else`");
    for (std::size_t i = 0; i < e.arms.size(); ++i) {
        const Expr& arm = e.args[e.arms[i].value];
        Type value = values[i];
        if (soft_expect && context && context != expect &&
            (value.kind == Kind::Number || value.kind == Kind::Int32) && !value.quantity &&
            ((value.kind == Kind::Number &&
              (context->kind == Kind::Float32 || is_i32_quantity(*context) || is_i64_quantity(*context)) &&
              is_retypable_float_literal_tree(arm)) ||
             ((context->kind == Kind::Int8 || context->kind == Kind::Int16 ||
               context->kind == Kind::Int64 ||
               (context->kind == Kind::Float32 && !context->quantity) ||
               is_unsigned_integer(context->kind)) &&
              is_retypable_integer_literal_tree(arm)))) {
            value = retype_literal_expr(arm, context->kind == Kind::Int32, context);
        } else if ((integer || seen_provisional_i32) && value.kind == Kind::Number && !value.quantity &&
                   is_retypable_integer_literal_tree(arm)) {
            value = retype_literal_expr(arm, true, nullptr);
        }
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
        result = join_types(result, value);
    }
    ExprInfo info;
    info.type = subject.kind == Kind::Never ? subject : result;
    if (info.type.kind == Kind::Slice) {
        info.param_borrow = !e.arms.empty() && std::ranges::all_of(e.arms, [&](const MatchArm& arm) {
            const auto& ai = analysis_.exprs.at(&e.args[arm.value]);
            return ai.type.kind == Kind::Never || ai.param_borrow;
        });
    }
    info.prelim_scope_level = scope_level(scope) + 1;
    return record(e, std::move(info));
}

Type Checker::check_number(const Expr& e, bool want_i32, bool want_f32) {
    if (want_i32 && is_bare_integer(e)) {
        return record_i32_literal(e, e.text, false);
    }
    const auto malformed = [&] {
        fail(e.pos, "E_TYPE", "malformed numeric literal; use a decimal such as 1.5 or 2e3");
    };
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
    if (e.unit.empty()) {
        info.type = number_type(Unit{}, false); // 단위 대괄호가 없는 f64 리터럴이다.
    } else {
        if (is_blank(e.unit)) {
            fail_empty_unit(e.pos);
        }
        // `1[m L]`이 mL로 읽히지 않고 거부되도록 그대로 전달한다.
        info.type = number_type(parse_unit(e.unit, e.pos), true);
    }
    if (want_f32) info.type.kind = Kind::Float32;
    return record(e, std::move(info));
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

int Checker::option_literal_context(const Expr& e, const Scope& scope) {
    if (is_builtin_none(e, scope)) return 2;
    if (e.kind != Expr::Kind::Call || e.closure_invocation || e.args.size() != 1) return 0;
    if (e.text == "Some") {
        if (scope.find(e.text) || function_name(e)) return 0;
    } else if (e.text == "Option::Some") {
        if (associated_callee(e.text, e.pos) || enum_owner(e.text, e.pos) || imported_module("Option", e.text, e.pos))
            return 0;
    } else return 0;
    const Expr& payload = e.args.front();
    if (payload.kind == Expr::Kind::String || is_integer_literal_tree(payload) || integer_quantity_literal(payload)) return 1;
    return std::max(option_literal_context(payload, scope), result_literal_context(payload, scope));
}

int Checker::result_literal_context(const Expr& e, const Scope& scope) {
    if (e.kind != Expr::Kind::Call || e.closure_invocation) return 0;
    if (e.text == "Ok" || e.text == "Err") {
        return scope.find(e.text) || function_name(e) ? 0 : 2;
    }
    if (e.text == "Result::Ok" || e.text == "Result::Err") {
        return associated_callee(e.text, e.pos) || enum_owner(e.text, e.pos) || imported_module("Result", e.text, e.pos)
            ? 0 : 2;
    }
    return 0;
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
    if (e.text.find("::") != std::string::npos)
        fail(e.pos, "E_SYNTAX", "qualified function path `" + e.text + "` requires an argument list");
    if (const auto* type = scope.find(e.text)) {
        if (read) read_binding(*type);
        if (type->is_ref() && type->referent().kind == Kind::Closure)
            fail(e.pos, "E_BORROW", "a Fn callback can only be called or passed to a scoped Fn parameter");
        if (type->is_borrowed_value() && type->kind != Kind::Slice && !shared_observation) {
            if (type->referent().kind == Kind::PatientId)
                fail(e.pos, "E_BORROW", "a shared PatientId parameter can only be passed to a shared PatientId parameter");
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
        info.type = *type;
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
    if (!found || found->vector_element || found->arc || found->sync_kind != StructInfo::SyncKind::None)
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
    const auto* expected = expect && expect->kind == Kind::Struct && expect->structure->tuple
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
    const bool shared = shared_structure_place(target, scope);
    const Type receiver = shared && target.kind == Expr::Kind::Name
        ? check_name(target, scope, true) : check_expr(target, scope);
    if (receiver.kind == Kind::Never) return record(e, receiver);
    const Type& recv_val = receiver.referent();
    if (recv_val.kind != Kind::Struct) {
        fail(e.pos, is_protected(receiver) ? "E_PHI" : "E_TYPE",
             "field `" + e.text + "` is not available on " + type_text(receiver));
    }
    const auto& structure = *recv_val.structure;
    const bool numbered = !e.text.empty() && is_integer_literal(e.text);
    if (numbered && !structure.tuple)
        fail(e.pos, "E_TYPE", "a numbered field needs a tuple, got " + type_text(receiver));
    const auto found = structure.field_indices.find(field_key(e.text));
    if (found == structure.field_indices.end()) {
        if (structure.decl->omitted_body) omitted_field(structure, e.text, e.pos);
        fail(e.pos, "E_NAME", "`" + spelled(structure, e.pos.file) + "` has no field `" + e.text + "`");
    }
    ExprInfo info;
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
    if (bound && (bound->is_borrowed_value() || bound->is_str_ref() || bound->kind == Kind::Cell))
        borrowed("`" + operand.text + "` (" + (bound->borrowed_string ? std::string("String") : type_text(*bound)) + ")");
    if (bound && bound->borrowed_pattern)
        fail(e.pos, "E_TYPE", "dereferencing borrowed `" + operand.text + "` of type " + type_text(*bound) +
             " is not supported yet; `*` reads only a " + std::string(supported) +
             " binding of a pattern on a borrowed value");
    const Type value = check_expr(operand, scope);
    if (value.is_borrowed_value() || value.is_str_ref()) borrowed("a " + type_text(value));
    fail(e.pos, "E_TYPE", "cannot dereference a value of type " + type_text(value) +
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
    const bool is_vec = base_val.kind == Kind::Struct && base_val.structure && base_val.structure->vector_element;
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
    const Type elem = is_vec ? *base_val.structure->vector_element : *base_val.element;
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

Type Checker::check_unary(const Expr& e, const Scope& scope, bool want_i32, const Type* expect) {
    const std::string op = compact(e.text);
    if (op == "*") return check_dereference(e, scope);
    if (op == "&" || op == "&mut") {
        const bool is_mut = op == "&mut";
        const Expr& operand = e.args.front();
        if (operand.kind == Expr::Kind::Index && operand.args.size() == 2 &&
            operand.args[1].kind == Expr::Kind::Range) {
            return check_slice_borrow(e, scope, is_mut, expect);
        }
        if (is_mut) {
            const Type target_t = operand.kind == Expr::Kind::Name && shared_structure_place(operand, scope)
                ? check_name(operand, scope, true)
                : check_expr(operand, scope);
            const Type& target_val = target_t.referent();
            if (target_val.kind == Kind::Array || target_val.kind == Kind::Slice ||
                (expect && expect->kind == Kind::Slice &&
                 target_val.kind == Kind::Struct && target_val.structure && target_val.structure->vector_element)) {
                return check_slice_borrow(e, scope, true, expect);
            }
            if (target_val.kind == Kind::Struct && !is_enum(target_val)) {
                fail(e.pos, "E_BORROW", "a mutable &mut reference is only allowed as an argument or local reference binding");
            }
            if (expect && expect->kind == Kind::Slice) {
                return check_slice_borrow(e, scope, true, expect);
            }
            fail(e.pos, "E_TYPE", "unsupported unary operator `&mut`");
        }
        const Type value = expect && expect->kind == Kind::Slice &&
                operand.kind == Expr::Kind::Name && shared_structure_place(operand, scope)
            ? check_name(operand, scope, true)
            : check_expr(operand, scope);
        const Type& val = value.referent();
        if (val.kind == Kind::Array || val.kind == Kind::Slice ||
            (expect && expect->kind == Kind::Slice &&
             val.kind == Kind::Struct && val.structure && val.structure->vector_element)) {
            return check_slice_borrow(e, scope, false, expect);
        }
        if (val.kind == Kind::PatientId)
            fail(e.pos, "E_BORROW", "a shared PatientId reference is only allowed as an argument for a shared parameter");
        if (val.kind == Kind::Struct)
            fail(e.pos, "E_BORROW", "a shared structure reference is only allowed as an argument for a shared parameter");
        if (value.kind == Kind::Cell && operand.kind != Expr::Kind::Name)
            fail(operand.pos, "E_TYPE", "a shared Cell reference needs a named Cell<i32> owner");
        if (!value.is_owned_text())
            fail(e.pos, "E_TYPE", "a shared Cell reference needs a local let binding or synchronous call argument");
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
    if (e.args.size() != 1) {
        fail(e.pos, "E_TYPE", "malformed unary expression");
    }
    const Expr& operand = e.args[0];
    // 단항 마이너스만 정수 문맥을 리터럴 피연산자에 전달한다.
    const bool negate = op == "-";
    const bool bitnot = op == "~";
    if (negate && want_i32 && is_bare_integer(operand)) {
        // INT32_MIN의 부호 없는 크기 자체는 i32 값이 아니다.
        return record_i32_literal(e, operand.text, true);
    }
    const bool unary_i32 = (negate && want_i32) || (bitnot && (want_i32 || !expect));
    const Type t = check_expr(operand, scope, unary_i32, (negate || op == "+" || bitnot) ? expect : nullptr);
    if (t.kind == Kind::Never) return record(e, t);
    if (op == "!") {
        require_assignable(simple_type(Kind::Bool), t, e.pos, "unary `!`");
        return record(e, t);
    }
    if (bitnot) {
        require_value(t, e.args[0].pos, "unary `~`");
        if (is_protected(t)) {
            fail(e.pos, "E_PHI",
                 "bitwise operation on protected " + type_text(t) + " is not allowed; patient data must stay opaque");
        }
        if (t.quantity) {
            fail(e.pos, "E_UNIT", "bitwise `~` requires a bare integer operand without units, got " + type_text(t));
        }
        if (!is_signed_integer(t.kind) && !is_unsigned_integer(t.kind)) {
            fail(e.pos, "E_TYPE",
                 "unary `~` requires an integer operand (i8, i16, i32, i64, u8, u16, u32, u64, or usize) but got " +
                     type_text(t));
        }
        return record(e, t);
    }
    if (op != "-" && op != "+") {
        fail(e.pos, "E_TYPE", "unsupported unary operator `" + op + "`");
    }
    require_value(t, e.args[0].pos, "unary `" + op + "`");
    if (is_protected(t)) {
        fail(e.pos, "E_PHI",
             "arithmetic on protected " + type_text(t) + " is not allowed; patient data must stay opaque");
    }
    if (t.kind != Kind::Number && t.kind != Kind::Float32 && !is_signed_integer(t.kind)) {
        fail(e.pos, "E_TYPE",
             "unary `" + op + "` requires a signed numeric operand (f32, f64, i8, i16, i32, or i64) but got " +
                 type_text(t));
    }
    // 아핀 척도 위의 점에는 덧셈 역원이 없다. 계산된 값으로서 -(10[Cel])은
    // 무엇의 -10 °C도 아니다. -40[Cel] 같은 음의 절대 리터럴만
    // 마이너스로 쓰며, `+`는 항등 연산이다.
    if (negate && is_point_quantity(t) && operand.kind != Expr::Kind::Number) {
        fail(e.pos, "E_UNIT",
             "unary `-` cannot negate a computed " + type_text(t) +
                 " temperature point; write a negative point as a literal (e.g. -40[Cel]), "
                 "or subtract points to get a " + type_text(number_type(difference_unit(t.unit), true)) +
                 " difference and negate that");
    }
    if (negate && t.kind == Kind::Float32 && is_affine_unit(t.unit) && operand.kind != Expr::Kind::Number)
        fail(e.pos, "E_UNIT", "cannot negate a computed f32 temperature point");
    if (negate && (is_i32_quantity(t) || is_i64_quantity(t)) && is_affine_unit(t.unit))
        fail(e.pos, "E_UNIT", "cannot negate a computed integer temperature point");
    if (const auto special = explicit_f64_nonfinite(e); t.kind == Kind::Number && special) {
        ExprInfo info;
        info.type = t;
        info.explicit_nonfinite = true;
        info.constant_scalar = *special;
        return record(e, std::move(info));
    }
    return record(e, t);
}

Type Checker::check_assign(const Expr& e, const Scope& scope) {
    const Expr& target = e.args.front();
    const bool field = target.kind == Expr::Kind::Field;
    const bool indexed = target.kind == Expr::Kind::Index;
    const Expr& root = (field || indexed) ? place_root(target) : field_root(target);
    if (root.kind == Expr::Kind::Name) capture_contextual_none(root, scope);
    const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
    if (!binding && root.kind == Expr::Kind::Name && named_constant(root))
        fail(root.pos, "E_TYPE", "cannot assign to constant `" + root.text + "`");
    if (shared_structure_place(target, scope) && !((field || indexed) && binding && binding->is_exclusive_borrow()))
        fail(target.pos, "E_BORROW", "cannot change a shared structure parameter");
    // 가변 참조를 통한 대입은 아직 범위 밖이다. `*`는 대여한 패턴의 스칼라를 읽기만 한다.
    if (target.kind == Expr::Kind::Unary && target.text == "*")
        fail(target.pos, "E_TYPE", "assignment through `*` is not supported; `*` only reads a bool, i32, i64, "
             "f32 or f64 binding of a pattern on a borrowed value");
    if (!field && !indexed && (target.kind != Expr::Kind::Name || target.text.find("::") != std::string::npos))
        fail(target.pos, "E_TYPE", "assignment requires a named local declared with `var`");
    if (!field && !indexed && binding && binding->closure_capture)
        fail(target.pos, "E_TYPE", "reassignment of a captured binding is not supported");
    if (field && !(binding && (binding->is_exclusive_borrow() || binding->is_mutable)))
        fail(target.pos, "E_TYPE", "field assignment requires a mutable `var` binding or `&mut` receiver");
    if (indexed) {
        const Expr& seq_expr = target.args.front();
        const Type seq_type = seq_expr.kind == Expr::Kind::Name && shared_structure_place(seq_expr, scope)
            ? check_name(seq_expr, scope, true) : check_expr(seq_expr, scope);
        const Type& seq_val = seq_type.referent();
        const bool is_vec = seq_val.kind == Kind::Struct && seq_val.structure && seq_val.structure->vector_element;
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
    if (!field && !indexed && !binding->is_mutable)
        fail(target.pos, "E_TYPE", "cannot assign to immutable binding `" + target.text + "`; declare it with `var`");
    if (in_contract_ && predicate_outer_->find(root.text) == binding)
        fail(target.pos, "E_TYPE", "a contract or assert predicate cannot assign to an enclosing binding");
    const Type actual = e.text == "=" ? check_expected(e.args[1], scope, expected) :
        check_binary(e, scope, expected.kind == Kind::Int32, e.text.substr(0, e.text.size() - 1), &expected);
    if (!actual.text_loans.empty())
        fail(e.args[1].pos, "E_BORROW", "assign a borrowed string to an immutable let binding");
    const std::string label = indexed ? "indexed assignment" : "assignment to `" + target.text + "`";
    require_signature_type(expected, actual, e.pos, label);
    if (actual.kind == Kind::Number && actual.quantity && !expected.quantity)
        fail(e.pos, "E_UNIT", label + " would erase a dimensionless unit; declare the binding as f64[1]");
    if (field || indexed) note_drops(expected, e.pos);
    return record(e, actual.kind == Kind::Never ? actual : void_type());
}

Type Checker::check_binary(const Expr& e, const Scope& scope, bool want_i32, const std::string& op,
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
    // `%`는 i8/i16/i32/i64/u32/u64/usize, 비트 연산은 i8/i16/i32/i64/u8/u16/u32/u64/usize에 정의한다.
    const bool integer_context =
        (want_i32 || ((op == "%" || bitwise) &&
                      (!expect || !(expect->kind == Kind::Int8 || expect->kind == Kind::Int16 ||
                                    expect->kind == Kind::Int64 || is_unsigned_integer(expect->kind))))) &&
        !comparison;
    const auto eq_context = [&](const Expr& operand) {
        return std::max(option_literal_context(operand, scope), result_literal_context(operand, scope));
    };
    const bool soft_expect = !expect || expect == cast_expect_;
    const bool eq_rhs_first = equality && eq_context(lhs) > eq_context(rhs);
    bool lhs_prelim_ran = false;
    if (soft_expect && !retyping_literal_tree_ && !eq_rhs_first &&
        !is_integer_literal_tree(lhs) && !is_float_literal_tree(lhs) &&
        may_be_retypable_literal_tree(lhs) && !analysis_.exprs.contains(&lhs)) {
        prelim_check_literal_tree(lhs, scope);
        lhs_prelim_ran = true;
    }
    const bool lhs_is_int_lit = is_retypable_integer_literal_tree(lhs);
    const bool lhs_is_flt_lit = is_retypable_float_literal_tree(lhs);
    const bool arithmetic_lit_right = (op == "+" || op == "-" || op == "*" || op == "/") &&
                                      lhs_is_int_lit &&
                                      !is_retypable_integer_literal_tree(rhs) &&
                                      (!expect || expect == cast_expect_ || expect->kind == Kind::Float32 ||
                                       (!expect->quantity &&
                                        (expect->kind == Kind::Int8 || expect->kind == Kind::Int16 ||
                                         expect->kind == Kind::Int32 || expect->kind == Kind::Int64 ||
                                         is_unsigned_integer(expect->kind))));
    const bool float_lit_right = (comparison || op == "+" || op == "-" || op == "*" || op == "/") &&
                                 lhs_is_flt_lit &&
                                 !is_retypable_float_literal_tree(rhs) &&
                                 (comparison || !expect || expect == cast_expect_ ||
                                  expect->kind == Kind::Float32 || expect->kind == Kind::Number);
    const bool literal_right_first = ((op == "%" || bitwise || comparison) &&
                                      lhs_is_int_lit &&
                                      !is_retypable_integer_literal_tree(rhs)) ||
                                     arithmetic_lit_right || float_lit_right;
    const bool right_first = eq_rhs_first || literal_right_first;
    const Type* quantity_context = !comparison && expect &&
                                   (is_i32_quantity(*expect) || expect->kind == Kind::Float32 ||
                                    expect->kind == Kind::Int8 || expect->kind == Kind::Int16 ||
                                    expect->kind == Kind::Int64 || expect->kind == Kind::UInt32 ||
                                    expect->kind == Kind::UInt64 || expect->kind == Kind::USize ||
                                    (bitwise && is_unsigned_integer(expect->kind))) ? expect : nullptr;
    Type right;
    if (right_first) {
        right = literal_right_first
            ? check_expr(rhs, scope, integer_context, quantity_context)
            : check_expr(rhs, scope);
    }
    Type expected_carrier;
    const auto unwrap_borrow = [&](const Type& value) -> const Type& {
        expected_carrier = strip_borrow(value);
        return expected_carrier;
    };
    const auto integer_side_context = [&](const Type& t) {
        return is_i32_quantity(t) || t.kind == Kind::Int8 || t.kind == Kind::Int16 || t.kind == Kind::Int32 ||
               t.kind == Kind::Int64 || t.kind == Kind::UInt32 || t.kind == Kind::UInt64 || t.kind == Kind::USize ||
               ((comparison || bitwise) && is_unsigned_integer(t.kind));
    };
    const auto check_lhs = [&](bool int_ctx, const Type* ctx) {
        return lhs_prelim_ran
            ? retype_literal_expr(lhs, int_ctx, ctx)
            : check_expr(lhs, scope, int_ctx, ctx);
    };
    Type left;
    if (right_first && equality && (is_option(right) || is_checked_result(right))) {
        const Type& exp = unwrap_borrow(right);
        left = check_lhs(exp.kind == Kind::Int32, &exp);
    } else if (literal_right_first && integer_side_context(right) &&
               (lhs_is_int_lit || is_i32_quantity(right) || is_i64_quantity(right))) {
        const Type& exp = unwrap_borrow(right);
        left = check_lhs(exp.kind == Kind::Int32, &exp);
    } else if (literal_right_first && right.kind == Kind::Float32 &&
               (lhs_is_flt_lit || lhs_is_int_lit)) {
        const Type& exp = unwrap_borrow(right);
        left = check_lhs(exp.kind == Kind::Int32, &exp);
    } else {
        left = check_lhs(integer_context, quantity_context);
    }
    if (!right_first) {
        const bool provisional_left_int =
            soft_expect && left.kind == Kind::Int32 && !left.quantity &&
            is_retypable_integer_literal_tree(lhs);
        right = (!provisional_left_int &&
                 (integer_side_context(left) || left.kind == Kind::Float32 ||
                  (equality && (is_option(left) || is_checked_result(left)))))
            ? check_expected(rhs, scope, unwrap_borrow(left))
            : check_expr(rhs, scope, integer_context || (!provisional_left_int && left.kind == Kind::Int32),
                         quantity_context);
    }
    auto reconcile_side = [&](const Expr& side_expr, Type& side, const Type& peer) {
        if (peer.kind == Kind::Float32 && side.kind == Kind::Number && !side.quantity &&
            is_retypable_float_literal_tree(side_expr)) {
            side = retype_literal_expr(side_expr, false, &peer);
            return;
        }
        if ((is_i32_quantity(peer) || is_i64_quantity(peer)) && side.kind == Kind::Number &&
            integer_quantity_literal(side_expr)) {
            side = retype_literal_expr(side_expr, peer.kind == Kind::Int32, &peer);
            return;
        }
        const bool peer_wide_or_narrow =
            peer.kind == Kind::Int8 || peer.kind == Kind::Int16 || peer.kind == Kind::Int64 ||
            peer.kind == Kind::UInt32 || peer.kind == Kind::UInt64 || peer.kind == Kind::USize ||
            ((comparison || bitwise) && is_unsigned_integer(peer.kind));
        const bool side_retypable_num =
            (side.kind == Kind::Number || (soft_expect && side.kind == Kind::Int32)) && !side.quantity;
        if (peer_wide_or_narrow && side_retypable_num &&
            (is_retypable_integer_literal_tree(side_expr) ||
             (side.kind == Kind::Number && is_retypable_float_literal_tree(side_expr)))) {
            side = retype_literal_expr(side_expr, peer.kind == Kind::Int32, &peer);
            return;
        }
        if (side.kind == Kind::Number && !side.quantity && peer.kind == Kind::Int32 && !peer.quantity &&
            is_retypable_integer_literal_tree(side_expr)) {
            // 리터럴로만 된 피연산자는 타입이 있는 상대 피연산자에서 i32를 받는다.
            // 이를 문맥 안에서 다시 검사하는 것은 선형이며 연쇄적으로 번지지 않는다.
            // 다시 하는 검사 자체가 정수 문맥이기 때문이다.
            side = retype_literal_expr(side_expr, true, nullptr);
        }
    };
    reconcile_side(lhs, left, right);
    reconcile_side(rhs, right, left);
    if (!comparison && !bitwise && op != "+" && op != "-" && op != "*" && op != "/" && op != "%") {
        fail(e.pos, "E_TYPE", "unsupported operator `" + op + "`");
    }
    require_value(left, e.args[0].pos, "operator `" + op + "`");
    require_value(right, e.args[1].pos, "operator `" + op + "`");
    if (is_protected(left) || is_protected(right)) {
        const Type& p = is_protected(left) ? left : right;
        fail(e.pos, "E_PHI",
             "operator `" + op + "` cannot be applied to protected " + type_text(p) +
                 "; patient data must stay opaque, remove it from the computation");
    }
    if (left.kind == Kind::Never || right.kind == Kind::Never) return record(e, simple_type(Kind::Never));

    if (comparison) {
        if (left.kind == Kind::Slice || right.kind == Kind::Slice) {
            fail(e.pos, "E_TYPE", "comparison `" + op + "` is not defined for " + type_text(left));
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
        if (!ordered_scalar(left.kind) && !(equality && equatable(left))) {
            fail(e.pos, "E_TYPE", "comparison `" + op + "` is not defined for " + type_text(left));
        }
        return record(e, simple_type(Kind::Bool));
    }

    if (bitwise) {
        if (left.quantity || right.quantity) {
            fail(e.pos, "E_UNIT", "bitwise operator `" + op + "` requires bare integer operands without units");
        }
        const bool valid_type = (is_signed_integer(left.kind) || is_unsigned_integer(left.kind)) &&
                                left.kind == right.kind;
        if (!valid_type) {
            fail(e.pos, "E_TYPE",
                 "bitwise operator `" + op +
                     "` needs two matching integer operands (i8, i16, i32, i64, u8, u16, u32, u64, or usize), got " +
                     type_text(left) + " and " + type_text(right));
        }
        return record(e, left);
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
        fail(e.pos, "E_TYPE",
             "operator `%` needs two matching i8, i16, i32, i64, u32, u64, or usize operands, got " +
                 type_text(left) + " and " + type_text(right) +
                 "; the remainder is defined only for i8, i16, i32, i64, u32, u64, and usize");
    if (left.kind == Kind::Float32 || right.kind == Kind::Float32) {
        if (left.kind != right.kind)
            fail(e.pos, "E_TYPE", "f32 arithmetic requires two f32 operands");
        if ((left.quantity && is_affine_unit(left.unit)) || (right.quantity && is_affine_unit(right.unit)))
            fail(e.pos, "E_UNIT", "arithmetic on f32 temperature points is not supported");
        if (op == "+" || op == "-") {
            require_assignable(left, right, e.pos, "operator `" + op + "`");
            return record(e, left);
        }
        Type result = number_type(combine_units(left.unit, right.unit, op == "/", e.pos), left.quantity || right.quantity);
        result.kind = Kind::Float32;
        return record(e, result);
    }
    if (left.kind == Kind::Int64 || right.kind == Kind::Int64) {
        if (left.kind != right.kind) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` needs two i64 operands for 64-bit integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            if (op != "+" && op != "-")
                fail(e.pos, "E_UNIT", "integer quantities support addition and subtraction, not `" + op + "`");
            require_assignable(left, right, e.pos, "operator `" + op + "`");
            if (is_affine_unit(left.unit))
                fail(e.pos, "E_UNIT", "arithmetic on integer temperature points is not supported");
        }
        return record(e, left);
    }
    if (left.kind == Kind::UInt32 || right.kind == Kind::UInt32) {
        if (left.kind != right.kind) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` needs two u32 operands for unsigned 32-bit integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            fail(e.pos, "E_UNIT", "u32 quantities are not supported in arithmetic");
        }
        return record(e, left);
    }
    if (left.kind == Kind::Int8 || right.kind == Kind::Int8) {
        if (left.kind != right.kind) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` needs two i8 operands for 8-bit signed arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        return record(e, left);
    }
    if (left.kind == Kind::Int16 || right.kind == Kind::Int16) {
        if (left.kind != right.kind) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` needs two i16 operands for 16-bit signed arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        return record(e, left);
    }
    if (left.kind == Kind::UInt64 || right.kind == Kind::UInt64) {
        if (left.kind != right.kind) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` needs two u64 operands for unsigned 64-bit integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            fail(e.pos, "E_UNIT", "u64 quantities are not supported in arithmetic");
        }
        return record(e, left);
    }
    if (left.kind == Kind::USize || right.kind == Kind::USize) {
        if (left.kind != right.kind) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` needs two usize operands for pointer-sized unsigned arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        return record(e, left);
    }
    if (is_unsigned_integer(left.kind) || is_unsigned_integer(right.kind))
        fail(e.pos, "E_TYPE", "u8/u16 arithmetic requires explicit widening, e.g. with `as i32`");

    if (left.kind == Kind::Int32 || right.kind == Kind::Int32) {
        if (left.kind != right.kind) {
            fail(e.pos, "E_TYPE",
                 "operator `" + op + "` needs two i32 operands for integer arithmetic, got " +
                     type_text(left) + " and " + type_text(right));
        }
        if (left.quantity || right.quantity) {
            if (op != "+" && op != "-")
                fail(e.pos, "E_UNIT", "integer quantities support addition and subtraction, not `" + op + "`");
            require_assignable(left, right, e.pos, "operator `" + op + "`");
            if (is_affine_unit(left.unit))
                fail(e.pos, "E_UNIT", "arithmetic on integer temperature points is not supported");
        }
        return record(e, left);
    }

    if (left.kind == Kind::Affine) {
        if (op == "*" && right.kind == Kind::Point) {
            if (right.frame.marker)
                fail(e.pos, "E_SPACE", type_text(left) + " cannot transform " + type_text(right));
            if (right.frame != left.frame) {
                // 내장 좌표계는 둘뿐이라 점은 이미 목적 좌표계에 있다. 안내하는 변환은 점의 좌표계에서
                // 출발하므로 flip_xy가 자기 자신으로 가는 변환으로 거부하지 않는다.
                const std::string already = right.frame == left.target ?
                    "the point is already in " + frame_name(left.target) + ", so drop the transform, or " :
                    std::string{};
                fail(e.pos, "E_SPACE",
                     type_text(left) + " transforms points in " + frame_name(left.frame) +
                         " but the point is " + type_text(right) + "; " + already + "use `Affine::<" +
                         frame_name(right.frame) + "," + frame_name(left.frame) +
                         ">::flip_xy()` to convert it into " + frame_name(left.frame));
            }
            return record(e, point_type(left.target));
        }
        fail(e.pos, "E_TYPE",
             "an affine transform can only be applied as `transform * point`, not `" +
                 type_text(left) + " " + op + " " + type_text(right) + "`");
    }

    if (left.kind == Kind::Point || right.kind == Kind::Point) {
        if (left.kind == Kind::Point && right.kind == Kind::Point && left.frame != right.frame) {
            fail(e.pos, "E_SPACE",
                 "operator `" + op + "` mixes " + type_text(left) + " and " + type_text(right) +
                     "; points from different frames must be transformed explicitly" +
                     (left.frame.marker || right.frame.marker ? std::string{} : ", e.g. with Affine::<From,To>::flip_xy()"));
        }
        fail(e.pos, "E_TYPE",
             "operator `" + op + "` is not defined for " + type_text(left) + " and " +
                 type_text(right) + "; use `.distance()` or an Affine transform");
    }

    if (left.kind != Kind::Number || right.kind != Kind::Number) {
        fail(e.pos, "E_TYPE",
             "operator `" + op + "` requires f64 operands but got " + type_text(left) + " and " +
                 type_text(right) + (left.is_text() || right.is_text()
                                         ? "; build text with an f-string instead"
                                         : ""));
    }

    if ((op == "+" || op == "-") && (is_point_quantity(left) || is_point_quantity(right))) {
        return record(e, check_point_arithmetic(e, op, left, right));
    }

    // 단위가 완전히 상쇄되더라도 어느 한 피연산자가 양이면 결과는 양이다
    // (mg/mg는 단순한 f64가 아니라 f64[1]이다).
    const bool quantity = left.quantity || right.quantity;
    if (op == "+" || op == "-") {
        if (!(left.unit == right.unit)) {
            const std::string verb = op == "+" ? "add" : "subtract";
            const std::string advice = left.quantity ? unit_advice(left, right, e.pos)
                                                     : unit_advice(right, left, e.pos);
            fail(e.pos, "E_UNIT",
                 "cannot " + verb + " " + type_text(left) + " and " + type_text(right) + "; " +
                     advice);
        }
        return record(e, number_type(left.unit, quantity));
    }
    return record(e, number_type(combine_units(left.unit, right.unit, op == "/", e.pos),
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
    Type element = want ? *want : simple_type(Kind::Never);
    bool exits = false;
    bool earlier_integer_literals = true;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
        const Expr& arg = e.args[i];
        const Type* peer = element.kind == Kind::Never ? nullptr : &element;
        const Type t = check_element(arg, scope, peer);
        if (t.is_borrowed_value())
            fail(arg.pos, "E_BORROW", "an array cannot store a structure reference");
        if (t.kind == Kind::Never) {
            exits = true;
            continue;
        }
        if (element.kind == Kind::Never) {
            element = t;
        } else if (!want && earlier_integer_literals &&
                   element.kind == Kind::Number && t.kind == Kind::Int32 && !t.quantity) {
            // 뒤에 오는 i32는 앞선 i32 동료와 같은 문맥을 제공한다.
            for (std::size_t j = 0; j < i; ++j) {
                if (analysis_.exprs.at(&e.args[j]).type.kind == Kind::Number) {
                    retype_literal_expr(e.args[j], true, nullptr);
                }
            }
            element = t;
        } else {
            if (!want && is_protected(element) != is_protected(t)) {
                fail(arg.pos, "E_PHI", "all elements of an array must keep patient data protected");
            }
            require_assignable(element, t, arg.pos, "array element");
            element = join_types(element, t);
        }
        earlier_integer_literals = earlier_integer_literals && t.kind == Kind::Number &&
                                   is_retypable_integer_literal_tree(arg);
    }
    if (exits) return record(e, simple_type(Kind::Never));
    if (e.kind == Expr::Kind::Repeat && length > 1 && is_owned(element)) {
        fail(e.pos, "E_MOVE", "array repetition would copy move-only " + type_text(element));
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
    const Type receiver = target.kind == Expr::Kind::Name && shared_structure_place(target, scope)
        ? check_name(target, scope, true) : check_expr(target, scope);
    const Type index = check_expr(e.args[1], scope, true);
    require_value(receiver, e.args[0].pos, "indexing");
    const Type& recv_val = receiver.referent();
    const bool vector = recv_val.kind == Kind::Struct && recv_val.structure->vector_element;
    const bool slice = recv_val.kind == Kind::Slice;
    if (receiver.kind != Kind::Never && recv_val.kind != Kind::Array && !vector && !slice) {
        if (is_protected(receiver)) {
            fail(e.pos, "E_PHI",
                 "protected " + type_text(receiver) +
                     " cannot be indexed; patient data cannot be extracted or inspected");
        }
        fail(e.pos, "E_TYPE",
             "cannot index " + type_text(receiver) + "; only arrays `[T;N]`, `Vec<T>`, and slices can be indexed");
    }
    require_assignable(simple_type(Kind::Int32), index, e.args[1].pos,
                       vector ? "Vec index" : (slice ? "slice index" : "array index"));
    if (receiver.kind == Kind::Never || index.kind == Kind::Never) {
        return record(e, simple_type(Kind::Never));
    }
    // 배열과 같이 원소를 빌려 읽는다. 복사 가능한 원소만 값으로 꺼낼 수 있고, 이동 전용 원소의 이동은 이동 검사가 거부한다.
    return record(e, vector ? *recv_val.structure->vector_element : *recv_val.element);
}

Type Checker::check_cast(const Expr& e, const Scope& scope) {
    if (e.args.size() != 1 || !e.cast_type) {
        fail(e.pos, "E_TYPE", "malformed cast expression");
    }
    // `as i32`는 리터럴 산술에 정수 문맥을 제공하고,
    // 배열 대상은 배열 리터럴의 기대 타입 문맥이 된다.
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
    if (target.kind == Kind::Void) {
        fail(e.pos, "E_TYPE", "cannot cast to void");
    }
    require_value(source, e.args[0].pos, "a cast");
    if (source.kind == Kind::Never) return record(e, source);

    ExprInfo info;
    info.type = target;
    info.number = 1.0;

    if (is_protected(source)) {
        if (same_type(source, target)) {
            return record(e, std::move(info));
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
            return record(e, std::move(info));
        }
        fail(e.pos, "E_TYPE",
             "cannot cast " + type_text(source) + " to " + type_text(target));
    }
    if (source.kind == Kind::RangeValue || target.kind == Kind::RangeValue) {
        require_assignable(target, source, e.pos, "range type cast");
        return record(e, std::move(info));
    }
    if (source.kind == Kind::Float32 || target.kind == Kind::Float32) {
        // binary32의 유효 자릿수 24비트에는 i8, i16, u8, u16의 모든 값이 들어간다.
        if (target.kind == Kind::Float32 && !target.quantity &&
            (source.kind == Kind::Int8 || source.kind == Kind::Int16 ||
             source.kind == Kind::UInt8 || source.kind == Kind::UInt16))
            return record(e, std::move(info));
        if (source.kind == Kind::Float32 && (target.kind == Kind::Float32 || target.kind == Kind::Number)) {
            if (source.unit == target.unit && source.quantity == target.quantity)
                return record(e, std::move(info));
            if (target.kind == Kind::Float32 && !source.quantity)
                return record(e, std::move(info));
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
        return record(e, std::move(info));
    }
    if (is_i32_quantity(source) || is_i32_quantity(target)) {
        if (is_i32_quantity(source) && target.kind == Kind::Number && target.quantity && source.unit == target.unit)
            return record(e, std::move(info)); // i32의 모든 값이 같은 단위의 f64에 정확히 들어간다.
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
        return record(e, std::move(info));
    }
    if (source.kind == Kind::JobPriority || target.kind == Kind::JobPriority) {
        require_assignable(target, source, e.pos, "job priority cast");
        return record(e, std::move(info));
    }
    if (source.kind == Kind::RoundingMode || target.kind == Kind::RoundingMode) {
        require_assignable(target, source, e.pos, "rounding mode cast");
        return record(e, std::move(info));
    }
    if ((source.kind == Kind::Atomic) != (target.kind == Kind::Atomic)) {
        fail(e.pos, "E_TYPE",
             "cannot cast " + type_text(source) + " to " + type_text(target) +
                 "; AtomicI32 is opaque, use `AtomicI32::new(value)` and `.load()`");
    }

    if (is_terminology_code(source.kind) || is_terminology_code(target.kind)) {
        require_assignable(target, source, e.pos, "code cast");
        return record(e, std::move(info));
    }
    if (source.kind == Kind::Cell || target.kind == Kind::Cell) {
        require_assignable(target, source, e.pos, "Cell cast");
        return record(e, std::move(info));
    }
    if (source.kind == Kind::Slice || target.kind == Kind::Slice) {
        fail(e.pos, "E_TYPE", "cannot cast slice type `" + type_text(source) + "`");
    }
    if (source.kind == Kind::Range || target.kind == Kind::Range ||
        source.kind == Kind::Array || target.kind == Kind::Array ||
        source.referent().kind == Kind::Struct || target.referent().kind == Kind::Struct) {
        require_assignable(target, source, e.pos, "aggregate cast");
        info.type = join_types(target, source);
        return record(e, std::move(info));
    }

    if (source.kind == Kind::Int64 || target.kind == Kind::Int64) {
        if (target.kind == Kind::Int64 && widens_to_i64(source.kind))
            return record(e, std::move(info));
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }

    if (source.kind == Kind::Char || target.kind == Kind::Char) {
        if ((source.kind == Kind::Char &&
             (target.kind == Kind::Char || target.kind == Kind::UInt32 ||
              target.kind == Kind::UInt64 || target.kind == Kind::USize)) ||
            (source.kind == Kind::UInt8 && target.kind == Kind::Char))
            return record(e, std::move(info));
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }

    if (source.kind == Kind::Int8 || source.kind == Kind::Int16) {
        if (source.kind == target.kind ||
            (source.kind == Kind::Int8 && target.kind == Kind::Int16) ||
            target.kind == Kind::Int32 || target.kind == Kind::Number)
            return record(e, std::move(info));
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
                                 (target.kind == Kind::Int32 && source.kind != Kind::UInt32))))
            return record(e, std::move(info));
        if (unsigned_source && !is_unsigned_integer(target.kind) &&
            target.kind != Kind::Int32 && target.kind != Kind::Int16 && target.kind != Kind::Int8)
            fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target));
        fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target) +
             " without losing values");
    }

    if (target.kind == Kind::Int32) {
        if (source.kind == Kind::Int32) {
            return record(e, std::move(info)); // 항등 변환이다.
        }
        fail(e.pos, "E_TYPE",
             "cannot cast " + type_text(source) +
                 " to i32; only integer literals and i32 values can be used as i32, "
                 "f64 values and quantities are never narrowed");
    }
    if (source.kind == Kind::Int32) {
        if (target.kind == Kind::Number) {
            // 정확한 확장이다. 그다음 f64[unit]이 지정된 단위를 붙인다.
            return record(e, std::move(info));
        }
        fail(e.pos, "E_TYPE", "cannot cast i32 to " + type_text(target));
    }

    if (source.kind == Kind::Point && target.kind == Kind::Point) {
        if (source.frame != target.frame) {
            fail(e.pos, "E_SPACE",
                 "`as` cannot relabel " + type_text(source) + " as " + type_text(target) +
                     frame_change(source.frame, target.frame, "; transform it explicitly", " with "));
        }
        return record(e, std::move(info));
    }

    if (source.kind == Kind::Affine && target.kind == Kind::Affine) {
        if (!same_type(source, target)) {
            fail(e.pos, "E_SPACE",
                 "`as` cannot relabel " + type_text(source) + " as " + type_text(target) +
                     "; construct the intended transform directly");
        }
        return record(e, std::move(info));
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
        return record(e, std::move(info));
    }

    if (source.is_text() && target.is_text()) {
        require_text_representation(target, source, e.pos);
        info.type.text_loans = source.text_loans;
        if (info.type.kind == Kind::Text) {
            info.type.owned_text = info.type.text_loans.empty() && (source.is_owned_text() || target.is_owned_text());
        } else if (info.type.text_loans.empty() && (source.is_owned_text() || target.is_owned_text())) {
            info.type = owned_string_type();
        }
        return record(e, std::move(info));
    }
    if (source.kind == target.kind) {
        return record(e, std::move(info)); // str as String처럼 내부 타입 종류가 같은 변환이다.
    }

    fail(e.pos, "E_TYPE", "cannot cast " + type_text(source) + " to " + type_text(target));
}

} // namespace salus::engine_detail
