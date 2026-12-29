#include "mir_breakpoints.hpp"

#include <charconv>
#include <climits>
#include <set>
#include <utility>

namespace salus::mir {
namespace {

struct RuleError { std::string_view code; };

void inspect_condition(const Expr& expr, std::set<std::string>& names) {
    switch (expr.kind) {
    case Expr::Kind::Number:
    case Expr::Kind::Boolean:
        return;
    case Expr::Kind::Name:
        names.insert(expr.text);
        return;
    case Expr::Kind::Unary:
        if (expr.text != "!" && expr.text != "-") throw RuleError{"unsupported"};
        break;
    case Expr::Kind::Binary:
        if (!is_comparison(expr.text) && !is_short_circuit(expr.text) && expr.text != "+" && expr.text != "-" &&
            expr.text != "*" && expr.text != "/" && expr.text != "%") throw RuleError{"unsupported"};
        break;
    case Expr::Kind::Match:
    case Expr::Kind::IfLet: {
        inspect_condition(expr.args.front(), names);
        for (const MatchArm& arm : expr.arms) {
            const Expr& branch = expr.args[arm.value];
            std::set<std::string> free;
            if (arm.guard) inspect_condition(expr.args[*arm.guard], free);
            if (branch.kind == Expr::Kind::Block) {
                if (branch.body.size() != 1 || branch.body.front().kind != Statement::Kind::Tail)
                    throw RuleError{"unsupported"};
                inspect_condition(branch.body.front().values.front(), free);
            } else {
                inspect_condition(branch, free);
            }
            for (const Pattern& p : arm.patterns) {
                if (p.kind == Pattern::Kind::Variant) throw RuleError{"scalar"};
                if (p.kind == Pattern::Kind::Binding) free.erase(p.path);
            }
            names.insert(free.begin(), free.end());
        }
        return;
    }
    case Expr::Kind::Cast:
        if (!expr.cast_type ||
            (expr.cast_type->kind == TypeExpr::Kind::Named
                 ? (expr.cast_type->base != "i32" && expr.cast_type->base != "f64")
                 : !(expr.cast_type->kind == TypeExpr::Kind::Quantity && expr.cast_type->base == "f64")))
            throw RuleError{"unsupported"};
        break;
    default:
        throw RuleError{"unsupported"};
    }
    for (const Expr& operand : expr.args) inspect_condition(operand, names);
}

// 중단 조건을 멈춘 위치에서 볼 수 있는 변수로 검사한다. 조건이 프로그램 자체에 부수 효과를 남기지 않도록 별도의 식으로 평가한다.
DebugPredicate compile_condition(const Expr& expr, const std::set<std::string>& names,
                                 const Function& fn, const Instruction& site) {
    salus::Function predicate;
    predicate.name = "__salus_debug_condition";
    predicate.result = TypeExpr::named(expr.pos, "bool");
    std::vector<Index> inputs;
    for (const std::string& name : names) {
        Index at = site.target;
        while (at != none && fn.bindings.at(at).name != name) at = fn.bindings.at(at).previous;
        if (at == none) throw RuleError{"scope"};
        const Binding& binding = fn.bindings.at(at);
        if (binding.slot == none || binding.masked) throw RuleError{"scalar"};
        const Type kind = fn.slots.at(binding.slot);
        if (kind != Type::I32 && kind != Type::F64 && kind != Type::F32 && kind != Type::Bool) throw RuleError{"scalar"};
        TypeExpr param_type = salus::parse_type_expr(binding.type);
        param_type.pos = expr.pos;
        predicate.params.push_back(Parameter{expr.pos, name, std::move(param_type)});
        inputs.push_back(binding.slot);
    }
    predicate.body.push_back({Statement::Kind::Tail, expr.pos, {}, {}, {expr}});
    // 일반 검사기는 main을 요구한다. 비공개 술어는 함수 0이며,
    // 디버깅 중인 프로그램의 어떤 함수나 저장소에도 접근하지 않는다.
    salus::Function entry;
    entry.name = "main";
    entry.result = TypeExpr::named(expr.pos, "void");
    Program program;
    program.functions.push_back(std::move(predicate));
    program.functions.push_back(std::move(entry));
    try {
        Module code = lower(program);
        code.entry = 0;
        return {std::move(code), std::move(inputs)};
    } catch (const Diagnostic& diagnostic) {
        throw RuleError{diagnostic.code == "E_UNIT" ? "unit" : "type"};
    }
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

} // namespace

BreakpointRules::BreakpointRules(const Module& module) {
    for (const Function& fn : module.functions) {
        for (const Instruction& inst : fn.code) {
            if (inst.op == Op::Site) sites_[{inst.pos.file, inst.pos.line}].emplace_back(&fn, &inst);
        }
    }
}

std::vector<int> BreakpointRules::lines(std::uint32_t file) const {
    std::vector<int> result;
    for (auto row = sites_.lower_bound({file, 0}); row != sites_.end() && row->first.first == file; ++row)
        result.push_back(row->first.second);
    return result;
}

std::string_view BreakpointRules::set(int id, std::uint32_t file, int target, std::string_view condition,
                                      std::string_view hit) {
    const Line line{file, target};
    const auto sites = sites_.find(line);
    if (sites == sites_.end()) return "line";
    condition = trim(condition);
    hit = trim(hit);
    if (condition.size() > 1024 || hit.size() > 32) return "limit";
    if (const auto row = by_line_.find(line); row != by_line_.end()) {
        const auto old = row->second.find(id);
        if (old != row->second.end() && old->second.condition == condition && old->second.hit == hit) return {};
    }
    Rule rule;
    rule.condition = condition;
    rule.hit = hit;
    if (!hit.empty()) {
        rule.mode = Hit::Exactly;
        if (hit.starts_with(">=")) { rule.mode = Hit::From; hit.remove_prefix(2); }
        else if (hit.starts_with('%')) { rule.mode = Hit::Multiple; hit.remove_prefix(1); }
        else if (hit.starts_with("==")) hit.remove_prefix(2);
        hit = trim(hit);
        if (hit.empty()) return "hit";
        const char* end = hit.data() + hit.size();
        const auto parsed = std::from_chars(hit.data(), end, rule.threshold);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !rule.threshold || rule.threshold > INT_MAX) return "hit";
    }
    if (!condition.empty()) {
        try {
            const Expr expr = salus::parse_expression(condition);
            std::set<std::string> names;
            inspect_condition(expr, names);
            std::string_view problem = "scope";
            for (const auto& [fn, site] : sites->second) {
                try {
                    rule.predicates.emplace(site, compile_condition(expr, names, *fn, *site));
                } catch (const RuleError& error) {
                    if (error.code != "scope") problem = error.code;
                }
            }
            if (rule.predicates.empty()) return problem;
        } catch (const Diagnostic&) {
            return "syntax";
        } catch (const RuleError& error) {
            return error.code;
        }
    }
    erase(id);
    by_line_[line].emplace(id, std::move(rule));
    return {};
}

void BreakpointRules::erase(int id) {
    for (auto row = by_line_.begin(); row != by_line_.end(); ++row) {
        if (row->second.erase(id)) {
            if (row->second.empty()) by_line_.erase(row);
            return;
        }
    }
}

// 같은 줄의 여러 규칙이 서로의 적중 횟수를 바꾸지 않도록 규칙별 상태로 조건과 횟수를 확인한다.
BreakpointMatches BreakpointRules::match(const DebugSite& at, const DebugEvaluate& evaluate) {
    BreakpointMatches result;
    const auto row = by_line_.find({at.pos.file, at.pos.line});
    if (!at.line_entry || row == by_line_.end()) return result;
    for (auto& [id, rule] : row->second) {
        if (!rule.condition.empty()) {
            const auto predicate = rule.predicates.find(at.instruction);
            if (predicate == rule.predicates.end()) continue;
            try {
                if (!evaluate(predicate->second)) continue;
            } catch (const Diagnostic&) {
                if (!rule.warned) result.errors.push_back(id);
                rule.warned = true;
                continue;
            }
        }
        ++rule.count;
        const bool stop = rule.mode == Hit::Exactly ? rule.count == rule.threshold :
                          rule.mode == Hit::From ? rule.count >= rule.threshold : rule.count % rule.threshold == 0;
        if (stop) result.hits.push_back(id);
    }
    return result;
}

} // namespace salus::mir
