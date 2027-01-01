#include "ownership_internal.hpp"

#include <algorithm>
#include <utility>

namespace salus::ownership_detail {

void CfgLiveness::build(const Function& fn, std::span<const Statement> body,
           const std::function<MoveFacts(const Expr&)>& facts,
           const MoveQueries& queries) {
    active_ = true;
    nodes_.clear();
    decl_var_.clear();
    stmt_node_.clear();
    expr_node_.clear();
    closure_captures_.clear();
    live_in_.clear();
    live_out_.clear();
    env_.clear();
    loops_.clear();
    next_var_ = 0;

    env_.emplace_back();
    for (const Parameter& p : fn.params) {
        (void)declare_var(&p, p.name);
    }
    const int entry = new_node();
    (void)build_block(body, entry, facts, queries);
    env_.pop_back();
    solve();
}


int CfgLiveness::var_of(const void* decl) const {
    const auto it = decl_var_.find(decl);
    return it == decl_var_.end() ? -1 : it->second;
}

int CfgLiveness::node_of(const Statement& s) const {
    const auto it = stmt_node_.find(&s);
    return it == stmt_node_.end() ? -1 : it->second;
}

int CfgLiveness::node_of(const Expr& e) const {
    const auto it = expr_node_.find(&e);
    return it == expr_node_.end() ? -1 : it->second;
}

bool CfgLiveness::is_live_in(int node, int var) const {
    return has_bit(live_in_, node, var);
}

bool CfgLiveness::is_live_out(int node, int var) const {
    return has_bit(live_out_, node, var);
}


int CfgLiveness::new_node() {
    nodes_.emplace_back();
    return static_cast<int>(nodes_.size()) - 1;
}

void CfgLiveness::add_edge(int from, int to) {
    if (from < 0 || to < 0) return;
    auto& s = nodes_[from].succ;
    if (std::ranges::find(s, to) == s.end()) s.push_back(to);
}

int CfgLiveness::declare_var(const void* key, const std::string& name) {
    const int id = next_var_++;
    decl_var_[key] = id;
    env_.back()[name] = id;
    return id;
}

int CfgLiveness::lookup_var(const std::string& name) const {
    for (auto it = env_.rbegin(); it != env_.rend(); ++it) {
        if (const auto f = it->find(name); f != it->end()) return f->second;
    }
    return -1;
}

void CfgLiveness::mark_use(int node, int var) {
    if (node < 0 || var < 0) return;
    std::unordered_set<int> visited;
    std::vector<int> stack{var};
    while (!stack.empty()) {
        const int v = stack.back();
        stack.pop_back();
        if (!visited.insert(v).second) continue;
        nodes_[node].use.push_back(v);
        if (const auto it = closure_captures_.find(v); it != closure_captures_.end()) {
            for (const int cap : it->second) stack.push_back(cap);
        }
    }
}

void CfgLiveness::mark_def(int node, int var) {
    if (node < 0 || var < 0) return;
    nodes_[node].def.push_back(var);
}

void CfgLiveness::declare_pattern_vars(const Pattern& pattern, int node, const MoveQueries& queries) {
    if (pattern.kind == Pattern::Kind::Binding &&
        !(pattern.contextual_none && queries.variant_pattern(pattern))) {
        mark_def(node, declare_var(&pattern, pattern.path));
    }
    for (const PatternField& f : pattern.fields) declare_pattern_vars(f.pattern, node, queries);
}

void CfgLiveness::collect_pattern_local_names(const Pattern& pattern, std::unordered_set<std::string>& locals) const {
    if (pattern.kind == Pattern::Kind::Binding && !pattern.contextual_none) {
        locals.insert(pattern.path);
    }
    for (const PatternField& f : pattern.fields) collect_pattern_local_names(f.pattern, locals);
}

void CfgLiveness::collect_closure_free_vars(const Expr& closure, const std::function<MoveFacts(const Expr&)>& facts,
                               std::vector<int>& out) const {
    std::unordered_set<int> seen;
    auto push_name = [&](const std::string& name) {
        if (const int v = lookup_var(name); v >= 0 && seen.insert(v).second) out.push_back(v);
    };
    if (const auto* caps = facts(closure).captures) {
        for (const auto& c : *caps) push_name(c.name);
        return;
    }
    std::vector<std::unordered_set<std::string>> scopes(1);
    for (const Parameter& p : closure.params) scopes.back().insert(p.name);
    auto is_local = [&](const std::string& name) {
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
            if (it->contains(name)) return true;
        }
        return false;
    };
    auto walk_stmt = [&](auto& self_stmt, const Statement& st, auto& self_expr) -> void {
        for (const Expr& v : st.values) self_expr(self_expr, v, self_stmt);
        if (st.kind == Statement::Kind::Let) {
            scopes.back().insert(st.name);
        } else if (st.kind == Statement::Kind::LetElse) {
            collect_pattern_local_names(st.patterns.front(), scopes.back());
        }
    };
    auto walk_expr = [&](auto& self_expr, const Expr& e, auto& self_stmt) -> void {
        using K = Expr::Kind;
        if (e.kind == K::Name) {
            if (e.text.find("::") == std::string::npos && !is_local(e.text)) {
                push_name(e.text);
            }
            return;
        }
        if (e.kind == K::Block) {
            scopes.emplace_back();
            for (const Statement& st : e.body) self_stmt(self_stmt, st, self_expr);
            scopes.pop_back();
            return;
        }
        if (e.kind == K::Closure || e.kind == K::MoveClosure || e.kind == K::AsyncMove) {
            scopes.emplace_back();
            for (const Parameter& p : e.params) scopes.back().insert(p.name);
            for (const Statement& st : e.body) self_stmt(self_stmt, st, self_expr);
            scopes.pop_back();
            return;
        }
        if (e.kind == K::Match || e.kind == K::IfLet) {
            if (!e.args.empty()) self_expr(self_expr, e.args.front(), self_stmt);
            for (const MatchArm& arm : e.arms) {
                scopes.emplace_back();
                collect_pattern_local_names(arm.patterns.front(), scopes.back());
                if (arm.guard) self_expr(self_expr, e.args[*arm.guard], self_stmt);
                self_expr(self_expr, e.args[arm.value], self_stmt);
                scopes.pop_back();
            }
            return;
        }
        if (e.kind == K::WhileLet) {
            self_expr(self_expr, e.args.front(), self_stmt);
            scopes.emplace_back();
            collect_pattern_local_names(e.arms.front().patterns.front(), scopes.back());
            self_expr(self_expr, e.args.back(), self_stmt);
            scopes.pop_back();
            return;
        }
        if (e.kind == K::For) {
            self_expr(self_expr, e.args.front(), self_stmt);
            scopes.emplace_back();
            collect_pattern_local_names(e.arms.front().patterns.front(), scopes.back());
            self_expr(self_expr, e.args.back(), self_stmt);
            scopes.pop_back();
            return;
        }
        if (e.kind == K::Scope || e.kind == K::Timeout) {
            if (e.kind == K::Timeout) self_expr(self_expr, e.args.front(), self_stmt);
            scopes.emplace_back();
            scopes.back().insert(e.text);
            self_expr(self_expr, e.args.back(), self_stmt);
            scopes.pop_back();
            return;
        }
        for (const Expr& a : e.args) self_expr(self_expr, a, self_stmt);
    };
    for (const Statement& st : closure.body) walk_stmt(walk_stmt, st, walk_expr);
}

