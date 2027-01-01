#include "reload_interface.hpp"
#include "mir.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace salus::mir {
namespace {

namespace ast = ::salus;

// 모든 비교는 Position과 파생 값인 Expr::height를 무시한다.
// 재귀 깊이는 파서가 유지하고 제한하는 트리 높이로 묶여 있다.

// Compare parsed TypeExpr structurally while treating T? and Option<T> as identical.
bool same_type(const ast::TypeExpr& a, const ast::TypeExpr& b) {
    using K = ast::TypeExpr::Kind;
    if (a.kind == K::Optional && b.kind == K::Generic && b.base == "Option" && b.args.size() == 1) {
        return a.inner && same_type(*a.inner, b.args[0]);
    }
    if (b.kind == K::Optional && a.kind == K::Generic && a.base == "Option" && a.args.size() == 1) {
        return b.inner && same_type(a.args[0], *b.inner);
    }
    if (a.kind != b.kind || a.is_mut != b.is_mut || a.base != b.base ||
        a.unit != b.unit || a.array_length != b.array_length) {
        return false;
    }
    if (static_cast<bool>(a.inner) != static_cast<bool>(b.inner)) return false;
    if (a.inner && !same_type(*a.inner, *b.inner)) return false;
    return std::ranges::equal(a.args, b.args, same_type);
}

// 이름 있는 초기화 필드와 호출 인자 이름.
bool same_field_name(const ast::FieldName& a, const ast::FieldName& b) {
    return a.name == b.name;
}

bool same_expr(const ast::Expr& a, const ast::Expr& b);
bool same_pattern(const ast::Pattern& a, const ast::Pattern& b);

bool same_range(const std::optional<ast::RangeTypeDeclaration>& a,
                const std::optional<ast::RangeTypeDeclaration>& b) {
    return a.has_value() == b.has_value() && (!a ||
        (same_type(a->base, b->base) && same_expr(a->interval, b->interval)));
}

bool same_type_alias(const std::optional<ast::TypeExpr>& a,
                     const std::optional<ast::TypeExpr>& b) {
    return a.has_value() == b.has_value() && (!a || same_type(*a, *b));
}

bool same_statement(const ast::Statement& a, const ast::Statement& b) {
    return a.kind == b.kind
        && a.is_const == b.is_const
        && a.name == b.name
        && same_type(a.annotation, b.annotation)
        && same_range(a.range_type, b.range_type)
        && same_type_alias(a.type_alias, b.type_alias)
        && static_cast<bool>(a.function) == static_cast<bool>(b.function)
        && (!a.function || same_function_definition(*a.function, *b.function))
        && std::ranges::equal(a.patterns, b.patterns, same_pattern)
        && std::ranges::equal(a.values, b.values, same_expr);
}

bool same_statements(const std::vector<ast::Statement>& a,
                     const std::vector<ast::Statement>& b) {
    return std::ranges::equal(a, b, same_statement);
}

bool same_pattern(const ast::Pattern& a, const ast::Pattern& b) {
    return a.kind == b.kind && a.lo == b.lo && a.hi == b.hi && a.path == b.path
        && a.form == b.form && a.rest == b.rest && a.literal == b.literal
        && a.unit_payload.has_value() == b.unit_payload.has_value()
        && a.contextual_none == b.contextual_none
        && std::ranges::equal(a.fields, b.fields, [](const ast::PatternField& x, const ast::PatternField& y) {
            return x.field.name == y.field.name && same_pattern(x.pattern, y.pattern);
        });
}

bool same_expr(const ast::Expr& a, const ast::Expr& b) {
    // text: 숫자 철자, 디코딩된 문자열, 경로, 메서드, 연산자, 캐스트 타입, 바인더 이름.
    // unit: 단위가 붙은 숫자의 괄호 안 내용.
    // body: Block의 중첩 문장(Scope/Timeout/If의 블록 포함).
    return a.kind == b.kind
        && a.text == b.text
        && a.unit == b.unit
        && a.closure_invocation == b.closure_invocation
        && a.indirect_call == b.indirect_call
        && a.closure_async == b.closure_async
        && a.for_await.has_value() == b.for_await.has_value()
        && a.update_base.has_value() == b.update_base.has_value()
        && a.method_type_argument.has_value() == b.method_type_argument.has_value()
        && (!a.method_type_argument || same_type(*a.method_type_argument, *b.method_type_argument))
        && std::ranges::equal(a.extra_method_type_arguments, b.extra_method_type_arguments, same_type)
        && static_cast<bool>(a.cast_type) == static_cast<bool>(b.cast_type)
        && (!a.cast_type || same_type(*a.cast_type, *b.cast_type))
        && static_cast<bool>(a.path_generic) == static_cast<bool>(b.path_generic)
        && (!a.path_generic || (a.path_generic->base == b.path_generic->base &&
                                a.path_generic->rest == b.path_generic->rest &&
                                std::ranges::equal(a.path_generic->args, b.path_generic->args, same_type)))
        && same_type(a.closure_result, b.closure_result)
        && a.implicit_else == b.implicit_else
        && std::ranges::equal(a.arms, b.arms, [](const ast::MatchArm& x, const ast::MatchArm& y) {
            return x.guard == y.guard && x.value == y.value &&
                std::ranges::equal(x.patterns, y.patterns, same_pattern);
        })
        && std::ranges::equal(a.fields, b.fields, same_field_name)
        && std::ranges::equal(a.argument_labels, b.argument_labels, same_field_name)
        && std::ranges::equal(a.params, b.params, [](const ast::Parameter& x, const ast::Parameter& y) {
            return x.name == y.name && same_type(x.type, y.type);
        })
        && std::ranges::equal(a.args, b.args, same_expr)
        && same_statements(a.body, b.body);
}


bool same_contract(const ast::Contract& a, const ast::Contract& b) {
    return a.kind == b.kind
        && a.binding == b.binding
        && same_expr(a.predicate, b.predicate);
}

bool same_parameter_type(const ast::Parameter& a, const ast::Parameter& b) {
    return same_type(a.type, b.type);
}

bool same_parameter_name(const ast::Parameter& a, const ast::Parameter& b) {
    return a.name == b.name;
}

// 구조체 필드는 순서, 이름, 타입이 모두 같아야 한다.
bool same_field(const ast::Parameter& a, const ast::Parameter& b) {
    return a.name == b.name && a.exported == b.exported && same_type(a.type, b.type);
}

bool same_structure_layout(const ast::Structure& a, const ast::Structure& b) {
    if (a.type_parameter.has_value() != b.type_parameter.has_value() ||
        (a.type_parameter && a.type_parameter->name != b.type_parameter->name)) return false;
    if (!same_range(a.range_type, b.range_type) || !same_type_alias(a.type_alias, b.type_alias) ||
        a.variants.has_value() != b.variants.has_value()) return false;
    if (a.variants && !std::ranges::equal(*a.variants, *b.variants, [](const auto& x, const auto& y) {
            return x.name.name == y.name.name && x.form == y.form && std::ranges::equal(x.fields, y.fields, same_field);
        })) return false;
    return a.exported == b.exported && a.is_test_only == b.is_test_only && a.marker == b.marker &&
        std::ranges::equal(a.fields, b.fields, same_field)
        && a.destructor.has_value() == b.destructor.has_value();
}

bool same_module_header(const ast::Program& a, const ast::Program& b) {
    const auto bindings = [](const ast::Program& program) {
        enum class ImportForm { Module, PublicMember, PrivateMember, Wildcard };
        std::multiset<std::tuple<ImportForm, std::string_view, std::string_view, std::string_view>> names;
        for (const auto& imported : program.imports) {
            if (imported.reexports.empty() && !imported.selective())
                names.emplace(ImportForm::Module, imported.name, "", imported.qualifier());
            for (const auto& item : imported.reexports)
                names.emplace(ImportForm::PublicMember, imported.name, item.member.name, item.binding().name);
            for (const auto& item : imported.selections)
                names.emplace(ImportForm::PrivateMember, imported.name, item.member.name, item.binding().name);
            if (imported.wildcard) names.emplace(ImportForm::Wildcard, imported.name, "", "");
        }
        return names;
    };
    return a.module_name == b.module_name && bindings(a) == bindings(b);
}

// 리로드 호환성에 필요한 외부 계약:
// 이름, async·수신자 여부, 위치별 매개변수 타입, 결과 타입, 계약(종류, 바인더, 술어).
bool same_signature(const ast::Function& a, const ast::Function& b) {
    return a.name == b.name
        && a.uses_receiver_type_parameter == b.uses_receiver_type_parameter
        && a.type_parameter.has_value() == b.type_parameter.has_value()
        && (!a.type_parameter || same_field_name(*a.type_parameter, *b.type_parameter))
        && a.type_bound.has_value() == b.type_bound.has_value()
        && (!a.type_bound || same_field_name(*a.type_bound, *b.type_bound))
        && std::ranges::equal(a.fn_bound_args, b.fn_bound_args, same_type)
        && a.has_receiver() == b.has_receiver() && a.mutable_receiver() == b.mutable_receiver()
        && a.exported == b.exported && a.is_async == b.is_async && a.is_constexpr == b.is_constexpr && a.is_test == b.is_test && a.is_test_only == b.is_test_only && a.trace == b.trace
        && std::ranges::equal(a.params, b.params, same_parameter_type)
        && same_type(a.result, b.result)
        && std::ranges::equal(a.contracts, b.contracts, same_contract);
}

// 매개변수 이름 변경은 본문 편집이다. 이름으로 연결된 슬롯은 별도로 검사한다.
// 전제: same_signature 통과로 매개변수 개수가 같다.
bool same_body(const ast::Function& a, const ast::Function& b) {
    return std::ranges::equal(a.params, b.params, same_parameter_name)
        && same_statements(a.body, b.body);
}

bool contains_local_result_type(const ast::Expr& expr);

bool contains_local_result_type(const std::vector<ast::Statement>& body) {
    return std::ranges::any_of(body, [](const ast::Statement& st) {
        return st.range_type || st.type_alias || (st.function && contains_local_result_type(st.function->body)) ||
            std::ranges::any_of(st.values, [](const ast::Expr& e) { return contains_local_result_type(e); });
    });
}

bool contains_local_result_type(const ast::Expr& expr) {
    return expr.kind == ast::Expr::Kind::AsyncMove || contains_local_result_type(expr.body) ||
        std::ranges::any_of(expr.args, [](const ast::Expr& e) { return contains_local_result_type(e); });
}

// 서명이 다르면 false. 호환되는 async 함수의 본문이 바뀌었으면 이름을 기록한다.
// 소멸자의 이름은 AST에 저장된 그대로 사용한다.
bool compare_function(const ast::Function& running, const ast::Function& fresh,
                      std::set<std::string>& changed) {
    if (!same_signature(running, fresh)) {
        return false;
    }
    // 상수 호출은 검사 시점에 값이 고정된다. 새 본문과 옛 호출자가 같은 값을 본다고
    // 보장하려면 constexpr 본문을 바꾼 뒤에는 다시 컴파일해야 한다.
    if (fresh.is_constexpr && !same_body(running, fresh)) return false;
    if (fresh.result.kind == ast::TypeExpr::Kind::Generic && fresh.result.base == "Result" &&
        fresh.result.args.size() == 1 && fresh.result.args[0].kind == ast::TypeExpr::Kind::Named &&
        fresh.result.args[0].base == "_" &&
        (contains_local_result_type(running.body) || contains_local_result_type(fresh.body)) &&
        !same_body(running, fresh)) {
        // 추론 결과에 지역 범위 타입이나 이름 없는 퓨처가 담길 수 있다. 이전 판의
        // 호출자에서 쓰던 타입·구체화가 새 본문에서도 유효하도록 생산자의 코드를 고정한다.
        return false;
    }
    if (fresh.is_async && !same_body(running, fresh)) {
        changed.insert(fresh.name);
    }
    return true;
}

bool compare_structure(const ast::Structure& running, const ast::Structure& fresh,
                       std::set<std::string>& changed) {
    if (!same_structure_layout(running, fresh)) return false;
    // 소멸자도 일반 함수와 같은 규칙(이름 포함)으로 비교한다.
    return !running.destructor
        || compare_function(*running.destructor, *fresh.destructor, changed);
}

// 선언을 이름으로 대응시키며, 필드 목록과 매개변수 목록 안에서만 소스 순서를 유지한다.
template <typename Decl, typename Compare>
bool compare_by_name(const std::vector<Decl>& running, const std::vector<Decl>& fresh, Compare compare) {
    if (running.size() != fresh.size()) return false;
    std::map<std::string_view, const Decl*> names;
    for (const auto& decl : fresh)
        if (!names.emplace(decl.name, &decl).second) return false;
    for (const auto& decl : running) {
        const auto it = names.find(decl.name);
        if (it == names.end() || !compare(decl, *it->second)) return false;
    }
    return true;
}

} // namespace

