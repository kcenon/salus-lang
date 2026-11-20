#include "analysis.hpp"
#include "mir.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace salus::mir {
namespace {

[[noreturn]] void unsupported(Position pos, const std::string& what) {
    throw Diagnostic{pos, "E_MIR", "the MIR backend does not yet support " + what};
}

// Static display suffix of a value: the unit of a quantity, else empty.
std::string unit_suffix(const detail::Type& type) {
    if (type.kind == detail::Kind::Number && !type.unit.symbols.empty()) return unit_text(type.unit);
    return {};
}

// Both engines receive the same element type and logical length, including
// when an array is passed to a function or is itself an element. The common
// checker resolves units; only an explicit conversion or display needs them at run time.
class Types {
public:
    using FunctionIds = std::unordered_map<const salus::Function*, Index>;
    Types(Module& module, FunctionIds& ids, std::vector<const salus::Function*>& declarations)
        : module_(module), ids_(ids), declarations_(declarations) {}

    bool owns(Type type) const { return module_.owns(type); }

    Type lower(const detail::Type& type, Position pos) {
        using detail::Kind;
        switch (type.kind) {
        case Kind::Void:
        case Kind::Never: return Type::Unit;
        case Kind::Int32: case Kind::JobPriority: return Type::I32;
        case Kind::Range: return Type::Range;
        case Kind::Bool: return Type::Bool;
        case Kind::Text: return Type::Text;
        case Kind::Phi: return Type::Phi;
        case Kind::PatientId: return Type::PatientId;
        case Kind::Number: return Type::F64;
        case Kind::Channel: module_.tasks = true; return Type::Channel;
        case Kind::TaskScope: return Type::TaskScope;
        case Kind::Atomic: module_.tasks = true; return Type::Atomic;
        // Spatial values are plain Copy scalars; the frame is part of the MIR type.
        case Kind::Point: return type.frame == detail::Frame::Lps ? Type::PointLps : Type::PointRas;
        case Kind::Affine:
            // The common checker rejects a transform from a frame onto itself.
            if (type.frame == type.target) unsupported(pos, "this affine transform type");
            return type.frame == detail::Frame::Lps ? Type::AffineLpsRas : Type::AffineRasLps;
        case Kind::Array: {
            const Type element = lower(*type.element, pos);
            const auto [it, added] = shapes_.try_emplace({element, type.length}, module_.arrays.size());
            if (added) module_.arrays.push_back({element, type.length});
            return {Type::Array, it->second};
        }
        case Kind::Struct: {
            const auto& info = *type.structure;
            const auto [it, added] = structs_.try_emplace(&info, module_.structures.size());
            const Index id = it->second;
            if (added) {
                module_.structures.emplace_back();
                StructShape layout;
                for (Index i = 0; i < info.fields.size(); ++i)
                    layout.fields.push_back(lower(info.fields[i], info.decl->fields[i].pos));
                for (const detail::VariantInfo& v : info.variants) {
                    std::vector<Type> fields{Type::I32};
                    for (Index i = 0; i < v.fields.size(); ++i)
                        fields.push_back(lower(v.fields[i], v.decl->fields[i].pos));
                    layout.variants.push_back(std::move(fields));
                }
                if (info.decl->destructor) {
                    const auto* destructor = &*info.decl->destructor;
                    const auto [id, added] = ids_.try_emplace(destructor, declarations_.size());
                    layout.destructor = id->second;
                    if (added) declarations_.push_back(destructor);
                }
                module_.structures[id] = std::move(layout);
            }
            return {Type::Struct, id};
        }
        default: unsupported(pos, "this value type");
        }
    }

private:
    Module& module_;
    FunctionIds& ids_;
    std::vector<const salus::Function*>& declarations_;
    std::map<std::pair<Type, std::int32_t>, Index> shapes_;
    std::unordered_map<const detail::StructInfo*, Index> structs_;
};

using Scope = detail::Bindings<Index>;
using FunctionIds = Types::FunctionIds;

class Lowerer {
public:
    Lowerer(const detail::Analysis& analysis, const FunctionIds& ids, Types& types, Function& fn,
            bool cancellable, bool debug)
        : analysis_(analysis), ids_(ids), types_(types), fn_(fn), cancellable_(cancellable), debug_(debug) {}