int CfgLiveness::build_block(std::span<const Statement> body, int cur,
                const std::function<MoveFacts(const Expr&)>& facts,
                const MoveQueries& queries) {
    env_.emplace_back();
    for (const Statement& s : body) {
        if (cur < 0) break;
        cur = build_statement(s, cur, facts, queries);
    }
    env_.pop_back();
    return cur;
}

int CfgLiveness::build_statement(const Statement& s, int cur,
                    const std::function<MoveFacts(const Expr&)>& facts,
                    const MoveQueries& queries) {
    const int sn = new_node();
    add_edge(cur, sn);
    stmt_node_[&s] = sn;
    cur = sn;

    std::vector<int> let_closure_caps;
    bool record_let_closure = false;
    if (!s.values.empty()) {
        const Expr& v = s.values[0];
        if (s.kind == Statement::Kind::Let &&
            (v.kind == Expr::Kind::Closure || v.kind == Expr::Kind::MoveClosure ||
             v.kind == Expr::Kind::AsyncMove)) {
            record_let_closure = true;
            cur = build_expr(v, cur, facts, queries, &let_closure_caps);
        } else {
            cur = build_expr(v, cur, facts, queries);
        }
    }
    if (s.kind == Statement::Kind::Let) {
        const int target_node = cur >= 0 ? cur : sn;
        const int id = declare_var(&s, s.name);
        mark_def(target_node, id);
        if (record_let_closure && !let_closure_caps.empty()) {
            closure_captures_[id] = std::move(let_closure_caps);
        }
    } else if (s.kind == Statement::Kind::LetElse) {
        if (s.values.size() == 2 && !facts(s.values.front()).pattern_exhaustive && cur >= 0) {
            const int else_in = new_node();
            add_edge(cur, else_in);
            (void)build_expr(s.values[1], else_in, facts, queries);
        }
        if (cur >= 0) {
            const int after = new_node();
            add_edge(cur, after);
            declare_pattern_vars(s.patterns.front(), after, queries);
            cur = after;
        }
    } else if (s.kind == Statement::Kind::Return) {
        return -1;
    }
    if (cur >= 0 && !s.values.empty() && facts(s.values[0]).diverges) {
        return -1;
    }
    return cur;
}