bool same_function_definition(const ast::Function& a, const ast::Function& b) {
    return same_signature(a, b) && same_body(a, b)
        && std::ranges::equal(a.defaults, b.defaults, [](const auto& x, const auto& y) {
            return static_cast<bool>(x) == static_cast<bool>(y) &&
                (!x || same_expr(x->default_expression(), y->default_expression()));
        });
}

bool same_constant(const Constant& a, const Constant& b) {
    return same_type(a.type, b.type) && a.exported == b.exported &&
        a.initializer.has_value() == b.initializer.has_value() &&
        (!a.initializer || same_expr(*a.initializer, *b.initializer));
}

bool same_module_layout(const Program& a, const Program& b) {
    return same_module_header(a, b) && compare_by_name(a.structures, b.structures, same_structure_layout) &&
        compare_by_name(a.constants, b.constants, same_constant);
}

bool accepts_named_parameters(const Program& program, const NamedParameters& labels) {
    for (const auto& [key, slots] : labels) {
        const auto fn = std::ranges::find_if(program.functions, [&](const ast::Function& function) {
            return function.pos.file == key.first && function.name == key.second;
        });
        if (fn == program.functions.end()) return false;
        for (const auto& [slot, name] : slots)
            if (slot >= fn->params.size() || fn->params[slot].name != name) return false;
    }
    return true;
}

