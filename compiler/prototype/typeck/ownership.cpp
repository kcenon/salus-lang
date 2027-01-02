#include "ownership.hpp"
#include "ownership_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus {
namespace {

using Path = std::vector<std::string>; // 변수 아래의 필드 이름들이다. 비어 있으면 값 전체를 뜻한다.

// 빈 필드 경로는 변수 전체를 나타낸다. 변수를 통째로 이동하면 그 안의 어떤 필드 접근과도 경로가 겹친다.
bool is_prefix(const Path& a, const Path& b) {
    if (a.size() > b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return false;
    return true;
}

bool overlaps(const Path& a, const Path& b) { return is_prefix(a, b) || is_prefix(b, a); }

// 흐름 상태: 여기에 도달하는 어떤 경로에서 어떤 바인딩의 어떤 경로가 이동되었을 수 있는지를 나타낸다.
struct State {
    bool live = true;
    std::map<int, std::set<Path>> moved;
    // 여기에 도달하는 어떤 경로에서 아직 읽지 않았을 수 있는 검사 대상 var의 값이다.
    // 값마다 그 값을 넣은 대입식을 담고, 선언에서 넣은 값은 nullptr로 적는다.
    std::map<int, std::set<const Expr*>> unread;
    std::set<int> definitely_moved;
};

State merge(State a, const State& b) {
    if (!a.live) return b;
    if (!b.live) return a;
    for (const auto& [var, paths] : b.moved) {
        auto& into = a.moved[var];
        into.insert(paths.begin(), paths.end());
    }
    for (const auto& [var, writes] : b.unread) a.unread[var].insert(writes.begin(), writes.end());
    std::set<int> both_moved;
    for (int id : a.definitely_moved) {
        if (b.definitely_moved.contains(id)) both_moved.insert(id);
    }
    a.definitely_moved = std::move(both_moved);
    return a;
}

// 변수를 뿌리로 하는 필드 프로젝션 연쇄다(예: `x.a.b`).
struct Place {
    int var = -1; // 뿌리 이름이 지역 바인딩이 아니면 -1이다.
    std::string root;
    Path path;
    std::vector<const Expr*> receivers; // 각 프로젝션의 수신자를 뿌리에서 바깥쪽 순으로 담는다.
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

using ownership_detail::CfgLiveness;

class MoveChecker {
public:
    explicit MoveChecker(const MoveQueries& queries) : queries_(queries), facts_(queries.expression) {}

    void run(const Function& fn, std::optional<std::size_t> checked_prefix) {
        const auto is_tracked_return_ref = [](const TypeExpr& t) {
            return (t.kind == TypeExpr::Kind::Ref && !t.is_str_ref() && !t.is_shared_cell_ref() &&
                    !t.is_live_handle_borrow()) || t.is_slice();
        };
        returns_ref_ = is_tracked_return_ref(fn.result);
        returns_mut_ref_ = returns_ref_ && fn.result.is_mut;
        scopes_.push_back({});
        const std::span<const Statement> body(fn.body);
        const std::span<const Statement> active_body = checked_prefix ? body.first(*checked_prefix) : body;
        liveness_.build(fn, active_body, facts_, queries_);
        std::vector<int> params;
        for (std::size_t pi = 0; pi < fn.params.size(); ++pi) {
            const Parameter& p = fn.params[pi];
            const bool param_borrowed = (p.name == "self" && fn.name.starts_with('~')) ||
                p.type.is_live_handle_borrow() ||
                (p.type.kind == TypeExpr::Kind::Ref && !p.type.is_str_ref() && !p.type.is_shared_cell_ref()) ||
                p.type.is_slice();
            const int id = declare(p.name, param_borrowed, p.pos,
                                            (p.name == "self" && fn.mutable_receiver()) ||
                                            ((p.type.kind == TypeExpr::Kind::Ref ||
                                              p.type.kind == TypeExpr::Kind::Slice) && p.type.is_mut),
                                            liveness_.var_of(&p));
            if (queries_.param_holds_sync_guard && queries_.param_holds_sync_guard(fn, pi))
                bindings_[id].holds_sync_guard = true;
            params.push_back(id);
        }
        parameter_count_ = static_cast<int>(bindings_.size());

        const State initial = state_;
        // 앞 문장만 검사할 때는 뒤 문장의 읽기를 모른다. 재대입 검사도 선언 단위의 사용 검사처럼
        // 본문 전체를 검사한 뒤에만 판정해, 검사를 멈춘 오류보다 먼저 보고되지 않게 한다.
        check_unread_ = !checked_prefix;
        block(active_body);
        if (checked_prefix) return; // 완전한 반환 경로가 없으므로 계약은 판정하지 않는다.
        if (state_.live) record_return();

        // 계약은 함수의 자원을 관찰할 뿐이며 결코 이동시킬 수 없다.
        in_contract_ = true;
        for (int id : params) bindings_[id].borrowed = true;
        for (const Contract& c : fn.contracts) {
            if (c.kind == Contract::Kind::Pre) {
                state_ = initial;
            } else if (returned_) {
                state_ = *returned_;
            } else {
                state_ = State{};
                state_.live = false; // 정상 반환이 없다: 사후 조건은 결코 평가되지 않는다.
            }
            returns_ref_ = is_tracked_return_ref(fn.result);
            returns_mut_ref_ = returns_ref_ && fn.result.is_mut;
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
        for (const auto& [name, id] : scopes_.back().names) after.emplace(name, std::move(state_.moved[id]));
        return after;
    }

private:
    const MoveQueries& queries_;
    const std::function<MoveFacts(const Expr&)>& facts_;
    struct Scope {
        std::unordered_map<std::string, int> names;
        std::vector<int> loan_owners;
        struct LocalBorrow {
            int var;
            Path path;
            bool exclusive;
            int ref_var = -1;
            // 원래 소유자는 반환 수명 검사에, 중간 대여 경로는 지역 접근 충돌 검사에 쓴다.
            struct Parent {
                int var;
                Path path;
                bool exclusive;
            };
            std::vector<Parent> parents{};

            bool conflicts(const Place& place, bool writing) const {
                if ((writing || exclusive) && var == place.var && overlaps(path, place.path)) return true;
                for (const auto& parent : parents)
                    if ((writing || parent.exclusive) && parent.var == place.var &&
                        overlaps(parent.path, place.path)) return true;
                return false;
            }
        };
        std::vector<int> text_loan_owners;
        std::vector<LocalBorrow> local_borrows;
        std::vector<LocalBorrow> lock_loans;
    };
    struct Binding {
        std::string_view name;
        bool borrowed;
        bool reassigned = false;
        int loan_owner = -1; // 현재 함수의 어휘적 소유자 ID다. 참조 인자는 외부에 소유자가 있다.
        Position declared{};
        bool exclusive = false;
        bool holds_sync_guard = false;
        bool text_view = false; // 대여한 대상의 String 페이로드를 묶은 이름이나 그 이름을 옮겨 묶은 이름이다.
        int cfg_var = -1;
        MoveQueries::CheckedValue checked = MoveQueries::CheckedValue::None;
        std::vector<Scope::LocalBorrow> lock_loans{};
    };
    CfgLiveness liveness_;
    int current_cfg_node_ = -1;
    struct CfgNodeGuard {
        int& target;
        int prev;
        CfgNodeGuard(int& t, int next) : target(t), prev(t) {
            if (next >= 0) t = next;
        }
        ~CfgNodeGuard() { target = prev; }
    };
    std::vector<Binding> bindings_;
    bool is_borrow_live(const Scope::LocalBorrow& b, bool after_node = false) const {
        if (in_contract_ || !liveness_.active() || current_cfg_node_ < 0 || b.ref_var < 0) return true;
        if (static_cast<std::size_t>(b.ref_var) >= bindings_.size()) return true;
        const int cv = bindings_[b.ref_var].cfg_var;
        if (cv < 0) return true;
        return after_node ? liveness_.is_live_out(current_cfg_node_, cv)
                          : liveness_.is_live_in(current_cfg_node_, cv);
    }
    std::vector<Scope> scopes_;
    // 타임아웃은 본문을 건너뛰거나, 캡처된 값이 이동된 상태로 중단 지점에서 취소할 수 있다.
    struct TimedFlow {
        int first_local;
        State possible;
    };
    std::vector<TimedFlow> timeouts_;
    std::vector<Place> call_borrows_;
    std::vector<int> shared_call_loans_;
    struct StructureCallLoan {
        int var;
        Path path;
        bool may_suspend;
    };
    std::vector<StructureCallLoan> structure_call_loans_;
    struct ActiveTaskScope {
        int binder_var;
        int first_local;
        std::vector<StructureCallLoan> spawn_loans;
    };
    std::vector<ActiveTaskScope> task_scopes_;
    std::vector<Place> exclusive_receivers_;
    std::vector<Place> exclusive_call_loans_;
    std::vector<int> text_call_loans_;
    std::vector<Place> indexed_; // 자신의 인덱스를 평가하는 동안 살아남아야 하는 소유 수신자들이다.
    std::vector<Place> iterated_vectors_;
    struct LoopFlow {
        State exits{false, {}, {}, {}};
        State repeats{false, {}, {}, {}};
        int first_local = 0; // 이 반복문 본문에서 선언한 바인딩은 이 ID부터다.
        std::vector<Scope::LocalBorrow> break_borrows;
    };
    LoopFlow* loop_ = nullptr;
    std::unordered_map<const Expr*, std::vector<Scope::LocalBorrow>> expr_borrows_;
    std::unordered_map<const Expr*, std::vector<Scope::LocalBorrow>> expr_lock_loans_;
    std::vector<Scope::LocalBorrow> lock_call_loans_;
    int sync_guard_call_args_ = 0;
    State state_;
    std::optional<State> returned_; // 모든 정상 반환에 대한 합집합이다.
    bool in_contract_ = false;
    bool returns_ref_ = false;
    bool returns_mut_ref_ = false;
    bool check_unread_ = true; // 읽지 않은 Result·소유 퓨처의 재대입을 검사한다.
    int parameter_count_ = 0;
    int borrowed_until_ = 0; // assert 술어 시작 시점에 이미 스코프에 있는 바인딩들이다.

    int declare(const std::string& name, bool borrowed_only, Position declared = {}, bool exclusive = false,
                int cfg_var = -1) {
        int id = static_cast<int>(bindings_.size());
        bindings_.push_back({.name = name, .borrowed = borrowed_only, .declared = declared,
                             .exclusive = exclusive, .cfg_var = cfg_var});
        scopes_.back().names.emplace(name, id);
        return id;
    }

    int lookup(const std::string& name) const {
        for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
            auto found = scope->names.find(name);
            if (found != scope->names.end()) return found->second;
        }
        return -1;
    }

    // 타입 검사는 선언 위치로 대여 출처를 보존한다. 여기서 위치까지 맞춰야
    // 바깥 소유자를 가리는 안쪽의 동명 바인딩을 실제 소유자로 오인하지 않는다.
    void text_loan_owners(const MoveFacts& facts, std::vector<int>& owners) const {
        if (!facts.text_loans) return;
        for (const TextLoan& loan : *facts.text_loans) {
            if (loan.origin != TextLoan::Origin::Local) continue;
            for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
                const auto i = scope->names.find(loan.owner);
                if (i != scope->names.end() && bindings_.at(i->second).declared == loan.position) {
                    owners.push_back(i->second);
                    break;
                }
            }
        }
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

    void block(std::span<const Statement> body, const Expr* block_expr = nullptr) {
        const int block_first_local = static_cast<int>(bindings_.size());
        scopes_.push_back({});
        for (std::size_t i = 0; i < body.size(); ++i) {
            if (!state_.live) break; // 나머지는 도달할 수 없다.
            visit_statement(body[i]);
        }
        if (state_.live && block_expr && !body.empty() &&
            body.back().kind == Statement::Kind::Tail && !body.back().values.empty()) {
            const Expr& tail = body.back().values.front();
            if (is_tracked_ref(tail)) {
                const auto* tb = borrows_of(tail);
                if (!tb || tb->empty())
                    throw Diagnostic{tail.pos, "E_BORROW", "cannot determine borrow origin of reference returned from block"};
                reject_escaping_borrows(*tb, block_first_local, tail.pos, "block");
                expr_borrows_[block_expr] = *tb;
            }
            if (const auto* ll = lock_loans_of(tail)) {
                std::vector<Scope::LocalBorrow> outer_locks;
                append_lock_loans(outer_locks, *ll, block_first_local);
                if (!outer_locks.empty()) expr_lock_loans_[block_expr] = std::move(outer_locks);
            }
        }
        require_last_read();
        for (const auto& entry : scopes_.back().names) {
            state_.moved.erase(entry.second);
            state_.definitely_moved.erase(entry.second);
            state_.unread.erase(entry.second);
        }
        scopes_.pop_back();
    }

    static std::string_view checked_noun(MoveQueries::CheckedValue checked) {
        return checked == MoveQueries::CheckedValue::Result ? "Result" : "owned future";
    }

    static std::string_view checked_fix(MoveQueries::CheckedValue checked) {
        return checked == MoveQueries::CheckedValue::Result ? "handle it" : "await it";
    }

    // 스코프를 떠나는 경로에서 마지막으로 대입한 값을 읽지 않았으면 그 대입이 값을 버린 것이다.
    // 선언에서 넣은 값을 읽지 않은 경우는 선언 단위의 기존 검사가 진단한다.
    struct UnreadAssignment {
        const Expr* first = nullptr;
        int owner = -1;

        void consider(int id, const std::set<const Expr*>& writes) {
            for (const Expr* assignment : writes) {
                if (!assignment) continue;
                const Position& at = assignment->args.front().pos;
                if (!first || std::tie(at.line, at.column) < std::tie(first->args.front().pos.line,
                                                                       first->args.front().pos.column)) {
                    first = assignment;
                    owner = id;
                }
            }
        }
    };

    // 정상적으로 끝까지 흘러와 블록이 끝날 때, 그 블록에서 선언한 var를 판정한다.
    void require_last_read() const {
        if (!state_.live) return;
        UnreadAssignment unread;
        for (const auto& [name, id] : scopes_.back().names) {
            const auto found = state_.unread.find(id);
            if (found != state_.unread.end()) unread.consider(id, found->second);
        }
        report_unread(unread);
    }

    // `return`은 함수의 모든 var를, `break`·`continue`는 그 반복문 본문에서 선언한 var(ID가 floor 이상)를 떠난다.
    // `?` 전파와 패닉은 실패를 보고하며 끝나므로 여기서 판정하지 않는다.
    void require_read_on_exit(int floor) const {
        if (!state_.live) return;
        UnreadAssignment unread;
        for (auto it = state_.unread.lower_bound(floor); it != state_.unread.end(); ++it)
            unread.consider(it->first, it->second);
        report_unread(unread);
    }

    void report_unread(const UnreadAssignment& unread) const {
        if (!unread.first) return;
        const Expr* first = unread.first;
        const Binding& binding = bindings_.at(unread.owner);
        const std::string name(binding.name);
        throw Diagnostic{first->args.front().pos, "E_TYPE",
            "unused " + std::string(checked_noun(binding.checked)) + " assigned to `" + name + "`; " +
            std::string(checked_fix(binding.checked)) + " or discard it with `let _ = " + name + ";`"};
    }

    // 검사 대상 var에 새 값을 넣는다. 지금 값을 읽지 않은 경로가 하나라도 있으면 그 값을 덮어써 버리는 것이다.
    void overwrite(int var, const Expr& assignment) {
        const Binding& binding = bindings_.at(var);
        if (binding.checked == MoveQueries::CheckedValue::None) return;
        if (state_.unread.contains(var)) {
            const std::string name(binding.name);
            throw Diagnostic{assignment.args.front().pos, "E_TYPE",
                "unused " + std::string(checked_noun(binding.checked)) + " in `" + name +
                "` is overwritten; " + std::string(checked_fix(binding.checked)) +
                " or discard it with `let _ = " + name + ";` on every path before assigning"};
        }
        state_.unread[var] = {&assignment};
    }

    void read(int var) {
        if (state_.live && var >= 0) state_.unread.erase(var);
    }

    bool is_tracked_ref(const Expr& e) const {
        return facts_(e).is_borrowed() && !facts_(e).shared_cell_reference;
    }

    const std::vector<Scope::LocalBorrow>* borrows_of(const Expr& e) const {
        const auto it = expr_borrows_.find(&e);
        return it == expr_borrows_.end() ? nullptr : &it->second;
    }

    const std::vector<Scope::LocalBorrow>* lock_loans_of(const Expr& e) const {
        const auto it = expr_lock_loans_.find(&e);
        return it == expr_lock_loans_.end() ? nullptr : &it->second;
    }

    static void append_lock_loans(std::vector<Scope::LocalBorrow>& dst,
                                  const std::vector<Scope::LocalBorrow>& src,
                                  int max_var = -1) {
        for (const auto& loan : src) {
            if (max_var >= 0 && loan.var >= max_var) continue;
            Scope::LocalBorrow normalized = loan;
            normalized.exclusive = false;
            normalized.ref_var = -1;
            const bool dup = normalized.parents.empty() && std::ranges::any_of(dst, [&](const Scope::LocalBorrow& existing) {
                return existing.parents.empty() && existing.var == normalized.var && existing.path == normalized.path;
            });
            if (!dup) dst.push_back(std::move(normalized));
        }
    }

    void attach_lock_loans_to_var(int var, const std::vector<Scope::LocalBorrow>& loans) {
        if (var < 0 || static_cast<std::size_t>(var) >= bindings_.size() || loans.empty()) return;
        append_lock_loans(bindings_[var].lock_loans, loans);
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            const auto found = it->names.find(std::string(bindings_[var].name));
            if (found != it->names.end() && found->second == var) {
                append_lock_loans(it->lock_loans, loans);
                return;
            }
        }
    }

    void collect_arg_lock_origin(const Expr& arg, std::vector<Scope::LocalBorrow>& out) const {
        if (const auto* ll = lock_loans_of(arg)) append_lock_loans(out, *ll);
        if (const auto* bl = borrows_of(arg)) append_lock_loans(out, *bl);
        const Expr* proj = &arg;
        if (proj->kind == Expr::Kind::Unary && (proj->text == "&" || proj->text == "&mut"))
            proj = &proj->args.front();
        std::optional<Place> place;
        while (!(place = place_of(*proj)) &&
               (proj->kind == Expr::Kind::Field || proj->kind == Expr::Kind::Index))
            proj = &proj->args.front();
        if (place && place->var >= 0) {
            std::vector<Scope::LocalBorrow> resolved;
            resolve_place_borrows(*place, false, resolved);
            append_lock_loans(out, resolved);
        } else if (const auto* pl = borrows_of(*proj)) {
            append_lock_loans(out, *pl);
        }
    }

    bool all_err_patterns(const std::vector<Pattern>& patterns, const Expr* subject) const {
        if (!subject || !facts_(*subject).err_variant_lock_free || patterns.empty()) return false;
        return std::ranges::all_of(patterns, [&](const Pattern& p) {
            return (p.kind == Pattern::Kind::Variant && (p.path == "Err" || p.path == "Result::Err")) ||
                   (p.kind == Pattern::Kind::Binding && p.contextual_none && queries_.variant_pattern(p));
        });
    }

    static bool is_unconditional_ok_fallback_target(const std::vector<Pattern>& patterns) {
        auto is_unconditional = [](const Pattern& p) {
            return p.kind == Pattern::Kind::Binding || p.kind == Pattern::Kind::Wildcard;
        };
        return patterns.size() == 1 &&
               patterns.front().kind == Pattern::Kind::Variant &&
               (patterns.front().path == "Ok" || patterns.front().path == "Result::Ok") &&
               std::ranges::all_of(patterns.front().fields, [&](const PatternField& pf) {
                   return is_unconditional(pf.pattern);
               });
    }

    void resolve_place_borrows(const Place& place, bool exclusive,
                               std::vector<Scope::LocalBorrow>& out) const {
        bool found = false;
        for (const auto& scope : scopes_) {
            for (const auto& b : scope.local_borrows) {
                if (b.ref_var == place.var) {
                    auto loan = b;
                    loan.ref_var = -1;
                    loan.exclusive = b.exclusive || exclusive;
                    for (auto& parent : loan.parents)
                        parent.path.insert(parent.path.end(), place.path.begin(), place.path.end());
                    // &mut을 통해 잡은 공유 대여끼리는 같은 필드도 함께 읽을 수 있다.
                    if (b.exclusive) loan.parents.push_back({place.var, place.path, exclusive});
                    out.push_back(std::move(loan));
                    found = true;
                }
            }
        }
        if (!found) out.push_back({place.var, place.path, exclusive, -1});
    }

    void reject_escaping_borrows(const std::vector<Scope::LocalBorrow>& borrows, int min_local,
                                 Position pos, const char* context) const {
        for (const auto& b : borrows) {
            if (b.var >= min_local) {
                throw Diagnostic{pos, "E_BORROW",
                    std::string("cannot return reference borrowing local value '") +
                    std::string(bindings_.at(b.var).name) + "' from " + context};
            }
        }
    }

    void check_function_return_ref(const Expr& value) const {
        const auto* rb = borrows_of(value);
        if (!rb || rb->empty()) {
            throw Diagnostic{value.pos, "E_BORROW",
                "cannot determine borrow origin of returned reference"};
        }
        for (const auto& b : *rb) {
            if (b.var < 0) {
                throw Diagnostic{value.pos, "E_BORROW",
                    "cannot return slice from raw pointer without borrowed parameter origin"};
            }
            if (b.var >= parameter_count_ || !bindings_.at(b.var).borrowed) {
                throw Diagnostic{value.pos, "E_BORROW",
                    "cannot return reference borrowing local value '" +
                    std::string(bindings_.at(b.var).name) + "'"};
            }
            if (returns_mut_ref_ && !bindings_.at(b.var).exclusive) {
                throw Diagnostic{value.pos, "E_BORROW",
                    "cannot return mutable reference borrowing shared parameter '" +
                    std::string(bindings_.at(b.var).name) + "'"};
            }
        }
    }

    void visit_statement(const Statement& s) {
        const CfgNodeGuard stmt_guard(current_cfg_node_, liveness_.node_of(s));
        if (!s.values.empty()) {
            const bool borrow_return = returns_ref_ &&
                (s.kind == Statement::Kind::Return || s.kind == Statement::Kind::Tail);
            const bool borrow_ref_init = s.kind == Statement::Kind::Let &&
                is_tracked_ref(s.values[0]);
            expr(s.values[0], (borrow_return || borrow_ref_init) ? Mode::Borrow : Mode::Move);
            const bool function_exit_ref = returns_ref_ && state_.live &&
                (s.kind == Statement::Kind::Return ||
                 (s.kind == Statement::Kind::Tail && scopes_.size() == 2));
            if (function_exit_ref) {
                check_function_return_ref(s.values[0]);
            }
        }
        if (s.kind == Statement::Kind::Let) {
            const Expr& value = s.values.front();
            const bool local_struct_ref = value.kind == Expr::Kind::Unary &&
                                          (value.text == "&" || value.text == "&mut") &&
                                          !facts_(value).shared_cell_reference;
            const bool any_struct_ref = local_struct_ref || is_tracked_ref(value);
            const int owner = facts_(value).shared_cell_reference ? cell_loan_owner(value) : -1;
            std::vector<Scope::LocalBorrow> propagated;
            if (any_struct_ref && state_.live) {
                const auto* vb = borrows_of(value);
                if (!vb || vb->empty()) {
                    throw Diagnostic{value.pos, "E_BORROW",
                        "cannot determine borrow origin of reference binding '" + s.name + "'"};
                }
                propagated = *vb;
            }
            const int id = declare(s.name, any_struct_ref, s.pos,
                                     (local_struct_ref && value.text == "&mut") || facts_(value).is_exclusive_borrow(),
                                     liveness_.var_of(&s));
            bindings_[id].loan_owner = owner;
            if (s.name != "_") bindings_[id].holds_sync_guard = facts_(value).returns_sync_guard;
            for (auto& p : propagated) {
                p.ref_var = id;
                scopes_.back().local_borrows.push_back(std::move(p));
            }
            if (state_.live && s.name != "_") {
                if (const auto* ll = lock_loans_of(value)) {
                    append_lock_loans(bindings_[id].lock_loans, *ll);
                    append_lock_loans(scopes_.back().lock_loans, *ll);
                }
            }
            if (s.is_mutable && check_unread_ && queries_.checked_binding) {
                bindings_[id].checked = queries_.checked_binding(s);
                if (bindings_[id].checked != MoveQueries::CheckedValue::None) state_.unread[id] = {nullptr};
            }
            if (owner >= 0) scopes_.back().loan_owners.push_back(owner);
            text_loan_owners(facts_(value), scopes_.back().text_loan_owners);
            inherit_text_views(facts_(value), id);
        } else if (s.kind == Statement::Kind::LetElse) {
            if (s.values.size() == 2 && !facts_(s.values.front()).pattern_exhaustive) {
                State success = state_;
                expr(s.values[1], Mode::Move); // 실패 경로에서 가능한 함수 반환을 기록한다.
                state_ = std::move(success);
            }
            const int before_vars = static_cast<int>(bindings_.size());
            declare_pattern(s.patterns.front(), s.patterns.front(), is_tracked_ref(s.values.front()),
                            subject_loans(s.values.front()), subject_var(s.values.front()));
            if (state_.live && before_vars < static_cast<int>(bindings_.size()) &&
                !all_err_patterns(s.patterns, &s.values.front())) {
                if (const auto* ll = lock_loans_of(s.values.front())) {
                    append_lock_loans(scopes_.back().lock_loans, *ll);
                    for (int vid = before_vars; vid < static_cast<int>(bindings_.size()); ++vid) {
                        append_lock_loans(bindings_[vid].lock_loans, *ll);
                    }
                }
            }
            text_loan_owners(facts_(s.values.front()), scopes_.back().text_loan_owners);
        } else if (s.kind == Statement::Kind::Return) {
            require_read_on_exit(0);
            record_return();
            state_.live = false;
        }
    }

    void expr(const Expr& e, Mode mode) {
        if (!state_.live) return;
        const bool is_suspension_node = e.kind == Expr::Kind::Await ||
            (e.kind == Expr::Kind::Method && (e.text == "spawn" || e.text == "spawn_parallel")) ||
            e.kind == Expr::Kind::For;
        const CfgNodeGuard expr_guard(current_cfg_node_, is_suspension_node ? -1 : liveness_.node_of(e));
        using K = Expr::Kind;
        switch (e.kind) {
        case K::Number:
        case K::String:
        case K::Char:
        case K::CodeLiteral:
        case K::Unit:
        case K::ChainValue:
        case K::Boolean:
            return; // 일반 리터럴: 소유권도 사실 정보도 필요 없다.
        case K::Name:
            if (e.text.find("::") != std::string::npos || facts_(e).constant_value ||
                (e.text == "None" && facts_(e).constructs_variant)) break;
            projection(e, mode);
            if (const int src_id = lookup(e.text); src_id >= 0 && !bindings_[src_id].lock_loans.empty()) {
                expr_lock_loans_[&e] = bindings_[src_id].lock_loans;
            }
            if (is_tracked_ref(e)) {
                if (const int src_id = lookup(e.text); src_id >= 0) {
                    std::vector<Scope::LocalBorrow> out;
                    resolve_place_borrows(Place{src_id, e.text, {}, {}}, bindings_.at(src_id).exclusive, out);
                    expr_borrows_[&e] = std::move(out);
                }
            }
            break;
        case K::Field:
            projection(e, mode);
            if (is_tracked_ref(e)) {
                if (const auto* fb = borrows_of(e.args.front())) expr_borrows_[&e] = *fb;
            }
            break;
        case K::Index:
            if (mode == Mode::Move && facts_(e).owned) {
                const auto owner_facts = facts_(e.args.front());
                fail(e.pos, owner_facts.is_slice
                    ? "cannot move a non-Copy element out of an indexed slice"
                    : (owner_facts.iterations
                        ? "cannot move a non-Copy element out of an indexed array; move the whole array instead"
                        : "cannot move a non-Copy element out of an indexed Vec; take it out with `.remove(i)`"));
            }
            index(e);
            break;
        case K::Assign: {
            const Expr& target = e.args.front();
            if (target.kind == K::Unary && target.text == "*") {
                expr(target.args.front(), Mode::Borrow);
                const auto indexed_base = indexed_.size();
                const auto place = place_of(target);
                if (place) {
                    indexed_.push_back(*place);
                    hold_place_borrows(*place);
                }
                expr(e.args[1], Mode::Move);
                indexed_.resize(indexed_base);
                if (!state_.live) return;
                if (place) {
                    require_writable(*place, target.pos, true);
                    observe_parameter(*place, CaptureAccess::Mutate);
                }
                break;
            }
            const bool field_over_index = target.kind == K::Field && !place_of(target);
            if (target.kind == K::Index || field_over_index) {
                const Expr& recv = target.kind == K::Index ? target.args[0] : target.args.front();
                const Expr* base = &recv;
                std::optional<Place> place;
                while (!(place = place_of(*base)) && (base->kind == K::Field || base->kind == K::Index))
                    base = &base->args.front();
                const auto indexed_base = indexed_.size();
                if (place) indexed_.push_back(*place);
                const auto struct_base = structure_call_loans_.size();
                const auto excl_base = exclusive_call_loans_.size();
                expr(recv, Mode::Borrow);
                const auto hold_target_loans = [&](const Expr& src) {
                    if (const auto* loans = borrows_of(src)) {
                        for (const auto& loan : *loans) {
                            if (loan.var >= 0) {
                                structure_call_loans_.push_back({loan.var, loan.path, true});
                                if (loan.exclusive && (!place || loan.var != place->var)) {
                                    exclusive_call_loans_.push_back(
                                        Place{loan.var, std::string(bindings_.at(loan.var).name), loan.path, {}});
                                }
                            }
                            for (const auto& parent : loan.parents) {
                                if (parent.var < 0) continue;
                                structure_call_loans_.push_back({parent.var, parent.path, true});
                                if (parent.exclusive && (!place || parent.var != place->var)) {
                                    exclusive_call_loans_.push_back(
                                        Place{parent.var, std::string(bindings_.at(parent.var).name), parent.path, {}});
                                }
                            }
                        }
                    }
                };
                hold_target_loans(recv);
                if (base != &recv) hold_target_loans(*base);
                if (place) hold_place_borrows(*place);
                if (target.kind == K::Index) expr(target.args[1], Mode::Borrow);
                expr(e.args[1], Mode::Move);
                exclusive_call_loans_.resize(excl_base);
                structure_call_loans_.resize(struct_base);
                indexed_.resize(indexed_base);
                if (!state_.live) return;
                if (place) {
                    require_writable(*place, target.pos);
                    observe_parameter(*place, CaptureAccess::Mutate);
                }
                break;
            }
            if (e.text != "=") expr(target, Mode::Borrow);
            if (!state_.live) return;
            const Place place = *place_of(target);
            const bool field_target = !place.path.empty();
            const auto indexed_base = indexed_.size();
            if (field_target) {
                indexed_.push_back(place);
                hold_place_borrows(place);
            }
            expr(e.args[1], Mode::Move);
            indexed_.resize(indexed_base);
            if (!state_.live) return;
            require_writable(place, target.pos);
            observe_parameter(place, CaptureAccess::Mutate);
            if (const auto* ll = lock_loans_of(e.args[1])) {
                attach_lock_loans_to_var(place.var, *ll);
            }
            if (!place.path.empty()) break; // 배타 수신자 안의 필드는 이동으로 비울 수 없다.
            bindings_[place.var].reassigned = true;
            if (facts_(e.args[1]).returns_sync_guard) bindings_[place.var].holds_sync_guard = true;
            state_.moved.erase(place.var); // 완전한 새 값은 모든 필드를 복원한다.
            state_.definitely_moved.erase(place.var);
            overwrite(place.var, e);
            break;
        }
        case K::Format:
            text_operands(e, Mode::Borrow);
            break;
        case K::Method: {
            if (facts_(e).user_method) {
                call(e);
                break;
            }
            const auto method_facts = facts_(e);
            expr(e.args[0], method_facts.consumes_receiver ? Mode::Move : Mode::Borrow);
            const auto base = call_borrows_.size();
            const auto struct_base = structure_call_loans_.size();
            const auto lock_base = lock_call_loans_.size();
            const int guard_args_base = sync_guard_call_args_;
            if (const auto* ll = lock_loans_of(e.args[0])) {
                append_lock_loans(lock_call_loans_, *ll);
            }
            if (state_.live && method_facts.consumes_receiver && facts_(e.args[0]).returns_sync_guard)
                ++sync_guard_call_args_;
            if (method_facts.holds_receiver) {
                const Expr* recv_root = &e.args[0];
                std::optional<Place> receiver = place_of(*recv_root);
                while (!receiver &&
                       (recv_root->kind == K::Field || recv_root->kind == K::Index ||
                        (recv_root->kind == K::Unary && recv_root->text == "*"))) {
                    recv_root = &recv_root->args.front();
                    receiver = place_of(*recv_root);
                }
                if (receiver) {
                    const auto& binding = bindings_.at(receiver->var);
                    if (binding.borrowed && !binding.exclusive)
                        fail(e.pos, "cannot change '" + receiver->root + "': it is only borrowed here");
                    if (method_facts.writes_owned_receiver) {
                        require_writable(*receiver, e.pos);
                        observe_parameter(*receiver, CaptureAccess::Mutate);
                    }
                    call_borrows_.push_back(*receiver);
                }
            }
            hold_returned_borrows(e.args[0], false);
            const auto indexed_base = indexed_.size();
            for (const Expr* recv_cur = &e.args[0];;) {
                if (const auto p = place_of(*recv_cur)) {
                    hold_place_borrows(*p);
                    break;
                }
                if (recv_cur->kind != K::Field && recv_cur->kind != K::Index) break;
                recv_cur = &recv_cur->args.front();
            }
            for (std::size_t i = 1; i < e.args.size(); ++i) {
                const bool shared_structure = facts_(e.args[i]).is_borrowed();
                expr(e.args[i], shared_structure ? Mode::Borrow : Mode::Move);
                if (!state_.live) break;
                if (shared_structure) {
                    const Expr* projection = &e.args[i];
                    if (projection->kind == K::Unary) projection = &projection->args.front();
                    std::optional<Place> arg_place;
                    while (!(arg_place = place_of(*projection)) &&
                           (projection->kind == K::Field || projection->kind == K::Index)) {
                        projection = &projection->args.front();
                    }
                    if (arg_place) {
                        structure_call_loans_.push_back({arg_place->var, std::move(arg_place->path), false});
                    } else {
                        hold_returned_borrows(*projection, false);
                    }
                }
                if (!shared_structure && facts_(e.args[i]).returns_sync_guard) ++sync_guard_call_args_;
                if (const auto* ll = lock_loans_of(e.args[i])) {
                    append_lock_loans(lock_call_loans_, *ll);
                }
            }
            sync_guard_call_args_ = guard_args_base;
            indexed_.resize(indexed_base);
            call_borrows_.resize(base);
            structure_call_loans_.resize(struct_base);
            lock_call_loans_.resize(lock_base);
            if (state_.live && method_facts.acquires_lock_guard) {
                std::vector<Scope::LocalBorrow> origin;
                collect_arg_lock_origin(e.args[0], origin);
                if (!origin.empty()) expr_lock_loans_[&e] = std::move(origin);
            } else if (state_.live && method_facts.returns_sync_guard) {
                std::vector<Scope::LocalBorrow> ret_locks;
                for (const Expr& arg : e.args) {
                    if (const auto* ll = lock_loans_of(arg)) append_lock_loans(ret_locks, *ll);
                }
                if (!ret_locks.empty()) expr_lock_loans_[&e] = std::move(ret_locks);
            }
            if (state_.live && method_facts.writes_owned_receiver) {
                const Expr* recv_root = &e.args[0];
                std::optional<Place> receiver = place_of(*recv_root);
                while (!receiver &&
                       (recv_root->kind == K::Field || recv_root->kind == K::Index ||
                        (recv_root->kind == K::Unary && recv_root->text == "*"))) {
                    recv_root = &recv_root->args.front();
                    receiver = place_of(*recv_root);
                }
                if (receiver && receiver->var >= 0) {
                    for (std::size_t i = 1; i < e.args.size(); ++i) {
                        if (const auto* ll = lock_loans_of(e.args[i])) {
                            attach_lock_loans_to_var(receiver->var, *ll);
                        }
                    }
                }
            }
            if (state_.live && method_facts.scope_spawn && e.args.size() >= 2 && !task_scopes_.empty()) {
                const int binder_var = e.args[0].kind == K::Name ? lookup(e.args[0].text) : -1;
                ActiveTaskScope* target_ts = &task_scopes_.back();
                for (auto it = task_scopes_.rbegin(); it != task_scopes_.rend(); ++it) {
                    if (it->binder_var == binder_var) {
                        target_ts = &*it;
                        break;
                    }
                }
                const Expr& spawned_call = e.args[1];
                for (const Expr& arg : spawned_call.args) {
                    const auto arg_facts = facts_(arg);
                    const bool arg_is_text_ref = arg_facts.text_loans && !arg_facts.text_loans->empty();
                    if (!arg_facts.is_borrowed() && !arg_is_text_ref) continue;
                    std::vector<std::pair<int, Path>> origins;
                    auto record_origin = [&](int v, const Path& p) {
                        if (v < 0) return;
                        if (v >= target_ts->first_local) {
                            throw Diagnostic{arg.pos, "E_BORROW",
                                             "a child task cannot borrow '" +
                                                 std::string(bindings_.at(v).name) +
                                                 "' declared inside task::scope"};
                        }
                        origins.emplace_back(v, p);
                    };
                    if (const auto* eb = borrows_of(arg)) {
                        for (const auto& loan : *eb) {
                            record_origin(loan.var, loan.path);
                            for (const auto& parent : loan.parents) {
                                record_origin(parent.var, parent.path);
                            }
                        }
                    }
                    const Expr* projection = &arg;
                    while (projection->kind == K::Unary &&
                           (projection->text == "&" || projection->text == "*") &&
                           !projection->args.empty()) {
                        projection = &projection->args.front();
                    }
                    std::optional<Place> arg_place;
                    while (!(arg_place = place_of(*projection)) &&
                           (projection->kind == K::Field || projection->kind == K::Index) &&
                           !projection->args.empty()) {
                        projection = &projection->args.front();
                    }
                    if (arg_place) {
                        std::vector<Scope::LocalBorrow> resolved;
                        resolve_place_borrows(*arg_place, false, resolved);
                        if (!resolved.empty()) {
                            for (const auto& loan : resolved) {
                                record_origin(loan.var, loan.path);
                                for (const auto& parent : loan.parents) {
                                    record_origin(parent.var, parent.path);
                                }
                            }
                        } else {
                            record_origin(arg_place->var, arg_place->path);
                        }
                    }
                    if (arg_is_text_ref) {
                        std::vector<int> tvars;
                        text_loan_owners(arg_facts, tvars);
                        for (const int tv : tvars) {
                            record_origin(tv, {});
                        }
                        for (const TextLoan& tl : *arg_facts.text_loans) {
                            if (tl.origin == TextLoan::Origin::Parameter) {
                                record_origin(static_cast<int>(tl.index), {});
                            }
                        }
                    }
                    for (auto& [v, p] : origins) {
                        target_ts->spawn_loans.push_back({v, std::move(p), true});
                    }
                }
            }
            if (e.text == "spawn" || e.text == "spawn_parallel") {
                const CfgNodeGuard susp_guard(current_cfg_node_, liveness_.node_of(e));
                suspension(e.pos);
            }
            break;
        }
        case K::Binary:
            if (is_short_circuit(e.text)) {
                conditional(e); // 오른쪽의 이동이나 반환은 그 경로를 택한 경우에만 영향을 준다.
            } else if (facts_(e).compares_option) {
                compare_options(e);
            } else {
                text_operands(e, is_comparison(e.text) ? Mode::Borrow : Mode::Move);
            }
            break;
        case K::Propagate:
            expr(e.args.front(), Mode::Move);
            if (state_.live) {
                if (const auto* ll = lock_loans_of(e.args.front())) expr_lock_loans_[&e] = *ll;
                record_return(); // Err 간선이고, Ok 간선에서는 실행이 이어진다.
            }
            break;
        case K::OptionalChain:
            if (facts_(e).propagates_error) {
                expr(e.args.front(), Mode::Move);
                if (state_.live) record_return();
                const auto lock_base = lock_call_loans_.size();
                if (const auto* ll = lock_loans_of(e.args.front())) append_lock_loans(lock_call_loans_, *ll);
                expr(e.args.back(), Mode::Move);
                lock_call_loans_.resize(lock_base);
                if (state_.live) {
                    std::vector<Scope::LocalBorrow> merged;
                    if (const auto* fll = lock_loans_of(e.args.front())) append_lock_loans(merged, *fll);
                    if (const auto* bll = lock_loans_of(e.args.back())) append_lock_loans(merged, *bll);
                    if (!merged.empty()) expr_lock_loans_[&e] = std::move(merged);
                }
            } else {
                conditional(e);
            }
            break;
        case K::If: case K::Coalesce:
            conditional(e);
            if (state_.live) {
                std::vector<Scope::LocalBorrow> merged_locks;
                for (std::size_t idx = (e.kind == K::If ? 1 : 0); idx < e.args.size(); ++idx) {
                    if (const auto* ll = lock_loans_of(e.args[idx])) append_lock_loans(merged_locks, *ll);
                }
                if (!merged_locks.empty()) expr_lock_loans_[&e] = std::move(merged_locks);
            }
            if (e.kind == K::If && state_.live && is_tracked_ref(e)) {
                std::vector<Scope::LocalBorrow> merged;
                if (e.args.size() >= 2) {
                    if (const auto* tb = borrows_of(e.args[1]))
                        merged.insert(merged.end(), tb->begin(), tb->end());
                }
                if (e.args.size() >= 3) {
                    if (const auto* eb = borrows_of(e.args[2]))
                        merged.insert(merged.end(), eb->begin(), eb->end());
                }
                expr_borrows_[&e] = std::move(merged);
            }
            break;
        case K::While: case K::WhileLet:
            while_loop(e);
            break;
        case K::Loop:
            // 조건이 없으므로 break 간선으로만 빠져나간다.
            analyze_loop(e, true, [&](LoopFlow& flow) {
                expr(e.args.front(), Mode::Move);
                if (state_.live) flow.repeats = merge(std::move(flow.repeats), state_);
            });
            break;
        case K::For:
            for_loop(e);
            break;
        case K::Break: case K::Continue: {
            // `break 값`의 값은 반복문 밖으로 이동한다.
            if (!e.args.empty()) {
                expr(e.args.front(), Mode::Move);
                if (!state_.live) return;
                if (e.kind == K::Break && is_tracked_ref(e.args.front())) {
                    const auto* bb = borrows_of(e.args.front());
                    if (!bb || bb->empty())
                        throw Diagnostic{e.args.front().pos, "E_BORROW",
                            "cannot determine borrow origin of reference yielded by `break`"};
                    reject_escaping_borrows(*bb, loop_->first_local, e.args.front().pos, "loop");
                    loop_->break_borrows.insert(loop_->break_borrows.end(), bb->begin(), bb->end());
                }
            }
            require_read_on_exit(loop_->first_local);
            State& edge = e.kind == K::Break ? loop_->exits : loop_->repeats;
            edge = merge(std::move(edge), state_);
            state_.live = false;
            return;
        }
        case K::Return:
            if (!e.args.empty()) {
                expr(e.args.front(), returns_ref_ ? Mode::Borrow : Mode::Move);
                if (returns_ref_ && state_.live) check_function_return_ref(e.args.front());
            }
            require_read_on_exit(0);
            record_return();
            state_.live = false;
            return;
        case K::Match: case K::IfLet: {
            const bool shared = facts_(e.args.front()).is_borrowed();
            expr(e.args.front(), shared ? Mode::Borrow : Mode::Move);
            State completed{false, {}, {}, {}};
            std::vector<Scope::LocalBorrow> match_borrows;
            std::vector<Scope::LocalBorrow> match_locks;
            const bool ok_if_let_else_free = e.kind == K::IfLet && !e.arms.empty() &&
                facts_(e.args.front()).err_variant_lock_free &&
                is_unconditional_ok_fallback_target(e.arms.front().patterns);
            for (const MatchArm& arm : e.arms) {
                if (e.kind == K::IfLet && &arm == &e.arms.back() && facts_(e.args.front()).pattern_exhaustive) break;
                const bool skip_lock_loans = (&arm == &e.arms.back() && ok_if_let_else_free) ||
                                             all_err_patterns(arm.patterns, &e.args.front());
                State next = state_; // 패턴이 일치하지 않으면 가드와 본문을 모두 건너뛴다.
                if (arm.guard) {
                    arm_expression(arm, e.args[*arm.guard], true, &e.args.front(), skip_lock_loans, nullptr, true);
                    next = merge(std::move(next), state_); // 거짓인 가드는 그 이동을 유지한다.
                }
                arm_expression(arm, e.args[arm.value], shared, &e.args.front(), skip_lock_loans, &match_locks);
                if (state_.live && is_tracked_ref(e)) {
                    if (const auto* ab = borrows_of(e.args[arm.value]))
                        match_borrows.insert(match_borrows.end(), ab->begin(), ab->end());
                }
                completed = merge(std::move(completed), state_);
                state_ = std::move(next);
            }
            state_ = std::move(completed);
            if (state_.live && is_tracked_ref(e)) expr_borrows_[&e] = std::move(match_borrows);
            if (state_.live && !match_locks.empty()) expr_lock_loans_[&e] = std::move(match_locks);
            break;
        }
        case K::Block:
            block(e.body, &e);
            break;
        case K::Await: {
            expr(e.args[0], Mode::Move);
            const CfgNodeGuard susp_guard(current_cfg_node_, liveness_.node_of(e));
            suspension(e.pos);
            break;
        }
        case K::Scope:
            scope_body(e);
            break;
        case K::Timeout: {
            expr(e.args.front(), Mode::Move); // 기한은 둘러싼 바인딩을 본다.
            if (!state_.live) return;
            timeouts_.push_back({static_cast<int>(bindings_.size()), state_});
            scope_body(e);
            state_ = merge(std::move(timeouts_.back().possible), state_);
            timeouts_.pop_back();
            break;
        }
        case K::Closure:
            break;
        case K::MoveClosure:
        case K::AsyncMove: {
            std::vector<Scope::LocalBorrow> capture_locks;
            for (const auto& capture : *facts_(e).captures) {
                const Place source{lookup(capture.name), capture.name, {}, {}};
                if (source.var >= 0 && !bindings_[source.var].lock_loans.empty()) {
                    append_lock_loans(capture_locks, bindings_[source.var].lock_loans);
                }
                if (capture.owned) move_place(source, e);
                else use_place(source, e);
            }
            if (state_.live && !capture_locks.empty()) expr_lock_loans_[&e] = std::move(capture_locks);
            break;
        }
        case K::Call:
            if (facts_(e).assertion) {
                const int previous = std::exchange(borrowed_until_, static_cast<int>(bindings_.size()));
                expr(e.args.front(), Mode::Borrow);
                borrowed_until_ = previous;
                break;
            }
            call(e);
            break;
        case K::Unary:
            if (e.text == "*") {
                expr(e.args.front(), (mode == Mode::Move && facts_(e).box_deref_move) ? Mode::Move : Mode::Borrow);
                break;
            }
            if (e.text == "&" || e.text == "&mut") {
                const Expr& owner = e.args.front();
                const bool range_slice = owner.kind == K::Index && owner.args.size() == 2 &&
                                         owner.args[1].kind == K::Range;
                if (range_slice) {
                    index(owner, true);
                } else {
                    expr(owner, Mode::Borrow);
                }
                if (facts_(e).shared_cell_reference && bindings_.at(lookup(owner.text)).borrowed)
                    fail(owner.pos, "cannot take a shared Cell reference to '" + owner.text + "': it is only borrowed here");
                if (!facts_(e).shared_cell_reference) {
                    const Expr* target = range_slice ? &owner.args[0] : &owner;
                    std::optional<Place> place;
                    while (!(place = place_of(*target)) &&
                           (target->kind == K::Field || target->kind == K::Index)) {
                        target = &target->args.front();
                    }
                    if (place && place->var >= 0) {
                        for (const Scope& scope : scopes_) {
                            for (const auto& b : scope.local_borrows) {
                                if (is_borrow_live(b) && b.conflicts(*place, e.text == "&mut")) {
                                    throw Diagnostic{e.pos, "E_BORROW",
                                                     "cannot borrow '" + describe(place->root, place->path) +
                                                         "' while it is already borrowed"};
                                }
                            }
                        }
                        for (const Place& held : exclusive_call_loans_) {
                            if (held.var == place->var && overlaps(held.path, place->path)) {
                                throw Diagnostic{e.pos, "E_BORROW",
                                                 "cannot borrow '" + describe(place->root, place->path) +
                                                     "' while it is mutably borrowed in the same call"};
                            }
                        }
                        if (e.text == "&mut") {
                            require_writable(*place, e.pos, true);
                            observe_parameter(*place, CaptureAccess::Mutate);
                        }
                        std::vector<Scope::LocalBorrow> out;
                        resolve_place_borrows(*place, e.text == "&mut", out);
                        expr_borrows_[&e] = std::move(out);
                    } else if (const auto* ob = borrows_of(*target)) {
                        std::vector<Scope::LocalBorrow> out;
                        for (auto b : *ob) {
                            b.ref_var = -1;
                            if (e.text == "&mut") b.exclusive = true;
                            out.push_back(std::move(b));
                        }
                        expr_borrows_[&e] = std::move(out);
                    }
                }
                break;
            }
            [[fallthrough]];
        case K::Cast:
        case K::Range:
            for (const Expr& a : e.args) expr(a, Mode::Move);
            break;
        case K::Array:
        case K::Repeat:
        case K::Tuple: {
            const auto lock_base = lock_call_loans_.size();
            const int guard_args_base = sync_guard_call_args_;
            std::vector<Scope::LocalBorrow> agg_locks;
            for (const Expr& a : e.args) {
                expr(a, Mode::Move);
                if (state_.live && facts_(a).returns_sync_guard) ++sync_guard_call_args_;
                if (const auto* ll = lock_loans_of(a)) {
                    append_lock_loans(lock_call_loans_, *ll);
                    append_lock_loans(agg_locks, *ll);
                }
            }
            sync_guard_call_args_ = guard_args_base;
            lock_call_loans_.resize(lock_base);
            if (state_.live && !agg_locks.empty()) expr_lock_loans_[&e] = std::move(agg_locks);
            break;
        }
        case K::Construct:
            if (e.update_base) {
                struct_update(e);
            } else {
                const auto lock_base = lock_call_loans_.size();
                const int guard_args_base = sync_guard_call_args_;
                std::vector<Scope::LocalBorrow> struct_locks;
                for (const Expr& a : e.args) {
                    expr(a, Mode::Move);
                    if (state_.live && facts_(a).returns_sync_guard) ++sync_guard_call_args_;
                    if (const auto* ll = lock_loans_of(a)) {
                        append_lock_loans(lock_call_loans_, *ll);
                        append_lock_loans(struct_locks, *ll);
                    }
                }
                sync_guard_call_args_ = guard_args_base;
                lock_call_loans_.resize(lock_base);
                if (state_.live && !struct_locks.empty()) expr_lock_loans_[&e] = std::move(struct_locks);
            }
            break;
        }
        if (state_.live && facts_(e).diverges) state_.live = false;
        if (state_.live && is_tracked_ref(e) &&
            e.kind != K::Closure && e.kind != K::MoveClosure && e.kind != K::AsyncMove) {
            const auto* eb = borrows_of(e);
            if (!eb || eb->empty()) {
                throw Diagnostic{e.pos, "E_BORROW",
                    "cannot determine borrow origin of shared reference expression"};
            }
        }
    }

    int cell_loan_owner(const Expr& reference) const {
        if (reference.kind == Expr::Kind::Unary) return lookup(reference.args.front().text);
        return bindings_.at(lookup(reference.text)).loan_owner;
    }

    // 이름이 없는 수신자에도 반환 참조의 원래 소유자와 재대여 경로가 남아 있다.
    // 뒤 인자나 첨자를 평가할 때 그 경로로 쓰거나 이동할 수 없다.
    void hold_returned_borrows(const Expr& root, bool may_suspend) {
        if (const auto* loans = borrows_of(root)) {
            for (const auto& loan : *loans) {
                structure_call_loans_.push_back({loan.var, loan.path, may_suspend});
                for (const auto& parent : loan.parents)
                    structure_call_loans_.push_back({parent.var, parent.path, may_suspend});
            }
        }
    }

    // Hold non-self underlying local borrows resolved from a projected Place in
    // `indexed_` across later index, RHS, or method-argument evaluation so the
    // owning binding cannot be mutated or moved even when projection() did not
    // populate expr_borrows_ on intermediate reference nodes.
    void hold_place_borrows(const Place& place) {
        std::vector<Scope::LocalBorrow> loans;
        resolve_place_borrows(place, false, loans);
        for (const auto& loan : loans) {
            if (loan.var >= 0 && loan.var != place.var) {
                indexed_.push_back(Place{loan.var, std::string(bindings_.at(loan.var).name), loan.path, {}});
            }
            for (const auto& parent : loan.parents) {
                if (parent.var >= 0 && parent.var != place.var) {
                    indexed_.push_back(Place{parent.var, std::string(bindings_.at(parent.var).name), parent.path, {}});
                }
            }
        }
    }

    void call(const Expr& e) {
        const auto exclusive_base = call_borrows_.size();
        const auto shared_base = shared_call_loans_.size();
        const auto structure_base = structure_call_loans_.size();
        const auto receiver_base = exclusive_receivers_.size();
        const auto exclusive_loan_base = exclusive_call_loans_.size();
        const auto checked = facts_(e);
        const auto* borrowed = checked.borrowed_args;
        const auto* exclusive_structure_args = checked.exclusive_structure_args;
        const auto text_base = text_call_loans_.size();
        const auto lock_base = lock_call_loans_.size();
        const int guard_args_base = sync_guard_call_args_;
        std::optional<Place> closure;
        if (checked.closure_call != CaptureAccess::Read) {
            closure.emplace(lookup(e.text), e.text, std::vector<std::string>{}, std::vector<const Expr*>{});
            use_place(*closure, e);
            require_writable(*closure, e.pos, true);
            exclusive_receivers_.push_back(*closure);
        } else if (!e.indirect_call && !e.text.empty() && e.text.find("::") == std::string::npos) {
            if (const int fn_var = lookup(e.text); fn_var >= 0) {
                use_place(Place{fn_var, e.text, {}, {}}, e);
            }
        }
        for (std::size_t i = 0; i < e.args.size() && state_.live; ++i) {
            const Expr& argument = e.args[i];
            const bool exclusive = borrowed && !borrowed->empty() && borrowed->at(i);
            const bool exclusive_structure_arg =
                exclusive_structure_args && !exclusive_structure_args->empty() && exclusive_structure_args->at(i);
            const bool shared_structure = facts_(argument).is_borrowed();
            const bool receiver = i == 0 && checked.borrowed_receiver;
            const bool moved_arg = !(exclusive || shared_structure || receiver || checked.reads_text);
            expr(argument, moved_arg ? Mode::Move : Mode::Borrow);
            if (!state_.live) break;
            if (moved_arg && facts_(argument).returns_sync_guard) ++sync_guard_call_args_;
            if (const auto* ll = lock_loans_of(argument)) {
                append_lock_loans(lock_call_loans_, *ll);
            }
            if (receiver && checked.exclusive_receiver) {
                const Place place = *place_of(argument);
                require_writable(place, argument.pos, true);
                observe_parameter(place, CaptureAccess::Mutate);
                exclusive_receivers_.push_back(place);
            } else if (receiver || shared_structure) {
                const Expr* projection = &argument;
                if (projection->kind == Expr::Kind::Unary) projection = &projection->args.front();
                if (projection->kind == Expr::Kind::Index && projection->args.size() == 2 &&
                    projection->args[1].kind == Expr::Kind::Range) {
                    projection = &projection->args.front();
                }
                std::optional<Place> place;
                while (!(place = place_of(*projection)) &&
                       (projection->kind == Expr::Kind::Field || projection->kind == Expr::Kind::Index))
                    projection = &projection->args.front();
                const auto before_arg_struct = structure_call_loans_.size();
                const auto before_arg_excl = exclusive_call_loans_.size();
                const auto push_borrow_loans = [&](auto& dst, const Expr& src, bool check_structure_conflict) {
                    if (const auto* arg_borrows = borrows_of(src)) {
                        for (const auto& loan : *arg_borrows) {
                            auto check_loan = [&](int v, const Path& p) {
                                if (check_structure_conflict) {
                                    for (std::size_t idx = 0; idx < before_arg_struct; ++idx) {
                                        const auto& held = structure_call_loans_[idx];
                                        if (held.var == v && overlaps(held.path, p)) {
                                            throw Diagnostic{argument.pos, "E_BORROW",
                                                             "cannot borrow '" + std::string(bindings_.at(v).name) +
                                                                 "' while it is already borrowed in this call"};
                                        }
                                    }
                                    for (std::size_t idx = 0; idx < before_arg_excl; ++idx) {
                                        const auto& held = exclusive_call_loans_[idx];
                                        if (held.var == v && overlaps(held.path, p)) {
                                            throw Diagnostic{argument.pos, "E_BORROW",
                                                             "cannot borrow '" + std::string(bindings_.at(v).name) +
                                                                 "' while it is already mutably borrowed in this call"};
                                        }
                                    }
                                } else {
                                    for (std::size_t idx = 0; idx < before_arg_excl; ++idx) {
                                        const auto& held = exclusive_call_loans_[idx];
                                        if (held.var == v && overlaps(held.path, p)) {
                                            throw Diagnostic{argument.pos, "E_BORROW",
                                                             "cannot borrow '" + std::string(bindings_.at(v).name) +
                                                                 "' while it is mutably borrowed in this call"};
                                        }
                                    }
                                }
                                if constexpr (std::is_same_v<std::decay_t<decltype(dst)>, std::vector<Place>>) {
                                    dst.push_back(Place{v, std::string(bindings_.at(v).name), p, {}});
                                } else {
                                    dst.push_back({v, p, checked.awaited_async_call});
                                }
                            };
                            check_loan(loan.var, loan.path);
                            for (const auto& parent : loan.parents) check_loan(parent.var, parent.path);
                        }
                    }
                };
                // 직접 기다리는 비동기 호출(공유 수신자나 공유 구조체 인자)에서는 뒤 인자도
                // 같은 태스크에서 잠시 멈출 수 있다. 그동안 이 장소의 이동과 변경은 계속 막는다.
                if (exclusive_structure_arg) {
                    if (place) {
                        require_writable(*place, argument.pos, true);
                        observe_parameter(*place, CaptureAccess::Mutate);
                    }
                    push_borrow_loans(exclusive_call_loans_, argument, true);
                    if (place) {
                        for (std::size_t idx = 0; idx < before_arg_struct; ++idx) {
                            const auto& held = structure_call_loans_[idx];
                            if (held.var == place->var && overlaps(held.path, place->path)) {
                                throw Diagnostic{argument.pos, "E_BORROW",
                                                 "cannot borrow '" + describe(place->root, place->path) +
                                                     "' while it is already borrowed in this call"};
                            }
                        }
                        for (std::size_t idx = 0; idx < before_arg_excl; ++idx) {
                            const auto& held = exclusive_call_loans_[idx];
                            if (held.var == place->var && overlaps(held.path, place->path)) {
                                throw Diagnostic{argument.pos, "E_BORROW",
                                                 "cannot borrow '" + describe(place->root, place->path) +
                                                     "' while it is already mutably borrowed in this call"};
                            }
                        }
                        exclusive_call_loans_.push_back(*place);
                    }
                } else {
                    if (place && facts_(argument).forwards_mutable_borrow) {
                        require_writable(*place, argument.pos, true);
                        observe_parameter(*place, CaptureAccess::Mutate);
                    }
                    push_borrow_loans(structure_call_loans_, argument, false);
                    if (place) {
                        for (std::size_t idx = 0; idx < before_arg_excl; ++idx) {
                            const auto& held = exclusive_call_loans_[idx];
                            if (held.var == place->var && overlaps(held.path, place->path)) {
                                throw Diagnostic{argument.pos, "E_BORROW",
                                                 "cannot borrow '" + describe(place->root, place->path) +
                                                     "' while it is mutably borrowed in this call"};
                            }
                        }
                        structure_call_loans_.push_back({place->var, std::move(place->path), checked.awaited_async_call});
                    } else if (projection != &argument) {
                        hold_returned_borrows(*projection, checked.awaited_async_call);
                    }
                }
            }
            if (exclusive) {
                const Place place = *place_of(argument);
                for (const Place& held : call_borrows_)
                    if (held.var == place.var && overlaps(held.path, place.path))
                        fail(argument.pos, "cannot borrow '" + describe(place.root, place.path) +
                                           "' while it is already borrowed by this call");
                call_borrows_.push_back(place);
            }
            if (facts_(argument).shared_cell_reference) {
                const int owner = cell_loan_owner(argument);
                if (owner >= 0) shared_call_loans_.push_back(owner);
            }
            text_loan_owners(facts_(argument), text_call_loans_);
        }
        call_borrows_.resize(exclusive_base);
        shared_call_loans_.resize(shared_base);
        structure_call_loans_.resize(structure_base);
        exclusive_receivers_.resize(receiver_base);
        exclusive_call_loans_.resize(exclusive_loan_base);
        text_call_loans_.resize(text_base);
        lock_call_loans_.resize(lock_base);
        sync_guard_call_args_ = guard_args_base;
        if (closure && state_.live && checked.closure_call == CaptureAccess::Consume)
            move_place(*closure, e);
        if (state_.live && checked.returns_sync_guard) {
            std::vector<Scope::LocalBorrow> ret_locks;
            for (const Expr& arg : e.args) collect_arg_lock_origin(arg, ret_locks);
            if (!ret_locks.empty()) expr_lock_loans_[&e] = std::move(ret_locks);
        }
        if (state_.live && is_tracked_ref(e)) {
            std::vector<Scope::LocalBorrow> result_borrows;
            for (std::size_t i = 0; i < e.args.size(); ++i) {
                const Expr& arg = e.args[i];
                if (e.kind == Expr::Kind::Method && i == 0 && checked.borrowed_receiver) {
                    if (is_tracked_ref(arg)) {
                        const auto* ab = borrows_of(arg);
                        if (!ab || ab->empty())
                            throw Diagnostic{arg.pos, "E_BORROW",
                                "cannot determine borrow origin of method receiver"};
                        result_borrows.insert(result_borrows.end(), ab->begin(), ab->end());
                    } else {
                        const Expr* projection = &arg;
                        if (projection->kind == Expr::Kind::Unary &&
                            (projection->text == "&" || projection->text == "&mut")) {
                            projection = &projection->args.front();
                        }
                        std::optional<Place> place;
                        while (!(place = place_of(*projection)) &&
                               (projection->kind == Expr::Kind::Field || projection->kind == Expr::Kind::Index)) {
                            projection = &projection->args.front();
                        }
                        if (!place || place->var < 0) {
                            throw Diagnostic{arg.pos, "E_BORROW",
                                "cannot borrow temporary value to produce a returned reference; bind it to a local variable first"};
                        }
                        resolve_place_borrows(*place, checked.exclusive_receiver, result_borrows);
                    }
                    continue;
                }
                if ((arg.kind == Expr::Kind::Unary && (arg.text == "&" || arg.text == "&mut") &&
                     !facts_(arg).shared_cell_reference) ||
                    is_tracked_ref(arg)) {
                    const auto* ab = borrows_of(arg);
                    if (!ab || ab->empty())
                        throw Diagnostic{arg.pos, "E_BORROW",
                            "cannot determine borrow origin of reference argument"};
                    result_borrows.insert(result_borrows.end(), ab->begin(), ab->end());
                }
            }
            if (result_borrows.empty()) {
                if (checked.slice_from_raw_parts) {
                    result_borrows.push_back({-1, {}, checked.is_exclusive_borrow(), -1});
                } else {
                    throw Diagnostic{e.pos, "E_BORROW",
                        "cannot determine borrow origin of returned reference"};
                }
            }
            expr_borrows_[&e] = std::move(result_borrows);
        }
    }

    // 먼저 평가한 피연산자의 참조는 연산이 소비할 때까지 살아 있다. 뒤 피연산자를
    // 평가하는 동안 소유자의 이동을 막되, 중첩된 연산은 자기 대여만 정리한다.
    void text_operands(const Expr& e, Mode mode) {
        const auto base = text_call_loans_.size();
        for (const Expr& arg : e.args) {
            expr(arg, mode);
            if (!state_.live) break;
            text_loan_owners(facts_(arg), text_call_loans_);
        }
        text_call_loans_.resize(base);
    }

    void compare_options(const Expr& e) {
        const Expr& left = e.args.front();
        expr(left, Mode::Borrow);
        if (!state_.live) return;
        const auto base = structure_call_loans_.size();
        // 배열 원소의 인덱스를 다시 계산하지 않는다. 필요한 경우 배열 장소 전체를 대여한다.
        const Expr* projection = &left;
        auto place = place_of(*projection);
        while (!place && (projection->kind == Expr::Kind::Field || projection->kind == Expr::Kind::Index)) {
            projection = &projection->args.front();
            place = place_of(*projection);
        }
        if (place) structure_call_loans_.push_back({place->var, std::move(place->path), true});
        else hold_returned_borrows(*projection, true);
        expr(e.args.back(), Mode::Borrow);
        structure_call_loans_.resize(base);
    }

    void while_loop(const Expr& e) {
        const Expr& head = e.args.front();
        const bool patterned = e.kind == Expr::Kind::WhileLet;
        const bool constant = !patterned && head.kind == Expr::Kind::Boolean;
        const bool always = patterned ? facts_(head).pattern_exhaustive : constant && head.text == "true";
        analyze_loop(e, true, [&](LoopFlow& flow) {
            expr(head, Mode::Move);
            // 조건식 안의 break가 먼저 남긴 출구 상태와 합친다.
            if (!always && state_.live) flow.exits = merge(std::move(flow.exits), state_);
            if (!constant || always) {
                if (patterned) {
                    const bool skip_lock_loans = all_err_patterns(e.arms.front().patterns, &head);
                    arm_expression(e.arms.front(), e.args.back(), is_tracked_ref(head), &head, skip_lock_loans);
                } else {
                    expr(e.args.back(), Mode::Move);
                }
                if (state_.live) flow.repeats = merge(std::move(flow.repeats), state_);
            }
        });
    }

    // 반복문은 한 번도 실행되지 않을 수 있다. 가능한 종료 경로의 이동 상태를 합쳐 이후에 안전하게 쓸 수 있는 값만 남긴다.
    void for_loop(const Expr& e) {
        const Expr& iterable = e.args.front();
        const bool shared = facts_(iterable).is_borrowed();
        expr(iterable, shared ? Mode::Borrow : Mode::Move);
        const auto length = facts_(iterable).iterations;
        if (!state_.live || length == 0) return;
        const std::size_t iter_base = iterated_vectors_.size();
        if (shared) {
            const Expr* target = &iterable;
            while (target->kind == Expr::Kind::Unary && (target->text == "&" || target->text == "&mut") && !target->args.empty()) {
                target = &target->args.front();
            }
            if (target->kind == Expr::Kind::Index && target->args.size() == 2 && target->args[1].kind == Expr::Kind::Range) {
                target = &target->args.front();
            }
            std::optional<Place> place;
            while (!(place = place_of(*target)) &&
                   (target->kind == Expr::Kind::Field || target->kind == Expr::Kind::Index) && !target->args.empty()) {
                target = &target->args.front();
            }
            if (place) iterated_vectors_.push_back(*place);
            if (const auto* ib = borrows_of(iterable)) {
                for (const auto& loan : *ib) {
                    if (loan.var >= 0) {
                        iterated_vectors_.push_back(Place{loan.var, std::string(bindings_.at(loan.var).name), loan.path, {}});
                    }
                    for (const auto& parent : loan.parents) {
                        if (parent.var >= 0) {
                            iterated_vectors_.push_back(Place{parent.var, std::string(bindings_.at(parent.var).name), parent.path, {}});
                        }
                    }
                }
            }
        }
        // 동적 범위는 이동된 바인딩을 복원하는 본문을 건너뛸 수 있다.
        const State skipped = length ? State{false, {}, {}, {}} : state_;
        analyze_loop(e, !length || *length > 1, [&](LoopFlow& flow) {
            if (e.for_await) {
                const CfgNodeGuard susp_guard(current_cfg_node_, liveness_.node_of(e));
                suspension(*e.for_await);
            }
            arm_expression(e.arms.front(), e.args.back(), shared);
            flow.repeats = merge(std::move(flow.repeats), state_);
            // 모든 정상 간선이나 continue 간선은 마지막 반복의 끝이 될 수 있다.
            flow.exits = merge(std::move(flow.exits), flow.repeats);
        });
        iterated_vectors_.resize(iter_base);
        state_ = merge(std::move(state_), skipped);
    }

    template<class Step>
    void analyze_loop(const Expr& e, bool can_repeat, Step step) {
        State header = state_;
        const int first_local = static_cast<int>(bindings_.size());
        for (;;) {
            LoopFlow flow;
            flow.first_local = first_local;
            LoopFlow* outer = std::exchange(loop_, &flow);
            state_ = header;
            step(flow);
            loop_ = outer;
            bindings_.resize(first_local);
            flow.repeats.moved.erase(flow.repeats.moved.lower_bound(first_local), flow.repeats.moved.end());
            flow.exits.moved.erase(flow.exits.moved.lower_bound(first_local), flow.exits.moved.end());
            flow.repeats.definitely_moved.erase(flow.repeats.definitely_moved.lower_bound(first_local),
                                                flow.repeats.definitely_moved.end());
            flow.exits.definitely_moved.erase(flow.exits.definitely_moved.lower_bound(first_local),
                                              flow.exits.definitely_moved.end());
            flow.repeats.unread.erase(flow.repeats.unread.lower_bound(first_local), flow.repeats.unread.end());
            flow.exits.unread.erase(flow.exits.unread.lower_bound(first_local), flow.exits.unread.end());
            State next = merge(header, flow.repeats);
            if (!can_repeat || (next.moved == header.moved && next.unread == header.unread &&
                                next.definitely_moved == header.definitely_moved)) {
                state_ = std::move(flow.exits);
                if (e.kind == Expr::Kind::Loop && state_.live && is_tracked_ref(e)) {
                    expr_borrows_[&e] = std::move(flow.break_borrows);
                }
                return;
            }
            // 건드리지 않은 바인딩은 다음 읽기 전에 복구될 수 없다.
            // 재할당되는 var에 대해서는 continue 또는 정상 역방향 간선으로 도달할 수 있는
            // 추가 이동을 반영해 헤드와 모든 출구를 다시 검사한다.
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

    void suspension(Position pos) {
        if (!state_.live) return;
        if (!iterated_vectors_.empty())
            throw Diagnostic{pos, "E_BORROW", "a shared Vec iteration cannot live across a suspension"};
        if (!exclusive_receivers_.empty())
            throw Diagnostic{pos, "E_BORROW", "a mutable method receiver cannot live across a suspension"};
        if (!exclusive_call_loans_.empty())
            throw Diagnostic{pos, "E_BORROW", "a mutable call argument cannot live across a suspension"};
        if (std::ranges::any_of(scopes_, [&](const Scope& scope) {
                return std::ranges::any_of(scope.local_borrows,
                                           [&](const Scope::LocalBorrow& b) { return is_borrow_live(b, true); });
            }))
            throw Diagnostic{pos, "E_BORROW", "a borrowed reference cannot live across a suspension"};
        if (std::ranges::any_of(structure_call_loans_, [](const StructureCallLoan& loan) { return !loan.may_suspend; }))
            throw Diagnostic{pos, "E_BORROW", "a shared structure call argument cannot live across a suspension"};
        if (sync_guard_call_args_ > 0)
            throw Diagnostic{pos, "E_BORROW", "a lock guard cannot be held across a suspension point (.await/spawn)"};
        for (const Scope& scope : scopes_) {
            for (const auto& [name, id] : scope.names) {
                if (bindings_.at(id).holds_sync_guard && !state_.definitely_moved.contains(id)) {
                    throw Diagnostic{pos, "E_BORROW",
                                     "lock guard '" + name + "' cannot be held across a suspension point (.await/spawn)"};
                }
            }
        }
        for (auto& timeout : timeouts_) {
            for (const auto& [id, paths] : state_.moved) {
                if (id >= timeout.first_local) break;
                auto& captured = timeout.possible.moved[id];
                captured.insert(paths.begin(), paths.end());
            }
            // 취소되면 바깥 var에 넣고 아직 읽지 않은 값이 그대로 남는다.
            for (const auto& [id, writes] : state_.unread) {
                if (id >= timeout.first_local) break;
                timeout.possible.unread[id].insert(writes.begin(), writes.end());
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

    // 패턴의 대상이 참조이면 그 참조가 가리키는 장소의 대여다. 이름이나 `*r`이 대상일 때는
    // `let v = &r.field`처럼 공유로 다시 빌리고, 그 밖의 식은 식이 만든 대여를 그대로 쓴다.
    // 패턴이 묶은 String 대여가 대상이면 원래 소유자의 대여를 이어받는다.
    std::vector<Scope::LocalBorrow> subject_loans(const Expr& subject) const {
        std::vector<Scope::LocalBorrow> loans;
        if (!state_.live) return loans;
        if (!is_tracked_ref(subject)) return text_view_loans(facts_(subject));
        if (const auto place = place_of(subject)) resolve_place_borrows(*place, false, loans);
        else if (const auto* borrows = borrows_of(subject)) loans = *borrows;
        return loans;
    }

    // 대상이 이름과 필드로 적은 장소이면 그 뿌리 변수다. 이때만 대여 경로가 대상의 자리와 정확히 같다.
    int subject_var(const Expr& subject) const {
        const bool address = subject.kind == Expr::Kind::Unary && (subject.text == "&" || subject.text == "&mut");
        const auto place = place_of(address ? subject.args.front() : subject);
        return place ? place->var : -1;
    }

    // 패턴이 묶은 String 대여에서 나온 값이 계속 빌리는 원래 소유자의 대여다.
    std::vector<Scope::LocalBorrow> text_view_loans(const MoveFacts& facts) const {
        std::vector<int> owners;
        text_loan_owners(facts, owners);
        std::vector<Scope::LocalBorrow> loans;
        for (const int owner : owners) {
            if (!bindings_.at(owner).text_view) continue;
            for (const Scope& scope : scopes_)
                std::ranges::copy_if(scope.local_borrows, std::back_inserter(loans),
                                     [&](const Scope::LocalBorrow& b) { return b.ref_var == owner; });
        }
        return loans;
    }

    // 그 값을 `let`으로 옮겨 묶으면 원래 소유자의 대여도 새 이름을 따라간다.
    void inherit_text_views(const MoveFacts& facts, int id) {
        for (auto& loan : text_view_loans(facts)) {
            bindings_[id].text_view = true;
            loan.ref_var = id;
            scopes_.back().local_borrows.push_back(std::move(loan));
        }
    }

    // loans는 대여한 대상의 대여다. 대상 안을 가리키는 바인딩마다 같은 자리를 빌린 `let`처럼 등록한다.
    void declare_pattern(const Pattern& root, const Pattern& pattern, bool borrowed,
                         const std::vector<Scope::LocalBorrow>& loans = {}, int exact_var = -1) {
        if (pattern.kind == Pattern::Kind::Binding &&
            !(pattern.contextual_none && queries_.variant_pattern(pattern))) {
            const int id = declare(pattern.path, borrowed, pattern.pos, false, liveness_.var_of(&pattern));
            if (queries_.pattern_binding_holds_sync_guard &&
                queries_.pattern_binding_holds_sync_guard(root, pattern.path))
                bindings_[id].holds_sync_guard = true;
            using View = MoveQueries::PatternView;
            const View view = loans.empty() || !queries_.pattern_view ? View{} : queries_.pattern_view(root, pattern.path);
            bindings_[id].text_view = view.kind == View::Kind::Text;
            if (view.kind != View::Kind::Value) {
                for (auto loan : loans) {
                    // 대상이 소유자의 장소 자체이면 `&t`의 튜플 자리도 `let v = &t.0`처럼 그 필드만 빌린다.
                    // 대상이 `&mut` 참조이면 `let v = &r.0`처럼 그 참조를 거친 경로도 같은 자리로 좁힌다.
                    const auto narrow = [&](Path& path) { path.insert(path.end(), view.slots.begin(), view.slots.end()); };
                    if (exact_var == loan.var) narrow(loan.path);
                    if (exact_var >= 0) for (auto& parent : loan.parents) narrow(parent.path);
                    loan.ref_var = id;
                    scopes_.back().local_borrows.push_back(std::move(loan));
                }
            }
        }
        for (const PatternField& f : pattern.fields) declare_pattern(root, f.pattern, borrowed, loans, exact_var);
    }

    // 머리 식이 운반하는 대여는 패턴의 분기 스코프까지 유지한다. 예를 들어
    // 패턴으로 꺼낸 문자열을 쓰는 몸체에서 그 원래 소유자를 이동할 수 없다.
    void arm_expression(const MatchArm& arm, const Expr& value, bool borrowed, const Expr* subject = nullptr,
                        bool skip_lock_loans = false, std::vector<Scope::LocalBorrow>* out_lock_loans = nullptr,
                        bool guard = false) {
        const int arm_first_local = static_cast<int>(bindings_.size());
        scopes_.emplace_back();
        if (subject) text_loan_owners(facts_(*subject), scopes_.back().text_loan_owners);
        const auto loans = subject ? subject_loans(*subject) : std::vector<Scope::LocalBorrow>{};
        declare_pattern(arm.patterns.front(), arm.patterns.front(), borrowed, loans,
                        subject ? subject_var(*subject) : -1);
        if (guard) {
            // 가드 뒤에는 같은 대상에서 바인딩을 다시 꺼내거나 다음 arm을 검사하므로 대상의 대여가 살아 있다.
            for (const auto& loan : loans) {
                scopes_.back().local_borrows.push_back(loan);
                scopes_.back().local_borrows.back().ref_var = -1;
            }
        }
        if (subject && !skip_lock_loans) {
            if (const auto* ll = lock_loans_of(*subject)) {
                append_lock_loans(scopes_.back().lock_loans, *ll);
                for (int vid = arm_first_local; vid < static_cast<int>(bindings_.size()); ++vid) {
                    append_lock_loans(bindings_[vid].lock_loans, *ll);
                }
            }
        }
        expr(value, Mode::Move);
        if (state_.live && out_lock_loans) {
            if (const auto* vll = lock_loans_of(value)) {
                append_lock_loans(*out_lock_loans, *vll, arm_first_local);
            }
        }
        if (state_.live && is_tracked_ref(value)) {
            const auto* vb = borrows_of(value);
            if (!vb || vb->empty())
                throw Diagnostic{value.pos, "E_BORROW",
                    "cannot determine borrow origin of reference returned from match arm"};
            std::vector<Scope::LocalBorrow> resolved;
            for (const auto& b : *vb) {
                if (b.var >= arm_first_local) {
                    // 대상 안을 가리키는 바인딩은 대상의 대여로 풀린다. 남는 것은 사본이나 소유한 바인딩이다.
                    throw Diagnostic{value.pos, "E_BORROW",
                        "cannot return reference borrowing local value '" +
                        std::string(bindings_.at(b.var).name) + "' from match arm"};
                }
                resolved.push_back(b);
            }
            expr_borrows_[&value] = std::move(resolved);
        }
        for (const auto& [name, id] : scopes_.back().names) {
            state_.moved.erase(id);
            state_.definitely_moved.erase(id);
        }
        scopes_.pop_back();
    }

    void scope_body(const Expr& e) {
        const int outer_watermark = static_cast<int>(bindings_.size());
        scopes_.push_back({});
        const int binder_var = declare(e.text, true, e.pos, false, liveness_.var_of(&e)); // 스코프 바인더는 빌릴 수만 있다.
        task_scopes_.push_back({binder_var, outer_watermark, {}});
        expr(e.args.back(), Mode::Move);
        task_scopes_.pop_back();
        scopes_.pop_back();
    }

    // 이름과 필드 접근만 장소로 인정하며, path는 변수에 가까운 필드부터 쌓인다.
    std::optional<Place> place_of(const Expr& e) const {
        if (e.kind == Expr::Kind::Name) {
            if (facts_(e).constant_value) return std::nullopt;
            return Place{lookup(e.text), e.text, {}, {}};
        }
        if (e.kind == Expr::Kind::Unary && e.text == "*") {
            auto p = place_of(e.args[0]);
            if (p) p->receivers.push_back(&e.args[0]);
            return p;
        }
        if (e.kind != Expr::Kind::Field) return std::nullopt;
        auto p = place_of(e.args[0]);
        if (!p) return std::nullopt;
        p->receivers.push_back(&e.args[0]);
        p->path.push_back(field_key(e.text));
        return p;
    }

    void index(const Expr& e, bool hold_any_place = false) {
        const Expr* receiver = &e.args.front();
        expr(*receiver, Mode::Borrow);
        const auto base = structure_call_loans_.size();
        const auto indexed_base = indexed_.size();
        std::optional<Place> held;
        bool hold_place = hold_any_place;
        const Expr* cur = receiver;
        for (;;) {
            hold_returned_borrows(*cur, true);
            hold_place = hold_place || facts_(*cur).owned;
            if (const auto p = place_of(*cur)) {
                hold_place_borrows(*p);
                if (!held) held = p;
            }
            if (cur->kind != Expr::Kind::Field && cur->kind != Expr::Kind::Index) break;
            cur = &cur->args.front();
        }
        if (!hold_place) held.reset();
        if (held) indexed_.push_back(*held);
        expr(e.args[1], Mode::Move);
        indexed_.resize(indexed_base);
        structure_call_loans_.resize(base);
    }

    void require_writable(const Place& place, Position pos, bool exclusive_borrow = false) const {
        require_receiver_access(place, pos);
        const auto conflict = [&](std::string message) {
            throw Diagnostic{pos, exclusive_borrow ? "E_BORROW" : "E_MOVE", std::move(message)};
        };
        for (const Place& held : iterated_vectors_)
            if (held.var == place.var && overlaps(held.path, place.path))
                throw Diagnostic{pos, "E_BORROW", "cannot move or change '" + describe(place.root, place.path) +
                                    "' while it is borrowed for iteration"};
        for (const auto& held : exclusive_call_loans_)
            if (held.var == place.var && overlaps(held.path, place.path))
                conflict("cannot move or change '" + describe(place.root, place.path) + "' while a mutable reference is live");
        for (const auto& held : structure_call_loans_)
            if (held.var == place.var && overlaps(held.path, place.path))
                conflict("cannot move or change '" + describe(place.root, place.path) + "' while a shared structure reference is live");
        for (const auto& ts : task_scopes_) {
            for (const auto& held : ts.spawn_loans) {
                if (held.var == place.var && overlaps(held.path, place.path)) {
                    throw Diagnostic{pos, "E_BORROW",
                                     "cannot move or change '" + describe(place.root, place.path) +
                                         "' while it is borrowed by a child task in task::scope"};
                }
            }
        }
        const auto holds_text = [&](const auto& owners) {
            return std::ranges::find(owners, place.var) != owners.end();
        };
        if (holds_text(text_call_loans_) || std::ranges::any_of(scopes_, [&](const Scope& scope) {
                return holds_text(scope.text_loan_owners);
            })) {
            throw Diagnostic{pos, "E_BORROW", "cannot change '" + place.root + "' while a shared string reference is live"};
        }
        for (const Scope& scope : scopes_) {
            for (const auto& b : scope.local_borrows) {
                if (is_borrow_live(b) && b.conflicts(place, true)) {
                    throw Diagnostic{pos, "E_BORROW",
                                     "cannot move or change '" + describe(place.root, place.path) +
                                         "' while it is borrowed"};
                }
            }
            for (const auto& b : scope.lock_loans) {
                if (b.conflicts(place, true)) {
                    throw Diagnostic{pos, "E_BORROW",
                                     "cannot move or change '" + describe(place.root, place.path) +
                                         "' while a lock guard borrows it"};
                }
            }
        }
        for (const auto& b : lock_call_loans_) {
            if (b.conflicts(place, true)) {
                throw Diagnostic{pos, "E_BORROW",
                                 "cannot move or change '" + describe(place.root, place.path) +
                                     "' while a lock guard borrows it"};
            }
        }
        const auto loan_error = [&] {
            conflict("cannot change '" + place.root + "' while a shared Cell reference is live");
        };
        for (const auto& scope : scopes_)
            for (const int owner : scope.loan_owners)
                if (owner == place.var) loan_error();
        for (const int owner : shared_call_loans_)
            if (owner == place.var) loan_error();
        for (const Place& held : call_borrows_)
            if (held.var == place.var && overlaps(held.path, place.path))
                conflict("cannot change '" + describe(place.root, place.path) + "' while it is borrowed by this call");
        for (const Place& held : indexed_)
            if (held.var == place.var && overlaps(held.path, place.path))
                conflict("cannot change '" + describe(place.root, place.path) + "' while evaluating an index into its owned value");
    }

    void projection(const Expr& e, Mode mode) {
        const bool moving = mode == Mode::Move && facts_(e).owned;
        if (auto p = place_of(e)) {
            if (moving) move_place(*p, e);
            else use_place(*p, e);
            return;
        }
        // 임시 값이나 인덱싱된 요소에서 프로젝션한 필드다.
        if (moving) require_movable_projection(e.args.front(), e.text, e.pos);
        expr(e.args[0], Mode::Borrow);
    }

    void require_movable_projection(const Expr& receiver, std::string_view field, Position pos) const {
        const Expr* cur = &receiver;
        while (true) {
            if (is_tracked_ref(*cur))
                fail(pos, "cannot move field '" + std::string(field) + "' out of a borrowed structure");
            if (facts_(*cur).is_box)
                fail(pos, "cannot move field '" + std::string(field) + "' out of Box; unbox with `*` first");
            if (cur->kind == Expr::Kind::Index)
                fail(pos, "cannot move field '" + std::string(field) + "' out of an indexed " +
                              (facts_(cur->args.front()).is_slice ? "slice" :
                               (facts_(cur->args.front()).iterations ? "array" : "Vec")) + " element");
            if (facts_(*cur).has_destructor)
                fail(pos, "cannot move field '" + std::string(field) + "' out of a value whose type has a destructor");
            if (cur->kind != Expr::Kind::Field && !(cur->kind == Expr::Kind::Unary && cur->text == "*")) break;
            cur = &cur->args.front();
        }
    }

    void struct_update(const Expr& e) {
        const auto lock_base = lock_call_loans_.size();
        const int guard_args_base = sync_guard_call_args_;
        std::vector<Scope::LocalBorrow> update_locks;
        for (std::size_t i = 0; i < e.fields.size(); ++i) {
            expr(e.args[i], Mode::Move);
            if (state_.live && facts_(e.args[i]).returns_sync_guard) ++sync_guard_call_args_;
            if (const auto* ll = lock_loans_of(e.args[i])) {
                append_lock_loans(lock_call_loans_, *ll);
                append_lock_loans(update_locks, *ll);
            }
        }
        sync_guard_call_args_ = guard_args_base;
        lock_call_loans_.resize(lock_base);
        if (!state_.live) return;
        const Expr& base = e.args.back();
        auto place = place_of(base);
        if (!place) expr(base, Mode::Borrow);
        if (!state_.live) return;
        const auto inherited = queries_.update_fields(e);
        if (place) {
            if (inherited.empty()) use_place(*place, base, false);
            place->receivers.push_back(&base);
            for (const auto& field : inherited) {
                place->path.emplace_back(field.name);
                if (field.owned) move_place(*place, base);
                else use_place(*place, base);
                place->path.pop_back();
            }
        } else {
            for (const auto& field : inherited)
                if (field.owned) require_movable_projection(base, field.name, base.pos);
        }
        if (const auto* bll = lock_loans_of(base)) append_lock_loans(update_locks, *bll);
        if (!update_locks.empty()) expr_lock_loans_[&e] = std::move(update_locks);
    }

    void use_place(const Place& p, const Expr& e, bool check_children = true) {
        if (!state_.live || p.var < 0) return;
        read(p.var);
        require_receiver_access(p, e.pos);
        auto it = state_.moved.find(p.var);
        if (it == state_.moved.end()) return;
        for (const Path& m : it->second) {
            if (!overlaps(m, p.path)) continue;
            if (!check_children && m.size() > p.path.size()) continue;
            if (m.size() > p.path.size())
                fail(e.pos, "use of partially moved value '" + describe(p.root, p.path) + "': field '" +
                                describe(p.root, m) + "' was moved");
            const Position moved_at = m.size() < p.receivers.size() ? p.receivers[m.size()]->pos : e.pos;
            fail(moved_at, "use of moved value '" + describe(p.root, m) + "'");
        }
    }

    void require_receiver_access(const Place& place, Position pos) const {
        for (const Place& held : exclusive_receivers_)
            if (held.var == place.var && overlaps(held.path, place.path))
                throw Diagnostic{pos, "E_BORROW", "cannot access '" + describe(place.root, place.path) +
                                    "' while it is borrowed as a mutable method receiver"};
        for (const Place& held : exclusive_call_loans_)
            if (held.var == place.var && overlaps(held.path, place.path))
                throw Diagnostic{pos, "E_BORROW", "cannot access '" + describe(place.root, place.path) +
                                    "' while it is borrowed as a mutable call argument"};
        for (const auto& scope : scopes_) {
            for (const auto& b : scope.local_borrows) {
                if (is_borrow_live(b) && b.conflicts(place, false))
                    throw Diagnostic{pos, "E_BORROW", "cannot access '" + describe(place.root, place.path) +
                                        "' while it is mutably borrowed"};
            }
        }
    }

    void observe_parameter(const Place& place, CaptureAccess access) const {
        if (queries_.parameter_access && place.var >= 0 && place.var < parameter_count_)
            queries_.parameter_access(static_cast<std::size_t>(place.var), access);
    }

    void move_place(const Place& p, const Expr& e) {
        const std::string what = describe(p.root, p.path);
        if (p.var < 0 || p.var < borrowed_until_ || bindings_[p.var].borrowed)
            fail(e.pos, "cannot move '" + what + "': it is only borrowed here");
        for (const Expr* r : p.receivers) {
            if (facts_(*r).is_box)
                fail(e.pos, "cannot move field '" + what + "' out of Box; unbox with `*` first");
            if (facts_(*r).has_destructor)
                fail(e.pos, "cannot move field '" + what + "' out of a value whose type has a destructor");
        }
        require_writable(p, e.pos);
        use_place(p, e);
        observe_parameter(p, CaptureAccess::Consume);
        state_.moved[p.var].insert(p.path);
        if (p.path.empty()) state_.definitely_moved.insert(p.var);
    }
};

} // namespace

void check_moves(const Function& fn, const MoveQueries& queries,
                 std::optional<std::size_t> checked_prefix) {
    MoveChecker(queries).run(fn, checked_prefix);
}

// REPL은 셀마다 새 구문을 검사하지만 앞 셀의 이동 상태는 유지한다. 이미 소비한 바인딩이 다음 입력에서 다시 살아나면 안 된다.
BindingMoves check_cell_moves(const Statement& cell, const BindingMoves& before,
                              const MoveQueries& queries) {
    return MoveChecker(queries).cell(cell, before);
}

} // namespace salus