int CfgLiveness::build_expr(const Expr& e, int cur,
               const std::function<MoveFacts(const Expr&)>& facts,
               const MoveQueries& queries,
               std::vector<int>* let_closure_caps) {
    if (cur < 0) return -1;
    using K = Expr::Kind;
    int out = cur;
    switch (e.kind) {
    case K::Number:
    case K::String:
    case K::Char:
    case K::CodeLiteral:
    case K::Unit:
    case K::ChainValue:
    case K::Boolean:
        break;
    case K::Name:
        if (e.text.find("::") == std::string::npos && !facts(e).constant_value &&
            !(e.text == "None" && facts(e).constructs_variant)) {
            mark_use(cur, lookup_var(e.text));
        }
        break;
    case K::Field:
        out = build_expr(e.args.front(), cur, facts, queries);
        break;
    case K::Index:
        out = build_expr(e.args[0], cur, facts, queries);
        if (out >= 0) out = build_expr(e.args[1], out, facts, queries);
        break;
    case K::Assign: {
        const Expr& target = e.args.front();
        if (target.kind == K::Index) {
            out = build_expr(target.args[0], out, facts, queries);
            if (out >= 0) out = build_expr(target.args[1], out, facts, queries);
        } else if (target.kind == K::Field) {
            out = build_expr(target.args.front(), out, facts, queries);
        } else if (target.kind == K::Unary && target.text == "*") {
            out = build_expr(target.args.front(), out, facts, queries);
        } else if (e.text != "=") {
            out = build_expr(target, out, facts, queries);
        }
        if (out >= 0) out = build_expr(e.args[1], out, facts, queries);
        if (out >= 0 && target.kind == K::Name && e.text == "=") {
            mark_def(out, lookup_var(target.text));
        }
        break;
    }
    case K::Binary:
        if (is_short_circuit(e.text)) {
            const int lhs_out = build_expr(e.args[0], cur, facts, queries);
            if (lhs_out < 0) return -1;
            const int rhs_in = new_node();
            add_edge(lhs_out, rhs_in);
            expr_node_[&e.args[1]] = rhs_in;
            const int rhs_out = build_expr(e.args[1], rhs_in, facts, queries);
            const int join = new_node();
            add_edge(lhs_out, join);
            if (rhs_out >= 0) add_edge(rhs_out, join);
            out = join;
            break;
        }
        for (const Expr& a : e.args) {
            if (out < 0) break;
            out = build_expr(a, out, facts, queries);
        }
        break;
    case K::Propagate:
        out = build_expr(e.args.front(), cur, facts, queries);
        break;
    case K::OptionalChain:
        if (facts(e).propagates_error) {
            out = build_expr(e.args.front(), cur, facts, queries);
            if (out >= 0) out = build_expr(e.args.back(), out, facts, queries);
        } else {
            const int lhs_out = build_expr(e.args[0], cur, facts, queries);
            if (lhs_out < 0) return -1;
            const int rhs_in = new_node();
            add_edge(lhs_out, rhs_in);
            expr_node_[&e.args[1]] = rhs_in;
            const int rhs_out = build_expr(e.args[1], rhs_in, facts, queries);
            const int join = new_node();
            add_edge(lhs_out, join);
            if (rhs_out >= 0) add_edge(rhs_out, join);
            out = join;
        }
        break;
    case K::Coalesce: {
        const int lhs_out = build_expr(e.args[0], cur, facts, queries);
        if (lhs_out < 0) return -1;
        const int rhs_in = new_node();
        add_edge(lhs_out, rhs_in);
        expr_node_[&e.args[1]] = rhs_in;
        const int rhs_out = build_expr(e.args[1], rhs_in, facts, queries);
        const int join = new_node();
        add_edge(lhs_out, join);
        if (rhs_out >= 0) add_edge(rhs_out, join);
        out = join;
        break;
    }
    case K::If: {
        const int head_out = build_expr(e.args[0], cur, facts, queries);
        if (head_out < 0) return -1;
        const int then_in = new_node();
        add_edge(head_out, then_in);
        expr_node_[&e.args[1]] = then_in;
        const int then_out = build_expr(e.args[1], then_in, facts, queries);
        int else_out = head_out;
        if (e.args.size() > 2) {
            const int else_in = new_node();
            add_edge(head_out, else_in);
            expr_node_[&e.args[2]] = else_in;
            else_out = build_expr(e.args[2], else_in, facts, queries);
        }
        if (then_out < 0 && else_out < 0) return -1;
        const int join = new_node();
        if (then_out >= 0) add_edge(then_out, join);
        if (else_out >= 0) add_edge(else_out, join);
        out = join;
        break;
    }
    case K::Match:
    case K::IfLet: {
        const int subj_out = build_expr(e.args.front(), cur, facts, queries);
        if (subj_out < 0) return -1;
        const int join = new_node();
        bool any_join = false;
        int prev_miss = subj_out;
        for (const MatchArm& arm : e.arms) {
            if (e.kind == K::IfLet && &arm == &e.arms.back() && facts(e.args.front()).pattern_exhaustive)
                break;
            env_.emplace_back();
            const int arm_entry = new_node();
            add_edge(prev_miss, arm_entry);
            declare_pattern_vars(arm.patterns.front(), arm_entry, queries);
            // 바인딩을 정의한 노드와 나눈다. 같은 노드에서는 뒤 노드에서 읽을 바인딩도 죽은 것으로 보인다.
            int arm_val_in = new_node();
            add_edge(arm_entry, arm_val_in);
            if (arm.guard) {
                const int guard_in = arm_val_in;
                expr_node_[&e.args[*arm.guard]] = guard_in;
                const int guard_out = build_expr(e.args[*arm.guard], guard_in, facts, queries);
                if (guard_out >= 0) {
                    prev_miss = guard_out;
                    arm_val_in = new_node();
                    add_edge(guard_out, arm_val_in);
                } else {
                    arm_val_in = -1;
                }
            }
            if (arm_val_in >= 0) {
                expr_node_[&e.args[arm.value]] = arm_val_in;
                const int val_out = build_expr(e.args[arm.value], arm_val_in, facts, queries);
                if (val_out >= 0) {
                    add_edge(val_out, join);
                    any_join = true;
                }
            }
            env_.pop_back();
        }
        if (!any_join) return -1;
        out = join;
        break;
    }
    case K::While:
    case K::WhileLet: {
        const Expr& head = e.args.front();
        const bool patterned = e.kind == K::WhileLet;
        const bool constant = !patterned && head.kind == Expr::Kind::Boolean;
        const bool always = patterned ? facts(head).pattern_exhaustive : constant && head.text == "true";
        const int head_entry = new_node();
        add_edge(cur, head_entry);
        expr_node_[&head] = head_entry;
        const int exit_node = new_node();
        // 조건식 안의 break와 continue도 이 루프의 것이다.
        loops_.push_back({head_entry, exit_node, false});
        const int head_out = build_expr(head, head_entry, facts, queries);
        const bool can_exit = !always && head_out >= 0;
        if (can_exit) add_edge(head_out, exit_node);
        if (head_out >= 0 && (!constant || always)) {
            env_.emplace_back();
            const int body_in = new_node();
            add_edge(head_out, body_in);
            if (patterned) declare_pattern_vars(e.arms.front().patterns.front(), body_in, queries);
            expr_node_[&e.args.back()] = body_in;
            const int body_out = build_expr(e.args.back(), body_in, facts, queries);
            if (body_out >= 0) add_edge(body_out, head_entry);
            env_.pop_back();
        }
        const bool broke = loops_.back().broke;
        loops_.pop_back();
        if (!can_exit && !broke) return -1;
        out = exit_node;
        break;
    }
    case K::Loop: {
        const int head = new_node();
        add_edge(cur, head);
        const int exit_node = new_node();
        loops_.push_back({head, exit_node, false});
        expr_node_[&e.args.front()] = head;
        const int body_out = build_expr(e.args.front(), head, facts, queries);
        if (body_out >= 0) add_edge(body_out, head);
        const bool broke = loops_.back().broke;
        loops_.pop_back();
        if (!broke) return -1;
        out = exit_node;
        break;
    }
    case K::For: {
        const int iter_out = build_expr(e.args.front(), cur, facts, queries);
        if (iter_out < 0) return -1;
        const auto length = facts(e.args.front()).iterations;
        if (length == 0) {
            out = iter_out;
            break;
        }
        const int head = new_node();
        add_edge(iter_out, head);
        const int exit_node = new_node();
        if (!length) add_edge(head, exit_node);
        // 본문의 정상 종료와 continue는 모두 반복의 끝이며, 마지막 반복이면 여기서 루프를 나간다.
        const int next = new_node();
        add_edge(next, head);
        add_edge(next, exit_node);
        loops_.push_back({next, exit_node, false});
        env_.emplace_back();
        declare_pattern_vars(e.arms.front().patterns.front(), head, queries);
        const int body_in = new_node();
        if (e.for_await) {
            const int susp = new_node();
            add_edge(head, susp);
            expr_node_[&e] = susp;
            add_edge(susp, body_in);
        } else {
            add_edge(head, body_in);
        }
        expr_node_[&e.args.back()] = body_in;
        const int body_out = build_expr(e.args.back(), body_in, facts, queries);
        if (body_out >= 0) add_edge(body_out, next);
        env_.pop_back();
        loops_.pop_back();
        out = exit_node;
        break;
    }
    case K::Break:
    case K::Continue: {
        if (!e.args.empty()) out = build_expr(e.args.front(), cur, facts, queries);
        if (!loops_.empty() && out >= 0) {
            if (e.kind == K::Break) {
                loops_.back().broke = true;
                add_edge(out, loops_.back().exit);
            } else {
                add_edge(out, loops_.back().head);
            }
        }
        return -1;
    }
    case K::Return:
        if (!e.args.empty()) (void)build_expr(e.args.front(), cur, facts, queries);
        return -1;
    case K::Block:
        out = build_block(e.body, cur, facts, queries);
        break;
    case K::Await: {
        const int op_out = build_expr(e.args[0], cur, facts, queries);
        if (op_out < 0) return -1;
        const int susp = new_node();
        add_edge(op_out, susp);
        expr_node_[&e] = susp;
        const int after = new_node();
        add_edge(susp, after);
        out = after;
        break;
    }
    case K::Method: {
        for (const Expr& a : e.args) {
            if (out < 0) break;
            out = build_expr(a, out, facts, queries);
        }
        if (out >= 0 && (e.text == "spawn" || e.text == "spawn_parallel")) {
            const int susp = new_node();
            add_edge(out, susp);
            expr_node_[&e] = susp;
            const int after = new_node();
            add_edge(susp, after);
            out = after;
        }
        break;
    }
    case K::Scope:
    case K::Timeout: {
        int entry_cur = cur;
        if (e.kind == K::Timeout) {
            entry_cur = build_expr(e.args.front(), cur, facts, queries);
            if (entry_cur < 0) return -1;
        }
        env_.emplace_back();
        const int scope_in = new_node();
        add_edge(entry_cur, scope_in);
        mark_def(scope_in, declare_var(&e, e.text));
        expr_node_[&e.args.back()] = scope_in;
        const int body_out = build_expr(e.args.back(), scope_in, facts, queries);
        env_.pop_back();
        if (e.kind == K::Timeout) {
            const int join = new_node();
            add_edge(entry_cur, join);
            if (body_out >= 0) add_edge(body_out, join);
            out = join;
        } else {
            out = body_out;
        }
        break;
    }
    case K::Closure:
    case K::MoveClosure:
    case K::AsyncMove: {
        std::vector<int> caps;
        collect_closure_free_vars(e, facts, caps);
        for (const int cap : caps) mark_use(cur, cap);
        if (let_closure_caps) *let_closure_caps = std::move(caps);
        break;
    }
    case K::Call:
        if (!e.indirect_call && !e.text.empty() && e.text.find("::") == std::string::npos) {
            if (const int v = lookup_var(e.text); v >= 0) mark_use(cur, v);
        }
        [[fallthrough]];
    case K::Format:
    case K::Unary:
    case K::Cast:
    case K::Range:
    case K::Array:
    case K::Repeat:
    case K::Tuple:
    case K::Construct:
        for (const Expr& a : e.args) {
            if (out < 0) break;
            out = build_expr(a, out, facts, queries);
        }
        break;
    }
    if (out >= 0 && facts(e).diverges) return -1;
    return out;
}