// 호출자가 결과에 들어가지 않는다고 검사한 인자를 새 본문이 반환하면, 이전 코드는
// 대여 중인 소유자를 이동시킬 수 있다. 출처가 줄거나 제외하지 않은 슬롯이 바뀌는 것은 허용한다.
bool preserves_text_exclusions(const TextParameters& returned, const TextParameters& excluded) {
    for (const auto& [function, slots] : excluded) {
        const auto found = returned.find(function);
        if (found != returned.end() && std::ranges::any_of(slots, [&](std::size_t slot) {
                return found->second.contains(slot);
            })) return false;
    }
    return true;
}

// 이전 판의 술어에서 부를 수 있는 모듈 함수와 암시적 소멸자는 새 판에서도 순수해야 한다.
// 이름이 같은 지역 함수는 이전 판에 고정되므로 이 비교에 넣지 않는다.
bool preserves_pure_targets(const FunctionNames& effectful, const FunctionNames& required) {
    return std::ranges::none_of(required, [&](const auto& function) { return effectful.contains(function); });
}

std::vector<Program> split_reload_interfaces(const std::vector<modules::File>& files) {
    std::vector<Program> parts;
    for (std::uint32_t i = 0; i < files.size(); ++i) parts.push_back(parse(files[i].text, i));
    return parts;
}