    void body(const salus::Function& decl) {
        lower_body(decl);
        if (escape_.empty()) return;

        // Cancellation leaving the function: normal drops, then a distinct exit.
        for (Index jump : escape_) fn_.code[jump].target = fn_.code.size();
        std::vector<Index> slots;
        for (auto it = fn_.owners.rbegin(); it != fn_.owners.rend(); ++it)
            if (*it != fn_.protected_result) slots.push_back(*it);
        if (fn_.protected_result != none) slots.push_back(fn_.protected_result);
        if (!slots.empty()) append(Op::Drop, decl.pos, none, std::move(slots));
        append(Op::CancelReturn, decl.pos);
    }

private:
    // -- Debug lowering: source sites and the bindings they observe ----------
    // Without debug lowering none of these emit code or metadata.

    // Restores the visible bindings when a lexical scope ends.
    class Visible {
    public:
        explicit Visible(Index& head) : head_(head), saved_(head) {}
        ~Visible() { head_ = saved_; }
        Visible(const Visible&) = delete;
        Visible& operator=(const Visible&) = delete;

    private:
        Index& head_;
        Index saved_;
    };

    // Marks the start of a reachable source statement or contract, even one
    // whose expression lowers to no instruction at all.
    void site(Position pos) {
        if (debug_ && live_) fn_.code[append(Op::Site, pos)].target = visible_;
    }

    // Makes a binding visible to the following sites of its lexical scope.
    void bind(const std::string& name, Index slot, const detail::Type& type) {
        if (!debug_) return;
        fn_.bindings.push_back({name, slot, visible_, detail::type_spelling(type), unit_suffix(type)});
        visible_ = fn_.bindings.size() - 1;
    }