bool CfgLiveness::has_bit(const std::vector<std::vector<std::uint64_t>>& bits, int node, int var) {
    if (node < 0 || var < 0 || static_cast<std::size_t>(node) >= bits.size()) return false;
    const std::size_t word = static_cast<std::size_t>(var) / 64;
    if (word >= bits[node].size()) return false;
    return (bits[node][word] & (std::uint64_t{1} << (static_cast<std::size_t>(var) % 64))) != 0;
}

void CfgLiveness::solve() {
    const std::size_t n = nodes_.size();
    const std::size_t words = (static_cast<std::size_t>(next_var_) + 63) / 64;
    live_in_.assign(n, std::vector<std::uint64_t>(words, 0));
    live_out_.assign(n, std::vector<std::uint64_t>(words, 0));
    if (n == 0 || words == 0) return;

    std::vector<std::vector<std::uint64_t>> use_bits(n, std::vector<std::uint64_t>(words, 0));
    std::vector<std::vector<std::uint64_t>> def_bits(n, std::vector<std::uint64_t>(words, 0));
    for (std::size_t i = 0; i < n; ++i) {
        for (const int v : nodes_[i].use) {
            use_bits[i][static_cast<std::size_t>(v) / 64] |=
                std::uint64_t{1} << (static_cast<std::size_t>(v) % 64);
        }
        for (const int v : nodes_[i].def) {
            def_bits[i][static_cast<std::size_t>(v) / 64] |=
                std::uint64_t{1} << (static_cast<std::size_t>(v) % 64);
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (std::size_t idx = n; idx-- > 0;) {
            for (std::size_t w = 0; w < words; ++w) {
                std::uint64_t out_w = 0;
                for (const int s : nodes_[idx].succ) {
                    out_w |= live_in_[static_cast<std::size_t>(s)][w];
                }
                const std::uint64_t in_w = use_bits[idx][w] | (out_w & ~def_bits[idx][w]);
                if (out_w != live_out_[idx][w] || in_w != live_in_[idx][w]) {
                    live_out_[idx][w] = out_w;
                    live_in_[idx][w] = in_w;
                    changed = true;
                }
            }
        }
    }
}

} // namespace salus::ownership_detail