bool same_reload_graph(const std::vector<LinkedModule>& a, const std::vector<LinkedModule>& b) {
    return std::ranges::equal(a, b, [](const LinkedModule& x, const LinkedModule& y) {
        return x.name == y.name && x.imports == y.imports && x.reexports == y.reexports &&
            x.selections == y.selections;
    });
}

// 함수 본문의 변화와 호출자·저장된 값의 해석을 바꾸는 인터페이스 변화를 분류한다. 기존 프레임과 안전하게 공존할 판을 고르는 데 쓰인다.
ReloadChanges compare_reload(const salus::Program& running, const salus::Program& fresh) {
    if (!same_module_header(running, fresh)) return {false, {}};
    std::set<std::string> changed;
    const bool compatible =
        compare_by_name(running.constants, fresh.constants, same_constant)
        && compare_by_name(running.functions, fresh.functions,
                        [&changed](const ast::Function& a, const ast::Function& b) {
                            return compare_function(a, b, changed);
                        })
        && compare_by_name(running.structures, fresh.structures,
                           [&changed](const ast::Structure& a, const ast::Structure& b) {
                               return compare_structure(a, b, changed);
                           });
    if (!compatible) {
        return ReloadChanges{false, {}};
    }
    return ReloadChanges{true, std::move(changed)};
}

} // namespace salus::mir
