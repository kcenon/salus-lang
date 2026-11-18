#include "analysis.hpp"
#include "mir.hpp"

#include <map>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace salus::mir {
namespace {

[[noreturn]] void unsupported(Position pos, const std::string& what) {
    throw Diagnostic{pos, "E_MIR", "the MIR backend does not yet support " + what};
}

// Both engines receive the same element type and logical length, including
// when an array is passed to a function or is itself an element. The common
// checker resolves units; only an explicit conversion or display needs them at run time.
class Types {
public:
    explicit Types(std::vector<ArrayShape>& arrays) : arrays_(arrays) {}

    Type lower(const detail::Type& type, Position pos) {
        using detail::Kind;
        switch (type.kind) {
        case Kind::Void:
        case Kind::Never: return Type::Unit;
        case Kind::Int32: return Type::I32;
        case Kind::Bool: return Type::Bool;
        case Kind::Text: return Type::Text;
        case Kind::Phi: return Type::Phi;
        case Kind::PatientId: return Type::PatientId;
        case Kind::Number: return Type::F64;
        case Kind::Array: {
            const Type element = lower(*type.element, pos);
            const auto [it, added] = shapes_.try_emplace({element, type.length}, arrays_.size());
            if (added) arrays_.push_back({element, type.length});
            return {Type::Array, it->second};
        }
        default: unsupported(pos, "this value type");
        }
    }

private:
    std::vector<ArrayShape>& arrays_;
    std::map<std::pair<Type, std::int32_t>, Index> shapes_;
};

using Scope = detail::Bindings<Index>;
using FunctionIds = std::unordered_map<const salus::Function*, Index>;

class Lowerer {
public:
    Lowerer(const detail::Analysis& analysis, const FunctionIds& ids, Types& types, Function& fn)
        : analysis_(analysis), ids_(ids), types_(types), fn_(fn) {}

    void body(const salus::Function& decl) {
        Scope params;
        for (Index i = 0; i < decl.params.size(); ++i) params.locals.emplace(decl.params[i].name, i);
        for (const Contract& clause : decl.contracts) {
            if (clause.kind == Contract::Kind::Pre) guard(clause, params, "pre");
            else has_post_ = true;
        }
        if (has_post_) result_ = slot(fn_.result);
        Scope locals{&params, {}};
        const Index tail = statements(decl.body, locals);
        if (live_) exit(tail, decl.body.empty() ? decl.pos : decl.body.back().pos);
        if (!has_post_) return;

        // All explicit returns and fallthrough reach the same postconditions.
        for (Index jump : exits_) fn_.code[jump].target = fn_.code.size();
        live_ = true;
        for (const Contract& clause : decl.contracts) {
            if (clause.kind != Contract::Kind::Post) continue;
            Scope post{&params, {}};
            if (!clause.binding.empty()) post.locals.emplace(clause.binding, result_);
            guard(clause, post, "post");
        }
        append(Op::Return, decl.pos, none, operand(result_));
    }

private:
    static std::vector<Index> operand(Index value) {
        return value == none ? std::vector<Index>{} : std::vector<Index>{value};
    }

    Index slot(Type t) {
        if (t == Type::Unit) return none;
        fn_.slots.push_back(t);
        return fn_.slots.size() - 1;
    }

    Index append(Op op, Position pos, Index dst = none, std::vector<Index> args = {}) {
        Instruction i{};
        i.op = op;
        i.pos = pos;
        i.dst = dst;
        i.args = std::move(args);
        fn_.code.push_back(std::move(i));
        return fn_.code.size() - 1;
    }

    void copy(Index dst, Index src, Position pos) {
        if (dst != none) append(Op::Copy, pos, dst, {src});
    }

    void guard(const Contract& clause, Scope& scope, const char* kind) {
        const Index condition = expression(clause.predicate, scope);
        const Index at = append(Op::Guard, clause.pos, none, {condition});
        fn_.code[at].text = kind;
    }

    void exit(Index value, Position pos) {
        if (has_post_) {
            copy(result_, value, pos);
            exits_.push_back(append(Op::Jump, pos));
        } else {
            append(Op::Return, pos, none, operand(value));
        }
        live_ = false;
    }

