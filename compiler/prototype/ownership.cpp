#include "ownership.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace salus {
namespace {

using Path = std::vector<std::string>; // Field names below a variable; empty = the whole value.

bool is_prefix(const Path& a, const Path& b) {
    if (a.size() > b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return false;
    return true;
}

bool overlaps(const Path& a, const Path& b) { return is_prefix(a, b) || is_prefix(b, a); }

// Flow state: which paths of which bindings may have been moved on some path reaching here.
struct State {
    bool live = true;
    std::map<int, std::set<Path>> moved;
};

State merge(State a, const State& b) {
    if (!a.live) return b;
    if (!b.live) return a;
    for (const auto& [var, paths] : b.moved) {
        auto& into = a.moved[var];
        into.insert(paths.begin(), paths.end());
    }
    return a;
}

// A variable rooted chain of field projections, e.g. `x.a.b`.
struct Place {
    int var = -1; // -1 when the root name is not a local binding.
    std::string root;
    Path path;
    std::vector<const Expr*> receivers; // Receiver of each projection, root outward.
};

enum class Mode { Move, Borrow };

std::string describe(std::string_view root, const Path& path) {
    std::string s(root);
    for (const std::string& f : path) s += "." + f;
    return s;
}

[[noreturn]] void fail(Position pos, std::string message) {
    throw Diagnostic{pos, "E_MOVE", std::move(message)};
}

class MoveChecker {
public:
    explicit MoveChecker(const std::function<MoveFacts(const Expr&)>& facts) : facts_(facts) {}

    void run(const Function& fn) {
        scopes_.push_back({});
        std::vector<int> params;
        for (const Parameter& p : fn.params) params.push_back(declare(p.name, p.name == "self"));
        parameter_count_ = static_cast<int>(bindings_.size());

        const State initial = state_;
        block(fn.body);
        if (state_.live) record_return();

        // Contracts observe the function's resources; they may never move them.
        in_contract_ = true;
        for (int id : params) bindings_[id].borrowed = true;
        for (const Contract& c : fn.contracts) {
            if (c.kind == Contract::Kind::Pre) {
                state_ = initial;
            } else if (returned_) {
                state_ = *returned_;
            } else {
                state_ = State{};
                state_.live = false; // No normal return: the postcondition is never evaluated.
            }
            scopes_.push_back({});
            if (!c.binding.empty()) declare(c.binding, true);
            expr(c.predicate, Mode::Borrow);
            scopes_.pop_back();
        }
        scopes_.pop_back();
    }

    BindingMoves cell(const Statement& statement, const BindingMoves& before) {
        scopes_.emplace_back();
        for (const auto& [name, paths] : before) {
            const int id = declare(name, false);
            if (!paths.empty()) state_.moved.emplace(id, paths);
        }
        visit_statement(statement);
        BindingMoves after;
        for (const auto& [name, id] : scopes_.back()) after.emplace(name, std::move(state_.moved[id]));
        return after;
    }

private:
    const std::function<MoveFacts(const Expr&)>& facts_;
    struct Binding {
        std::string_view name;
        bool borrowed;
        bool reassigned = false;
    };
    std::vector<Binding> bindings_;
    std::vector<std::unordered_map<std::string, int>> scopes_;
    // A timeout can skip the body or cancel at a suspension with captured values moved.
    struct TimedFlow {
        int first_local;
        State possible;
    };
    std::vector<TimedFlow> timeouts_;
    std::vector<Place> indexed_; // Owned receivers that must survive evaluation of their index.
    struct LoopFlow {
        State exits{false, {}};
        State repeats{false, {}};
    };
    LoopFlow* loop_ = nullptr;
    State state_;
    std::optional<State> returned_; // Union over all normal returns.
    bool in_contract_ = false;
    int parameter_count_ = 0;
    int borrowed_until_ = 0; // Bindings already in scope at the start of an assert predicate.

    int declare(const std::string& name, bool borrowed_only) {
        int id = static_cast<int>(bindings_.size());
        bindings_.push_back({name, borrowed_only});
        scopes_.back().emplace(name, id);
        return id;
    }

    int lookup(const std::string& name) const {
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
            auto found = scope->find(name);
            if (found != scope->end()) return found->second;
        }
        return -1;
    }

    void record_return() {
        if (in_contract_ || !state_.live) return;
        if (!returned_) returned_.emplace();
        for (const auto& [id, paths] : state_.moved) {
            if (id >= parameter_count_) break;
            auto& moved = returned_->moved[id];
            moved.insert(paths.begin(), paths.end());
        }
    }

    void block(const std::vector<Statement>& body) {
        scopes_.push_back({});
        for (const Statement& s : body) {
            if (!state_.live) break; // The rest is unreachable.
            visit_statement(s);
        }
        for (const auto& entry : scopes_.back()) state_.moved.erase(entry.second);
        scopes_.pop_back();
    }

    void visit_statement(const Statement& s) {
        if (!s.values.empty()) expr(s.values[0], Mode::Move);
        if (s.kind == Statement::Kind::Let) {
            declare(s.name, false); // An initializer sees the outer binding.
        } else if (s.kind == Statement::Kind::LetElse) {
            if (s.values.size() == 2 && !facts_(s.values.front()).pattern_exhaustive) {
                State success = state_;
                expr(s.values[1], Mode::Move); // Record possible function returns on the failing path.
                state_ = std::move(success);
            }
            declare_pattern(s.patterns.front(), false);
        } else if (s.kind == Statement::Kind::Return) {
            record_return();
            state_.live = false;
        }
    }

    void expr(const Expr& e, Mode mode) {
        if (!state_.live) return;
        using K = Expr::Kind;
        switch (e.kind) {
        case K::Number:
        case K::String:
        case K::Boolean:
            return; // Plain literals: no ownership and no facts needed.
        case K::Name:
            if (e.text.find("::") != std::string::npos) break; // A checked unit variant constructs a fresh value.
            [[fallthrough]];
        case K::Field:
            projection(e, mode);
            break;
        case K::Index:
            if (mode == Mode::Move && facts_(e).owned)
                fail(e.pos, "cannot move a non-Copy element out of an indexed array; move the whole array instead");
            index(e);
            break;
        case K::Assign: {
            const Expr& target = e.args.front();
            if (e.text != "=") expr(target, Mode::Borrow);
            expr(e.args[1], Mode::Move);
            if (!state_.live) return;
            const Place place = *place_of(target);
            require_writable(place, target.pos);
            bindings_[place.var].reassigned = true;
            state_.moved.erase(place.var); // A complete new value restores every field.
            break;
        }
        case K::Format:
            for (const Expr& a : e.args) expr(a, Mode::Borrow);
            break;
        case K::Method:
            expr(e.args[0], Mode::Borrow);
            for (std::size_t i = 1; i < e.args.size(); ++i) expr(e.args[i], Mode::Move);
            if (e.text == "spawn" || e.text == "spawn_parallel") suspension();
            break;
        case K::Binary:
            if (is_short_circuit(e.text)) {
                conditional(e); // A move or return on the right only affects the taken path.
            } else {
                for (const Expr& arg : e.args) expr(arg, is_comparison(e.text) ? Mode::Borrow : Mode::Move);
            }
            break;
        case K::If:
            conditional(e);
            break;
        case K::While: case K::WhileLet:
            while_loop(e);
            break;
        case K::For:
            for_loop(e);
            break;
        case K::Break: case K::Continue: {
            State& edge = e.kind == K::Break ? loop_->exits : loop_->repeats;
            edge = merge(std::move(edge), state_);
            state_.live = false;
            return;
        }
        case K::Match: case K::IfLet: {
            expr(e.args.front(), Mode::Move);
            State completed{false, {}};
            for (const MatchArm& arm : e.arms) {
                if (e.kind == K::IfLet && &arm == &e.arms.back() && facts_(e.args.front()).pattern_exhaustive) break;
                State next = state_; // Pattern mismatch skips both guard and body.
                if (arm.guard) {
                    arm_expression(arm, e.args[*arm.guard], true);
                    next = merge(std::move(next), state_); // A false guard keeps its moves.
                }
                arm_expression(arm, e.args[arm.value], false);
                completed = merge(std::move(completed), state_);
                state_ = std::move(next);
            }
            state_ = std::move(completed);
            break;
        }
        case K::Block:
            block(e.body);
            break;
        case K::Await:
            expr(e.args[0], Mode::Move);
            suspension();
            break;
        case K::Scope:
            scope_body(e);
            break;
        case K::Timeout: {
            expr(e.args.front(), Mode::Move); // The deadline sees the enclosing bindings.
            if (!state_.live) return;
            timeouts_.push_back({static_cast<int>(bindings_.size()), state_});
            scope_body(e);
            state_ = merge(std::move(timeouts_.back().possible), state_);
            timeouts_.pop_back();
            break;
        }
        case K::Call:
            if (e.text == "assert") {
                const int previous = std::exchange(borrowed_until_, static_cast<int>(bindings_.size()));
                expr(e.args.front(), Mode::Borrow);
                borrowed_until_ = previous;
                break;
            }
            [[fallthrough]];
        case K::Unary:
        case K::Cast:
        case K::Range:
        case K::Array:
        case K::Repeat:
        case K::Construct:
            for (const Expr& a : e.args) expr(a, Mode::Move);
            break;
        }
        if (state_.live && facts_(e).diverges) state_.live = false;
    }

    void while_loop(const Expr& e) {
        const Expr& head = e.args.front();
        const bool patterned = e.kind == Expr::Kind::WhileLet;
        const bool constant = !patterned && head.kind == Expr::Kind::Boolean;
        const bool always = patterned ? facts_(head).pattern_exhaustive : constant && head.text == "true";
        analyze_loop(e, true, [&](LoopFlow& flow) {
            expr(head, Mode::Move);
            if (!always && state_.live) flow.exits = state_;
            if (!constant || always) {
                if (patterned) arm_expression(e.arms.front(), e.args.back(), false);
                else expr(e.args.back(), Mode::Move);
                if (state_.live) flow.repeats = merge(std::move(flow.repeats), state_);
            }
        });
    }

    void for_loop(const Expr& e) {
        const Expr& iterable = e.args.front();
        expr(iterable, Mode::Move);
        const auto length = facts_(iterable).iterations;
        if (!state_.live || length == 0) return;
        // A dynamic range may skip a body that restores a moved binding.
        const State skipped = length ? State{false, {}} : state_;
        analyze_loop(e, !length || *length > 1, [&](LoopFlow& flow) {
            arm_expression(e.arms.front(), e.args.back(), false);
            flow.repeats = merge(std::move(flow.repeats), state_);
            // Every normal or continue edge can be the end of the last iteration.
            flow.exits = merge(std::move(flow.exits), flow.repeats);
        });
        state_ = merge(std::move(state_), skipped);
    }

    template<class Step>
    void analyze_loop(const Expr& e, bool can_repeat, Step step) {
        State header = state_;
        const int first_local = static_cast<int>(bindings_.size());
        for (;;) {
            LoopFlow flow;
            LoopFlow* outer = std::exchange(loop_, &flow);
            state_ = header;
            step(flow);
            loop_ = outer;
            bindings_.resize(first_local);
            flow.repeats.moved.erase(flow.repeats.moved.lower_bound(first_local), flow.repeats.moved.end());
            flow.exits.moved.erase(flow.exits.moved.lower_bound(first_local), flow.exits.moved.end());
            State next = merge(header, flow.repeats);
            if (!can_repeat || next.moved == header.moved) {
                state_ = std::move(flow.exits);
                return;
            }
            // An untouched binding cannot recover before the next read. For a
            // var that is reassigned, recheck the head and all exits with the
            // additional moves that can arrive on a continue or normal back edge.
            for (const auto& [id, paths] : flow.repeats.moved) {
                if (bindings_[id].reassigned) continue;
                const auto before = header.moved.find(id);
                for (const Path& path : paths) {
                    if (before == header.moved.end() || !before->second.contains(path))
                        fail(e.pos, "loop may move '" + describe(bindings_[id].name, path) + "' more than once");
                }
            }
            header = std::move(next);
        }
    }

    void suspension() {
        if (!state_.live) return;
        for (auto& timeout : timeouts_) {
            for (const auto& [id, paths] : state_.moved) {
                if (id >= timeout.first_local) break;
                auto& captured = timeout.possible.moved[id];
                captured.insert(paths.begin(), paths.end());
            }
        }
    }

    void conditional(const Expr& e) {
        expr(e.args[0], Mode::Move);
        State before = state_;
        expr(e.args[1], Mode::Move);
        State taken = std::move(state_);
        state_ = std::move(before);
        if (e.args.size() > 2) expr(e.args[2], Mode::Move);
        state_ = merge(std::move(taken), state_);
    }

    void declare_pattern(const Pattern& pattern, bool borrowed) {
        if (pattern.kind == Pattern::Kind::Binding) declare(pattern.path, borrowed);
        for (const PatternField& f : pattern.fields)
            if (f.binder.name != "_") declare(f.binder.name, borrowed);
    }

    void arm_expression(const MatchArm& arm, const Expr& value, bool borrowed) {
        scopes_.emplace_back();
        declare_pattern(arm.patterns.front(), borrowed);
        expr(value, Mode::Move);
        for (const auto& [name, id] : scopes_.back()) state_.moved.erase(id);
        scopes_.pop_back();
    }

    void scope_body(const Expr& e) {
        scopes_.push_back({});
        declare(e.text, true); // The scope binder can only be borrowed.
        expr(e.args.back(), Mode::Move);
        scopes_.pop_back();
    }

    std::optional<Place> place_of(const Expr& e) const {
        if (e.kind == Expr::Kind::Name) return Place{lookup(e.text), e.text, {}, {}};
        if (e.kind != Expr::Kind::Field) return std::nullopt;
        auto p = place_of(e.args[0]);
        if (!p) return std::nullopt;
        p->receivers.push_back(&e.args[0]);
        p->path.push_back(e.text);
        return p;
    }

    void index(const Expr& e) {
        const Expr* receiver = &e.args.front();
        expr(*receiver, Mode::Borrow);
        std::optional<Place> held;
        if (facts_(*receiver).owned) {
            while (!(held = place_of(*receiver)) &&
                   (receiver->kind == Expr::Kind::Field || receiver->kind == Expr::Kind::Index))
                receiver = &receiver->args.front();
        }
        if (held) indexed_.push_back(*held);
        expr(e.args[1], Mode::Move);
        if (held) indexed_.pop_back();
    }

    void require_writable(const Place& place, Position pos) const {
        for (const Place& held : indexed_)
            if (held.var == place.var && overlaps(held.path, place.path))
                fail(pos, "cannot change '" + describe(place.root, place.path) +
                          "' while evaluating an index into its owned value");
    }

    void projection(const Expr& e, Mode mode) {
        const bool moving = mode == Mode::Move && facts_(e).owned;
        if (auto p = place_of(e)) {
            if (moving) move_place(*p, e);
            else use_place(*p, e);
            return;
        }
        // A field projected from a temporary or an indexed element.
        if (moving) {
            const Expr* cur = &e.args[0];
            while (true) {
                if (cur->kind == Expr::Kind::Index)
                    fail(e.pos, "cannot move field '" + e.text + "' out of an indexed array element");
                if (facts_(*cur).has_destructor)
                    fail(e.pos, "cannot move field '" + e.text + "' out of a value whose type has a destructor");
                if (cur->kind != Expr::Kind::Field) break;
                cur = &cur->args[0];
            }
        }
        expr(e.args[0], Mode::Borrow);
    }

    void use_place(const Place& p, const Expr& e) const {
        if (!state_.live || p.var < 0) return;
        auto it = state_.moved.find(p.var);
        if (it == state_.moved.end()) return;
        for (const Path& m : it->second) {
            if (!overlaps(m, p.path)) continue;
            if (m.size() > p.path.size())
                fail(e.pos, "use of partially moved value '" + describe(p.root, p.path) + "': field '" +
                                describe(p.root, m) + "' was moved");
            const Position moved_at = m.size() < p.receivers.size() ? p.receivers[m.size()]->pos : e.pos;
            fail(moved_at, "use of moved value '" + describe(p.root, m) + "'");
        }
    }

    void move_place(const Place& p, const Expr& e) {
        const std::string what = describe(p.root, p.path);
        if (p.var < 0 || p.var < borrowed_until_ || bindings_[p.var].borrowed)
            fail(e.pos, "cannot move '" + what + "': it is only borrowed here");
        for (const Expr* r : p.receivers)
            if (facts_(*r).has_destructor)
                fail(e.pos, "cannot move field '" + what + "' out of a value whose type has a destructor");
        require_writable(p, e.pos);
        use_place(p, e);
        state_.moved[p.var].insert(p.path);
    }
};

} // namespace

void check_moves(const Function& fn, const std::function<MoveFacts(const Expr&)>& facts) {
    MoveChecker(facts).run(fn);
}

BindingMoves check_cell_moves(const Statement& cell, const BindingMoves& before,
                              const std::function<MoveFacts(const Expr&)>& facts) {
    return MoveChecker(facts).cell(cell, before);
}

} // namespace salus