    void lower_body(const salus::Function& decl) {
        const detail::Signature& signature = analysis_.signatures.at(&decl);
        Scope params;
        for (Index i = 0; i < decl.params.size(); ++i) {
            params.locals.emplace(decl.params[i].name, i);
            bind(decl.params[i].name, i, signature.params.at(i));
        }
        for (const Contract& clause : decl.contracts)
            if (clause.kind == Contract::Kind::Post) has_post_ = true;
        if (has_post_ || types_.owns(fn_.result)) result_ = slot(fn_.result);
        if (types_.owns(fn_.result)) {
            fn_.protected_result = result_;
            active_.clear(); // Kept through body cleanup and postconditions.
        }
        for (const Contract& clause : decl.contracts) {
            if (clause.kind == Contract::Kind::Pre) guard(clause, params, "pre");
        }
        Scope locals{&params, {}};
        const Index tail = statements(decl.body, locals, fn_.result, decl.pos);
        if (live_) exit(tail, decl.body.empty() ? decl.pos : decl.body.back().pos);
        if (!has_post_) return;

        // All explicit returns and fallthrough reach the same postconditions.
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

    // After a potentially suspending operation, leave for the current
    // cancellation handler. Only async functions propagate out of the frame.
    void check(Position pos) {
        if (!cancellable_ || !live_) return;
        handler_->push_back(append(Op::JumpCancelled, pos));
    }

    Index task_scope(const Expr& e, Scope& scope) {
        const bool timed = e.kind == Expr::Kind::Timeout;
        Index deadline = none;
        if (timed) { // Evaluated once, in the enclosing scope.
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

        // Cancellation cleanup covers every owner allocated inside the scope.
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

    static std::vector<Index> operand(Index value) {
        return value == none ? std::vector<Index>{} : std::vector<Index>{value};
    }

    Index slot(Type t, bool borrowed = false) {
        if (t == Type::Unit) return none;
        const Index index = fn_.slots.size();
        fn_.slots.push_back(t);
        if (!borrowed && types_.owns(t)) {
            fn_.owners.push_back(index);
            active_.push_back(index);
        }
        return index;
    }

    Index append(Op op, Position pos, Index dst = none, std::vector<Index> args = {}) {
        Instruction i{};
        i.op = op;
        i.pos = pos;
        i.dst = dst;
        i.args = std::move(args);
        fn_.code.push_back(std::move(i));
        if (debug_) fn_.debug_scopes.push_back(visible_);
        return fn_.code.size() - 1;
    }

    void copy(Index dst, Index src, Position pos) {
        if (dst != none) append(Op::Copy, pos, dst, {src});
    }

    void guard(const Contract& clause, Scope& scope, const char* kind) {
        site(clause.pos);
        const Index mark = active_.size();
        const Index condition = expression(clause.predicate, scope);
        close(mark, clause.pos);
        const Index at = append(Op::Guard, clause.pos, none, {condition});
        fn_.code[at].text = kind;
    }

    void drop_from(Index mark, Position pos) {
        if (active_.size() > mark) {
            std::vector<Index> slots(active_.rbegin(), active_.rend() - mark);
            append(Op::Drop, pos, none, std::move(slots));
        }
    }

    void close(Index mark, Position pos) {
        if (live_) drop_from(mark, pos);
        active_.resize(mark);
    }

    struct LoopTargets {
        Index mark, head;
        std::vector<Index> exits;
    };

    Index loop_jump(const Expr& e) {
        drop_from(loop_->mark, e.pos);
        const Index at = append(Op::Jump, e.pos);
        if (e.kind == Expr::Kind::Break) loop_->exits.push_back(at);
        else fn_.code[at].target = loop_->head;
        live_ = false;
        return none;
    }

    Index loop_site(Position pos) {
        const Index head = fn_.code.size();
        // A standalone statement already has a site with these bindings.
        if (debug_ && head && fn_.code.back().op == Op::Site && fn_.code.back().pos == pos &&
            fn_.code.back().target == visible_) return head - 1;
        site(pos);
        return head;
    }

    Index while_loop(const Expr& e, Scope& scope) {
        const Index base = active_.size();
        const Index head = loop_site(e.pos);
        LoopTargets targets{base, head, {}};
        LoopTargets* outer = std::exchange(loop_, &targets);
        const bool patterned = e.kind == Expr::Kind::WhileLet;
        const auto slots = patterned ? binding_slots(e.arms.front().patterns.front()) : std::vector<Index>{};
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
                if (!analysis_.exprs.at(&init).pattern_exhaustive) match_patterns(tag, patterns, misses);
                project(patterns, slots, value, tag, false);
                publish_bindings(patterns.front(), slots, body);
            } else if (init.kind != Expr::Kind::Boolean || init.text != "true") {
                const Index at = append(Op::Branch, e.pos, none, {value});
                fn_.code[at].target = fn_.code.size();
                misses.push_back(at);
            }
            drop_from(temps, init.pos);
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

    Index for_loop(const Expr& e, Scope& scope) {
        loop_site(e.pos);
        const Expr& iterable = e.args.front();
        const auto& sequence = analysis_.exprs.at(&iterable).type;
        if (sequence.kind == detail::Kind::Never) return expression(iterable, scope);
        const bool range = sequence.kind == detail::Kind::Range;

        const Index base = active_.size();
        const Index snapshot = slot(types_.lower(sequence, iterable.pos));
        const Index iteration = active_.size();
        const Index value = expression(iterable, scope);
        if (!live_) { active_.resize(base); return none; }
        copy(snapshot, value, iterable.pos);
        close(iteration, iterable.pos); // Only the snapshot outlives the iterable expression.

        Index index = none, end = none, one = none;
        if (!range) {
            index = slot(Type::I32);
            end = slot(Type::I32);
            one = slot(Type::I32);
            fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
            fn_.code[append(Op::Integer, e.pos, end)].integer = sequence.length;
            fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        }
        // The statement site precedes iterable evaluation. On the back edge revisit
        // that source position without evaluating the iterable or stopping twice.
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
            const auto& patterns = e.arms.front().patterns;
            const auto slots = binding_slots(patterns.front());
            const Index temps = active_.size();
            const Type element_type = range ? Type(Type::I32) : types_.lower(*sequence.element, e.pos);
            const Index item = slot(element_type);
            if (range) {
                append(Op::RangeTake, e.pos, item, {snapshot});
            } else {
                append(types_.owns(element_type) ? Op::TakeElement : Op::IndexArray, e.pos, item, {snapshot, index});
                fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
            }
            const Index tag = range ? item : pattern_tag(*sequence.element, item, e.pos);
            project(patterns, slots, item, tag, false);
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
        close(base, e.pos); // Drops unvisited move-only elements on break or exhaustion.
        return none;
    }

    void finish_return(Position pos, Index value) {
        std::vector<Index> params;
        for (Index i : fn_.owners) {
            if (i >= fn_.parameters) break;
            params.push_back(i);
        }
        if (!params.empty()) {
            std::reverse(params.begin(), params.end());
            append(Op::Drop, pos, none, std::move(params));
        }
        append(Op::Return, pos, none, operand(value));
    }

    void exit(Index value, Position pos) {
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

    Index statements(const std::vector<Statement>& stmts, Scope& scope, Type type, Position pos) {
        // Results survive block cleanup. A let binding likewise outlives the
        // temporaries created by its initializer, even if a destructor panics.
        const Index saved = types_.owns(type) ? slot(type) : none;
        const Index block = active_.size();
        const Visible restore(visible_);
        Index tail = none;
        for (const Statement& st : stmts) {
            site(st.pos);
            if (st.kind == Statement::Kind::LetElse) {
                pattern_let(st, scope);
                if (!live_) break;
                continue;
            }
            Index local = none;
            if (st.kind == Statement::Kind::Let) {
                const auto& init = st.values.front();
                local = slot(types_.lower(analysis_.locals.at(&st), init.pos));
            }
            const Index temps = active_.size();
            const Index v = st.values.empty() ? none : expression(st.values.front(), scope);
            if (!live_) break;
            switch (st.kind) {
            case Statement::Kind::Let: {
                append(Op::Bind, st.pos, local, {v});
                scope.locals.emplace(st.name, local);
                bind(st.name, local, analysis_.locals.at(&st));
                break;
            }
            case Statement::Kind::Tail: tail = v; break;
            case Statement::Kind::Expression: break;
            case Statement::Kind::LetElse: break; // Already lowered above with its own temporary scope.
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

    Index branch(const Expr& e, Scope& scope, Type type) {
        const Index condition = expression(e.args[0], scope);
        if (!live_) return none;
        const Index at = append(Op::Branch, e.pos, none, {condition});
        const Index result = slot(type);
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

    // The caller patches the comparison's success and failure edges.
    Index compare_branch(Index subject, Index literal, Position pos, const char* op) {
        const Index test = slot(Type::Bool);
        fn_.code[append(Op::Binary, pos, test, {subject, literal})].text = op;
        return append(Op::Branch, pos, none, {test});
    }

    Index pattern_branch(Index subject, const Pattern& p, std::int32_t bound, const char* op) {
        const bool boolean = p.kind == Pattern::Kind::Boolean;
        const Index literal = slot(boolean ? Type::Bool : Type::I32);
        fn_.code[append(boolean ? Op::Boolean : Op::Integer, p.pos, literal)].integer = bound;
        return compare_branch(subject, literal, p.pos, op);
    }

    void patch_misses(std::vector<Index>& branches) {
        for (Index at : branches) fn_.code[at].otherwise = fn_.code.size();
        branches.clear();
    }

    // A successful alternative jumps to the one shared guard/body. Failed
    // comparisons fall through to the next alternative or the next arm.
    void match_patterns(Index subject, const std::vector<Pattern>& patterns, std::vector<Index>& misses) {
        std::vector<Index> hits;
        for (const Pattern& p : patterns) {
            patch_misses(misses);
            if (p.kind == Pattern::Kind::Wildcard || p.kind == Pattern::Kind::Binding) break;
            Index hit;
            if (p.kind == Pattern::Kind::String) {
                const Index literal = slot(Type::Text);
                fn_.code[append(Op::String, p.pos, literal)].text = p.literal;
                hit = compare_branch(subject, literal, p.pos, "==");
            } else if (p.kind == Pattern::Kind::Variant) {
                const auto tag = analysis_.patterns.at(&p).variant->tag;
                hit = pattern_branch(subject, p, tag, "==");
            } else {
                if (p.lo != p.hi) {
                    const Index lower = pattern_branch(subject, p, p.lo, ">=");
                    fn_.code[lower].target = fn_.code.size();
                    misses.push_back(lower);
                }
                hit = pattern_branch(subject, p, p.hi, p.lo == p.hi ? "==" : "<=");
            }
            hits.push_back(hit);
            misses.push_back(hit);
        }
        for (Index at : hits) fn_.code[at].target = fn_.code.size();
    }

    Index pattern_tag(const Expr& init, Index subject) {
        return pattern_tag(analysis_.exprs.at(&init).type, subject, init.pos);
    }

    Index pattern_tag(const detail::Type& t, Index subject, Position pos) {
        if (t.kind != detail::Kind::Struct || t.structure->variants.empty()) return subject;
        const Index tag = slot(Type::I32);
        fn_.code[append(Op::Field, pos, tag, {subject})].target = 0;
        return tag;
    }

    std::vector<Index> binding_slots(const Pattern& p, bool guard = false, Index subject = none) {
        std::vector<Index> slots;
        const auto entry = analysis_.patterns.find(&p);
        if (entry != analysis_.patterns.end()) for (const auto& b : entry->second.bindings) {
            slots.push_back(guard && !entry->second.variant ? subject : slot(types_.lower(b.type, p.pos), guard));
        }
        return slots;
    }

    void publish_bindings(const Pattern& first, const std::vector<Index>& slots, Scope& scope) {
        for (Index i = 0; i < slots.size(); ++i) {
            const auto& b = analysis_.patterns.at(&first).bindings[i];
            scope.locals.emplace(b.name, slots[i]);
            bind(b.name, slots[i], b.type);
        }
    }

    void project(const std::vector<Pattern>& patterns, const std::vector<Index>& slots, Index subject, Index tag, bool guard) {
        if (slots.empty()) return;
        // Alternatives share the same locals but may project different offsets.
        std::vector<Index> exits;
        for (const Pattern& p : patterns) {
            const auto& info = analysis_.patterns.at(&p);
            if (!info.variant) {
                if (slots.front() != subject) copy(slots.front(), subject, p.pos);
                break;
            }
            const auto variant = info.variant->tag;
            Index test = none;
            if (&p != &patterns.back()) {
                test = pattern_branch(tag, p, variant, "==");
                fn_.code[test].target = fn_.code.size();
            }
            for (Index i = 0; i < slots.size(); ++i) {
                const Index dst = slots[i];
                const bool move = !guard && types_.owns(fn_.slots.at(dst));
                auto& load = fn_.code[append(move ? Op::TakeField : Op::Field, p.pos, dst, {subject})];
                load.target = 1 + info.bindings[i].index;
                load.integer = variant;
            }
            if (test != none) {
                exits.push_back(append(Op::Jump, p.pos));
                fn_.code[test].otherwise = fn_.code.size();
            }
        }
        for (Index at : exits) fn_.code[at].target = fn_.code.size();
    }

    void pattern_let(const Statement& st, Scope& scope) {
        const auto slots = binding_slots(st.patterns.front());
        const Index temps = active_.size(); // The bound locals survive initializer cleanup.
        const Expr& init = st.values.front();
        const Index subject = expression(init, scope);
        if (!live_) return;
        const Index tag = pattern_tag(init, subject);
        std::vector<Index> misses;
        if (st.values.size() == 2) match_patterns(tag, st.patterns, misses);
        project(st.patterns, slots, subject, tag, false);
        drop_from(temps, st.pos);
        if (!misses.empty()) {
            const Index success = append(Op::Jump, st.pos);
            patch_misses(misses);
            drop_from(temps, st.pos);
            active_.resize(temps);
            expression(st.values[1], scope); // The failure path diverges and sees only the outer names.
            fn_.code[success].target = fn_.code.size();
            live_ = true;
        }
        active_.resize(temps);
        publish_bindings(st.patterns.front(), slots, scope);
    }

    Index match(const Expr& e, Scope& scope, Type type) {
        const bool conditional = e.kind == Expr::Kind::IfLet;
        Index result = conditional ? slot(type) : none;
        const Index head = active_.size();
        const Index subject = expression(e.args.front(), scope);
        if (!live_) return none;
        if (e.arms.empty()) {
            append(Op::Unreachable, e.pos);
            live_ = false;
            return none;
        }
        const Index tag = pattern_tag(e.args.front(), subject);
        if (!conditional) result = slot(type);
        std::vector<Index> exits, misses;
        for (const MatchArm& arm : e.arms) {
            patch_misses(misses);
            // Exhaustiveness proves that reaching the last arm implies a match.
            const bool fallback = &arm == &e.arms.back();
            if (!fallback) match_patterns(tag, arm.patterns, misses);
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
                const auto slots = binding_slots(arm.patterns.front());
                project(arm.patterns, slots, subject, tag, false);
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

    Index logical(const Expr& e, Scope& scope) {
        const Index left = expression(e.args[0], scope);
        if (!live_) return none;
        const Index result = slot(Type::Bool);
        copy(result, left, e.pos); // The left value is also the result on the bypass path.
        const Index at = append(Op::Branch, e.pos, none, {left});
        const Index rhs = fn_.code.size();
        // Right-hand temporaries belong to the enclosing statement. A bypassed
        // owning slot stays empty and ordinary statement cleanup skips it.
        const Index right = expression(e.args[1], scope);
        if (live_) copy(result, right, e.pos);
        const Index end = fn_.code.size();
        const bool conjunction = e.text == "&&";
        fn_.code[at].target = conjunction ? rhs : end;
        fn_.code[at].otherwise = conjunction ? end : rhs;
        live_ = true; // Even a right operand that returns leaves the bypass path live.
        return result;
    }

    // Static display suffix of a shown value: the unit of a quantity, else empty.
    std::string display_unit(const Expr& shown_expr) const {
        return unit_suffix(analysis_.exprs.at(&shown_expr).type);
    }

    Index expression(const Expr& e, Scope& scope, bool borrow = false) {
        using K = Expr::Kind;
        using B = detail::Builtin;
        const detail::ExprInfo& meta = analysis_.exprs.at(&e);
        const Type type = types_.lower(meta.type, e.pos);
        if (meta.variant || e.kind == K::Construct) {
            const Index header = meta.variant ? 1 : 0;
            std::vector<Index> fields(header + e.args.size());
            if (meta.variant) {
                fields[0] = slot(Type::I32);
                fn_.code[append(Op::Integer, e.pos, fields[0])].integer = meta.variant->tag;
            }
            for (Index i = 0; i < e.args.size(); ++i) {
                const Index value = expression(e.args[i], scope);
                if (!live_) return none;
                fields.at(header + meta.field_indices.at(i)) = value;
            }
            const Index dst = slot(type);
            const Index at = append(Op::MakeStruct, e.pos, dst, std::move(fields));
            if (meta.variant) fn_.code[at].integer = meta.variant->tag;
            return dst;
        }
        if (meta.i32_literal) { // Includes the single signed literal -2147483648.
            const Index dst = slot(Type::I32);
            const Index at = append(Op::Integer, e.pos, dst);
            fn_.code[at].integer = *meta.i32_literal;
            return dst;
        }
        switch (e.kind) {
        case K::Block: {
            Scope local{&scope, {}};
            return statements(e.body, local, type, e.pos);
        }
        case K::Assign: {
            const Expr& target = e.args.front();
            const Index local = *scope.find(target.text);
            const Type bound = fn_.slots.at(local);
            const Index left = e.text == "=" ? none : expression(target, scope);
            Index value = expression(e.args[1], scope);
            if (!live_) return none;
            if (left != none) {
                const Index result = slot(bound);
                fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, 1);
                value = result;
            }
            if (types_.owns(bound)) append(Op::Drop, e.pos, none, {local});
            append(Op::Bind, e.pos, local, {value});
            return none;
        }
        case K::If: return branch(e, scope, type);
        case K::While: case K::WhileLet: return while_loop(e, scope);
        case K::For: return for_loop(e, scope);
        case K::Break: case K::Continue: return loop_jump(e);
        case K::Match: case K::IfLet: return match(e, scope, type);
        case K::Await: return expression(e.args.front(), scope);
        case K::Scope: case K::Timeout: return task_scope(e, scope);
        case K::Name: {
            const Index* local = scope.find(e.text);
            if (!local) throw std::logic_error("checked local missing during MIR lowering");
            // Capture a Copy var before evaluating later operands that can write it.
            if (types_.owns(type) ? !borrow : meta.mutable_binding) {
                const Index value = slot(type);
                copy(value, *local, e.pos);
                return value;
            }
            return *local;
        }
        case K::Number: case K::String: case K::Boolean: {
            const Index dst = slot(type);
            const Op op = e.kind == K::Number ? Op::Float : e.kind == K::String ? Op::String : Op::Boolean;
            Instruction& i = fn_.code[append(op, e.pos, dst)];
            if (op == Op::Float) i.number = meta.number;
            if (op == Op::String) i.text = e.text;
            if (op == Op::Boolean) i.integer = e.text == "true";
            return dst;
        }
        case K::Binary:
            if (is_short_circuit(e.text)) return logical(e, scope);
            break;
        case K::Unary: case K::Cast: case K::Call: case K::Method:
        case K::Array: case K::Repeat: case K::Index: case K::Range: case K::Construct: case K::Field: case K::Format: break;
        default: unsupported(e.pos, "this expression");
        }

        // Complete one operand before lowering the next, including any early
        // return nested inside an argument or a block expression.
        std::vector<Index> args;
        if (meta.method == detail::Method::Spawn || meta.method == detail::Method::SpawnJob) {
            args.push_back(expression(e.args.front(), scope, true));
            const Expr& call = e.args.at(1);
            for (const auto& arg : call.args) {
                args.push_back(expression(arg, scope));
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
            fn_.code[at].target = ids_.at(analysis_.exprs.at(&call).callee);
            check(e.pos);
            return none;
        }
        for (Index n = 0; n < e.args.size(); ++n) {
            const bool receiver = n == 0 && (e.kind == K::Field || e.kind == K::Index || e.kind == K::Method);
            args.push_back(expression(e.args[n], scope, receiver));
            if (!live_) return none;
        }
        Op op;
        if (e.kind == K::Format) {
            // A single text part, including a computed one, already has the right value.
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
            op = Op::IndexArray;
        } else if (e.kind == K::Binary &&
                   analysis_.exprs.at(&e.args.front()).type.kind == detail::Kind::Affine) {
            // `transform * point`, chosen by the static left operand type. Both
            // operands have already been evaluated left to right.
            op = Op::ApplyAffine;
        } else if (e.kind == K::Unary || e.kind == K::Binary) {
            op = e.kind == K::Unary ? Op::Unary : Op::Binary;
        } else if (e.kind == K::Cast) {
            if (fn_.slots.at(args.front()) == type) {
                if (type != Type::F64 || (meta.number == 1.0 && meta.offset == 0.0)) return args.front();
                op = Op::Scale; // Separately rounded multiply, then affine offset.
            } else {
                op = Op::ToFloat; // Exact i32 -> f64, including attaching a unit.
            }
        } else if (e.kind == K::Method) {
            switch (meta.method) {
            case detail::Method::Clone: return args.front();
            case detail::Method::ChannelSend: op = Op::Send; break;
            case detail::Method::ChannelRecv: op = Op::Receive; break;
            case detail::Method::NextJob: op = Op::NextJob; break;
            case detail::Method::AtomicLoad: op = Op::AtomicLoad; break;
            case detail::Method::AtomicStore: op = Op::AtomicStore; break;
            case detail::Method::Distance: op = Op::Distance; break;
            case detail::Method::Len:
                op = Op::Integer; // Receiver and its effects have already been evaluated.
                args.clear();
                break;
            default: unsupported(e.pos, "this method");
            }
        } else {
            switch (meta.builtin) {
            case B::Println: case B::LogInfo: op = Op::Print; break;
            case B::TraceAudit: op = Op::Audit; break;
            case B::Assert: op = Op::Guard; break;
            case B::ChannelBounded: op = Op::ChannelNew; break;
            case B::PhiNew: op = Op::Protect; break;
            case B::SleepUntil: op = Op::SleepUntil; break;
            case B::ClockNow: op = Op::ClockNow; break;
            case B::AtomicNew: op = Op::AtomicNew; break;
            case B::PointNew: op = Op::MakePoint; break;
            case B::AffineFlip: op = Op::AffineFlip; break;
            case B::ReadLine: op = Op::ReadLine; break;
            case B::TextField: op = Op::TextField; break;
            case B::TextFieldCount: op = Op::TextFieldCount; break;
            case B::TextByteLen: op = Op::TextByteLen; break;
            case B::TextContainsOnly: op = Op::TextContainsOnly; break;
            case B::FromAbsolute:
                // The checked ratio quantity has already been evaluated once;
                // the exact conversion is the same Scale a cast uses.
                if (fn_.slots.at(args.front()) != Type::F64 || type != Type::F64) {
                    throw std::logic_error("checked from_absolute operand must be f64");
                }
                if (meta.number == 1.0 && meta.offset == 0.0) return args.front();
                op = Op::Scale;
                break;
            case B::None: op = Op::Call; break;
            default: unsupported(e.pos, "this built-in function");
            }
        }
        const Index dst = slot(type, op == Op::Field || op == Op::IndexArray);
        Instruction& i = fn_.code[append(op, e.pos, dst, std::move(args))];
        if (op == Op::Unary || op == Op::Binary) i.text = e.text;
        if (op == Op::MakeRange) i.integer = is_inclusive_range(e.text);
        if (op == Op::Call) i.target = ids_.at(meta.callee);
        if (op == Op::Field || op == Op::TakeField) i.target = meta.field_index;
        if (op == Op::Guard) i.text = "assert";
        if (op == Op::Scale) {
            i.number = meta.number;
            i.offset = meta.offset;
        }
        if (op == Op::Integer) i.integer = analysis_.exprs.at(&e.args.front()).type.length;
        if (op == Op::Print) i.text = display_unit(e.args.front());
        if (op == Op::Format) {
            for (const Expr& part : e.args) i.format_units.push_back(display_unit(part));
        }
        if (op == Op::Guard && meta.type.kind == detail::Kind::Never) {
            append(Op::Unreachable, e.pos); // A statically false assertion always panics.
            live_ = false;
        }
        if (op == Op::Send || op == Op::Receive || op == Op::NextJob || op == Op::SleepUntil ||
            (op == Op::Call && meta.callee->is_async))
            check(e.pos);
        return dst;
    }

    const detail::Analysis& analysis_;
    const FunctionIds& ids_;
    Types& types_;
    Function& fn_;
    std::vector<Index> active_; // Owning locals and temporaries of the current lexical scopes.
    LoopTargets* loop_ = nullptr;
    bool live_ = true;
    bool has_post_ = false;
    Index result_ = none;
    std::vector<Index> exits_;
    bool cancellable_; // An async function reachable in a program that uses timeouts.
    std::vector<Index> escape_;         // Cancellation checks leaving the function.
    std::vector<Index>* handler_ = &escape_; // Checks of the innermost enclosing scope.
    bool debug_;              // Emit sites and bindings for a debug session.
    Index visible_ = none;    // Innermost visible binding (debug lowering only).
};

} // namespace

Module lower(const salus::Program& program, bool debug) {
    return lower(program, detail::analyze(program), debug);
}

Module lower(const salus::Program& program, const detail::Analysis& analysis, bool debug) {
    Module module;
    FunctionIds ids;
    std::vector<const salus::Function*> declarations;
    for (const auto& f : program.functions) {
        ids.emplace(&f, declarations.size());
        declarations.push_back(&f);
    }
    // A live object may outlast the last construction of its type in the edited source.
    if (debug) {
        for (const auto& structure : program.structures) {
            if (!structure.destructor) continue;
            ids.emplace(&*structure.destructor, declarations.size());
            declarations.push_back(&*structure.destructor);
        }
    }
    Types types(module, ids, declarations);
    bool timed = false;
    for (const auto& [expr, info] : analysis.exprs) {
        if (expr->kind == Expr::Kind::Timeout) timed = true;
        if (info.builtin == detail::Builtin::ClockNow) module.tasks = true; // Also valid in a synchronous entry.
    }
    module.entry = analysis.main ? ids.at(analysis.main) : none;
    // Lowering a nominal type queues its destructor, including those reached
    // through fields. Unused struct declarations need no generated code.
    for (Index n = 0; n < declarations.size(); ++n) {
        const auto& f = *declarations[n];
        if (f.is_async) module.tasks = true;
        const auto& sig = analysis.signatures.at(&f);
        Function fn{f.name, f.pos, types.lower(sig.result, f.result.pos), f.params.size(), {}, {}, {}, none, {}, {}};
        for (Index i = 0; i < f.params.size(); ++i) {
            const Type type = types.lower(sig.params[i], f.params[i].type.pos);
            fn.slots.push_back(type);
            if (types.owns(type) && !f.name.starts_with('~')) fn.owners.push_back(i);
        }
        Lowerer(analysis, ids, types, fn, timed && f.is_async, debug).body(f);
        module.functions.push_back(std::move(fn));
    }
    return module;
}

} // namespace salus::mir