    Index statements(const std::vector<Statement>& stmts, Scope& scope) {
        Index tail = none;
        for (const Statement& st : stmts) {
            const Index v = st.values.empty() ? none : expression(st.values.front(), scope);
            if (!live_) break;
            switch (st.kind) {
            case Statement::Kind::Let: {
                const Index local = slot(fn_.slots.at(v));
                append(Op::Bind, st.pos, local, {v});
                scope.locals.emplace(st.name, local);
                break;
            }
            case Statement::Kind::Tail: tail = v; break;
            case Statement::Kind::Expression: break;
            case Statement::Kind::Return: exit(v, st.pos); return none;
            }
        }
        return tail;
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

    Index expression(const Expr& e, Scope& scope) {
        using K = Expr::Kind;
        using B = detail::Builtin;
        const detail::ExprInfo& meta = analysis_.exprs.at(&e);
        const Type type = types_.lower(meta.type, e.pos);
        if (meta.i32_literal) { // Includes the single signed literal -2147483648.
            const Index dst = slot(Type::I32);
            const Index at = append(Op::Integer, e.pos, dst);
            fn_.code[at].integer = *meta.i32_literal;
            return dst;
        }
        switch (e.kind) {
        case K::Block: {
            Scope local{&scope, {}};
            return statements(e.body, local);
        }
        case K::If: return branch(e, scope, type);
        case K::Name: {
            const Index* local = scope.find(e.text);
            if (!local) throw std::logic_error("checked local missing during MIR lowering");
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
        case K::Unary: case K::Binary: case K::Cast: case K::Call: case K::Method:
        case K::Array: case K::Repeat: case K::Index: break;
        default: unsupported(e.pos, "this expression");
        }

        // Complete one operand before lowering the next, including any early
        // return nested inside an argument or a block expression.
        std::vector<Index> args;
        for (const Expr& arg : e.args) {
            args.push_back(expression(arg, scope));
            if (!live_) return none;
        }
        Op op;
        if (e.kind == K::Array) {
            op = Op::MakeArray;
        } else if (e.kind == K::Repeat) {
            op = Op::RepeatArray;
        } else if (e.kind == K::Index) {
            op = Op::IndexArray;
        } else if (e.kind == K::Unary || e.kind == K::Binary) {
            op = e.kind == K::Unary ? Op::Unary : Op::Binary;
        } else if (e.kind == K::Cast) {
            if (fn_.slots.at(args.front()) == type) {
                if (type != Type::F64 || meta.number == 1.0) return args.front();
                op = Op::Scale;
            } else {
                op = Op::ToFloat; // Exact i32 -> f64, including attaching a unit.
            }
        } else if (e.kind == K::Method) {
            if (meta.method == detail::Method::Clone) return args.front();
            if (meta.method != detail::Method::Len) unsupported(e.pos, "this method");
            op = Op::Integer; // Receiver and its effects have already been evaluated.
            args.clear();
        } else {
            switch (meta.builtin) {
            case B::Println: case B::LogInfo: op = Op::Print; break;
            case B::TraceAudit: op = Op::Audit; break;
            case B::Assert: op = Op::Guard; break;
            case B::PhiNew: op = Op::Protect; break;
            case B::None: op = Op::Call; break;
            default: unsupported(e.pos, "this built-in function");
            }
        }
        const Index dst = slot(type);
        Instruction& i = fn_.code[append(op, e.pos, dst, std::move(args))];
        if (op == Op::Unary || op == Op::Binary) i.text = e.text;
        if (op == Op::Call) i.target = ids_.at(meta.callee);
        if (op == Op::Guard) i.text = "assert";
        if (op == Op::Scale) i.number = meta.number;
        if (op == Op::Integer) i.integer = analysis_.exprs.at(&e.args.front()).type.length;
        if (op == Op::Print) {
            const auto& shown = analysis_.exprs.at(&e.args.front()).type;
            if (shown.kind == detail::Kind::Number && !shown.unit.symbols.empty()) i.text = unit_text(shown.unit);
        }
        return dst;
    }

    const detail::Analysis& analysis_;
    const FunctionIds& ids_;
    Types& types_;
    Function& fn_;
    bool live_ = true;
    bool has_post_ = false;
    Index result_ = none;
    std::vector<Index> exits_;
};

} // namespace

Module lower(const salus::Program& program) {
    const auto analysis = detail::analyze(program);
    Module module;
    Types types(module.arrays);
    FunctionIds ids;
    for (const auto& f : program.functions) {
        if (f.is_async) unsupported(f.pos, "async functions");
        const auto& sig = analysis.signatures.at(&f);
        Function fn{f.name, f.pos, types.lower(sig.result, f.result.pos), f.params.size(), {}, {}};
        for (Index i = 0; i < f.params.size(); ++i)
            fn.slots.push_back(types.lower(sig.params[i], f.params[i].type.pos));
        ids.emplace(&f, module.functions.size());
        module.functions.push_back(std::move(fn));
    }
    module.entry = ids.at(analysis.main);
    for (Index i = 0; i < program.functions.size(); ++i)
        Lowerer(analysis, ids, types, module.functions[i]).body(program.functions[i]);
    return module;
}

} // namespace salus::mir
