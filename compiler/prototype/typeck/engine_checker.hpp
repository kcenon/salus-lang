#pragma once

// Modular Checker class declaration split out of engine.cpp.
// Method bodies live in engine_checker_decls.cpp, engine_checker_expr.cpp,
// and engine_checker_calls.cpp.

#include "analysis.hpp"
#include "duration.hpp"
#include "engine_internal.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "modules.hpp"
#include "native_text.hpp"
#include "ownership.hpp"
#include "pattern_coverage.hpp"
#include "scalar_io.hpp"
#include "spatial.hpp"
#include "syntax.hpp"
#include "units.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus::engine_detail {

enum class ModuleCheck { Program, Library, DocLibrary, Editor };

class Checker {
public:
    Checker(const Program& program, Analysis& analysis, const MarkerIdentities* markers = nullptr,
            const Analysis* compiled_cell = nullptr)
        : program_(program), analysis_(analysis), marker_identities_(markers), compiled_cell_(compiled_cell) {}

    void collect_declarations() {
        if (program_.module_name == standard_geometry_module)
            fail(program_.module_pos, "E_MODULE_NAME", "`med.geometry` is reserved for the Salus standard library");
        mm_ = parse_unit("mm", Position{});
        collect_structures();
        collect_signatures();
        collect_constants();
        declarations_collected_ = true;
        finalize_deferred_destructors();
        for (const Function& fn : program_.functions)
            if (!fn.type_parameter) check_parameter_defaults(fn);
    }

    void prepare_cell_signatures() {
        collect_declarations();
        for (const Function& fn : program_.functions)
            if (analysis_.inferred_results.contains(&fn)) infer_result(fn, fn.result.pos);
        // 셀은 모듈의 서명 표를 기준으로 컴파일한다. 셀의 식 제한과 로워링은
        // 이미 로드한 함수 본문에는 적용하지 않는다.
        std::erase_if(analysis_.exprs, [](const auto& entry) { return !entry.second.parameter_default; });
        if (!analysis_.method_instances.empty() || !analysis_.closures.empty()) {
            has_cell_specializations_ = true;
        }
    }

    void check_module(ModuleCheck mode, Callers* callers = nullptr,
                      std::vector<Diagnostic>* diagnostics = nullptr, std::size_t limit = 1, Effects* effects = nullptr);

    FunctionSet restricted_targets() const {
        FunctionSet targets;
        for (const auto& call : restricted_calls_)
            if (std::string_view(call.context) != "REPL call") targets.insert(call.callee);
        return targets;
    }

    FunctionSet required_pure(const Effects& loaded) const {
        if (!uses_frozen_defaults_ && !has_cell_specializations_)
            return reaching_callers(loaded.callees, restricted_targets());
        Callers callees = loaded.callees;
        add_callees(callees);
        return reaching_callers(callees, restricted_targets());
    }

    Type check_cell(const Statement& st, Bindings<BindingType>& scope, const Function& console,
                    const Effects* loaded_effects = nullptr);

    MoveQueries move_queries() const;

    const Callers& callers() const { return callers_; }

    MoveFacts move_facts(const Expr& expr) const;

    void forget_statement(const Statement& st);
    void forget_function(const Function& fn);

private:
    using Scope = Bindings<BindingType>;
    using LocalTypes = Bindings<const StructInfo*>;
    using LocalFunctions = Bindings<const Function*>;
    enum class BindingUse { Unread, Read, Reported };

    struct ClosureCaptureContext {
        ClosureInfo& closure;
        const Scope& outer;
        Scope& locals;
        bool moving;
        const Function* future_parent = nullptr;
        ClosureCaptureContext* enclosing = nullptr;
    };

    struct VectorLoan {
        const BindingType* root;
        std::vector<std::string> fields;
        const VectorLoan* outer;
    };

    const VectorLoan* vector_loan_ = nullptr;

    VectorLoan vector_place(const Expr& e, const Scope& scope) const {
        VectorLoan place{nullptr, {}, vector_loan_};
        const Expr* root = &e;
        while (root->kind == Expr::Kind::Field) {
            place.fields.push_back(field_key(root->text));
            root = &root->args.front();
        }
        if (root->kind == Expr::Kind::Name) place.root = scope.find(root->text);
        return place;
    }

    // 값 바인딩과 별도로, 블록에서 선언한 타입과 함수의 이름을 부모 이름 표 위에 쌓는다.
    // 이름은 안쪽부터 찾으며, 검사가 오류로 끝나도 블록을 벗어나면 부모 표를 복원한다.
    template<class Names>
    struct LocalDeclarations {
        const Names*& active;
        Names names;

        explicit LocalDeclarations(const Names*& scope) : active(scope), names{scope, {}} { active = &names; }
        ~LocalDeclarations() { active = names.parent; }
    };

    enum class InferFlavor { Int, UnitInt, Float };

    struct InferVar {
        std::uint32_t parent = 0; // 유니온-파인드 부모 ID다. 0이면 자신이 루트다.
        std::uint32_t rank = 0;
        std::optional<Type> concrete{};
        bool float_var = false;
        bool unit_int = false;
        bool int_only = false;
        bool bound_to_local = false;
        bool quantity = false;
        Unit unit{};
        Kind default_kind = Kind::Int32;
        Position origin{};
        std::vector<std::uint32_t> sites{};
    };

    struct LiteralSite {
        const Expr* expr = nullptr;     // 바깥 식(Number 또는 단항 `-`)이다.
        const Expr* num_expr = nullptr; // 실제 숫자 리터럴 노드다.
        bool negative = false;
        InferFlavor flavor = InferFlavor::Int;
        Unit unit{};
        bool quantity = false;
        std::uint32_t var = 0;
    };

    struct FloatWidthLink {
        Type lhs;
        Type rhs;
        Type result;
        Position pos{};
    };

    struct DeferredUnary {
        const Expr* expr = nullptr;
        Type operand;
        std::string op;
        Position pos{};
    };

    struct DeferredBinary {
        const Expr* expr = nullptr;
        Type lhs;
        Type rhs;
        Type result;
        std::string op;
        Position pos{};
    };

    struct DeferredCast {
        const Expr* expr = nullptr;
        const Expr* operand = nullptr;
        Type source;
        Type target;
        std::optional<double> special{};
    };

    struct InferCtx {
        std::vector<InferVar> vars{InferVar{}}; // 1-indexed 추론 변수 아레나다.
        std::vector<LiteralSite> literal_sites;
        std::vector<FloatWidthLink> float_width_links;
        std::vector<DeferredUnary> deferred_unaries;
        std::vector<DeferredBinary> deferred_binaries;
        std::vector<DeferredCast> deferred_casts;
        std::vector<const Expr*> recorded_exprs;
        std::vector<const Statement*> recorded_locals;
        std::vector<const Pattern*> recorded_patterns;
        std::vector<ClosureInfo*> recorded_closures;
        std::vector<StructInfo*> recorded_future_structs;
        std::unordered_map<const VariantInfo*, const StructInfo*> variant_owners;
        bool finalizing = false;
        bool is_top_level = false;
    };

    struct InferScope {
        Checker& checker;
        InferCtx ctx{};
        InferCtx* previous;
        explicit InferScope(Checker& c) : checker(c), previous(std::exchange(c.infer_ctx_, &ctx)) {
            ctx.is_top_level = previous == nullptr;
        }
        ~InferScope() { checker.infer_ctx_ = previous; }
        bool is_top_level() const noexcept { return ctx.is_top_level; }
    };

    // 현재 반복문을 대상으로 하는 break의 요약이다. `loop`만 `break 값`을 받고, 그 값들의 타입이 `loop` 식의 타입이 된다.
    struct LoopBreaks {
        bool any = false;                 // 이 반복문을 끝내는 break가 있다.
        bool takes_value = false;         // `loop`이다.
        const Type* expect = nullptr;     // `loop` 식이 놓인 자리의 기대 타입이다.
        bool expect_is_cast_hint = false; // 기대 타입이 바깥 `as` 캐스트 대상에서 온 문맥 힌트일 뿐인가다.
        std::size_t level = 0;            // 본문 블록의 스코프 깊이다. 값이 본문 지역을 빌리면 안 된다.
        std::optional<Type> value{};      // 값 있는 break가 정한 타입이다.
        std::optional<Position> bare{};   // 처음 만난 값 없는 break의 위치다.
        std::optional<Position> valued{}; // 처음 만난 값 있는 break의 위치다.
    };

    // 바깥 문맥의 루프·술어를 검사하는 중이어도 새 함수는 독립된 제어 흐름과 효과 검사 상태에서 시작한다.
    // 지역 함수는 선언 위치의 타입과 함수 이름을 보며, 값 바인딩은 check_body가 새 스코프에서 검사한다.
    struct FunctionBodyContext {
        Checker& checker;
        const Function* function;
        const Expr* immediate;
        const Expr* discarded_call;
        const Scope* predicate;
        const LocalTypes* local_types;
        const LocalFunctions* local_functions;
        const MethodTypeBinding* type_binding;
        ClosureCaptureContext* captures;
        LoopBreaks* loop;
        int depth;
        bool contract;
        bool phi_map;
        const Expr* scoped_spawn_call;
        bool owns;
        bool closure;
        bool cell;
        FunctionBodyContext(Checker& c, const Function& fn, bool is_closure = false, bool local_default = false)
            : checker(c), function(std::exchange(c.current_function_, &fn)),
              immediate(std::exchange(c.immediate_, nullptr)), discarded_call(std::exchange(c.discarded_call_, nullptr)),
              predicate(std::exchange(c.predicate_outer_, nullptr)),
              local_types(c.local_types_), local_functions(c.local_functions_),
              type_binding(std::exchange(c.type_binding_, c.body_type_binding(fn, is_closure || local_default))),
              captures(std::exchange(c.closure_captures_, nullptr)),
              loop(std::exchange(c.loop_break_, nullptr)),
              depth(std::exchange(c.scope_depth_, 0)),
              contract(std::exchange(c.in_contract_, false)), phi_map(std::exchange(c.in_phi_map_, false)),
              scoped_spawn_call(std::exchange(c.scoped_spawn_call_, nullptr)),
              owns(std::exchange(c.uses_owned_, false)),
              closure(std::exchange(c.in_closure_, is_closure)), cell(std::exchange(c.in_cell_, false)) {
            if (!is_closure && (!fn.local || fn.type_parameter) && !local_default) {
                c.local_types_ = nullptr;
                c.local_functions_ = nullptr;
            }
        }
        ~FunctionBodyContext() {
            checker.current_function_ = function;
            checker.immediate_ = immediate;
            checker.discarded_call_ = discarded_call;
            checker.predicate_outer_ = predicate;
            checker.local_types_ = local_types;
            checker.local_functions_ = local_functions;
            checker.type_binding_ = type_binding;
            checker.closure_captures_ = captures;
            checker.loop_break_ = loop;
            checker.scope_depth_ = depth;
            checker.in_contract_ = contract;
            checker.in_phi_map_ = phi_map;
            checker.scoped_spawn_call_ = scoped_spawn_call;
            checker.uses_owned_ = owns;
            checker.in_closure_ = closure;
            checker.in_cell_ = cell;
        }
    };

    // 태스크 본문이나 술어는 새로운 제어 흐름 경계를 시작한다. 그 안의 루프는
    // 여전히 자신의 점프를 스스로 처리할 수 있다.
    struct LoopTarget {
        LoopBreaks*& target;
        LoopBreaks* previous;
        LoopTarget(LoopBreaks*& current, LoopBreaks* next) : target(current), previous(std::exchange(current, next)) {}
        ~LoopTarget() { target = previous; }
    };

    // -- 선언 -------------------------------------------------------

    bool in_test_only_function() const {
        return checking_test_only_decl_ ||
            (current_function_ &&
             (current_function_->is_test || current_function_->is_test_only ||
              test_only_locals_.contains(current_function_)));
    }

    bool in_test_context(std::uint32_t file) const {
        if (in_cell_ || in_test_only_function()) return true;
        const std::uint32_t active_file = current_function_ ? current_function_->pos.file : file;
        const std::string& mod_name =
            (active_file != 0 && active_file < program_.modules.size())
                ? program_.modules[active_file].name
                : program_.module_name;
        return is_dev_module_name(mod_name);
    }

    struct TestOnlyDeclScope {
        const Checker& checker;
        bool previous;
        TestOnlyDeclScope(const Checker& c, bool on)
            : checker(c), previous(std::exchange(c.checking_test_only_decl_, on)) {}
        ~TestOnlyDeclScope() { checker.checking_test_only_decl_ = previous; }
    };

    const StructInfo* check_test_only_type(const StructInfo* info, Position pos) const {
        if (info && info->decl && info->decl->is_test_only && !in_test_context(pos.file)) {
            fail(pos, "E_PROFILE", "cannot use #[test_only] type `" + info->decl->name + "` in product code [CL-20]");
        }
        return info;
    }

    const MethodTypeBinding* body_type_binding(const Function& fn, bool nested) const {
        const auto found = analysis_.method_bindings.find(&fn);
        if (found != analysis_.method_bindings.end()) return found->second;
        return nested || fn.local ? type_binding_ : nullptr;
    }

    const MethodTypeBinding* active_type_binding() const {
        const auto* binding = type_binding_;
        if (binding && local_types_ && local_types_->find(binding->parameter)) return nullptr;
        return binding;
    }

    Type resolve_type(const TypeExpr& ref) const { return resolve_type(ref, ref.pos, 0); }
    Type resolve_type(const TypeExpr& expr, Position pos, int rank = 0) const;

    struct StructureFieldContext {
        const Checker& checker;
        const LocalTypes* previous_locals;
        const MethodTypeBinding* previous_binding;

        StructureFieldContext(const Checker& c, const MethodTypeBinding& binding)
            : checker(c), previous_locals(std::exchange(c.local_types_, nullptr)),
              previous_binding(std::exchange(c.type_binding_, &binding)) {}
        ~StructureFieldContext() {
            checker.type_binding_ = previous_binding;
            checker.local_types_ = previous_locals;
        }
    };

    NamedType named_type() const {
        return [this](const std::string& path, Position pos, TypeLookup lookup) { return nominal(path, pos, lookup); };
    }

    // -- 모듈 사이의 이름 ---------------------------------------------
    //
    // 한정하지 않은 구조체·열거형 이름은 그 표기가 있는 소스의 선언만 가리킨다. `한정자::Name`은 그 소스가 직접
    // 가져온 모듈의 `export struct`·`export enum`이다. 타입의 식별은 선언 하나(StructInfo)이므로, 다른 모듈을
    // 거쳐 받은 값도 정의 모듈의 타입을 유지하고, 다이아몬드로 두 번 보이는 모듈도 같은 선언을 가리킨다.

    std::optional<std::uint32_t> linked_import(const std::string& qualifier, Position pos) const {
        if (program_.modules.empty()) return std::nullopt;
        const auto& imports = program_.modules.at(pos.file).imports;
        const auto target = imports.find(qualifier);
        return target == imports.end() ? std::nullopt : std::optional{target->second};
    }

    const Import* unloaded_import(const std::string& qualifier) const {
        if (!program_.modules.empty() && !program_.standard_geometry_only) return nullptr;
        for (const Import& imported : program_.imports) {
            if (imported.reexports.empty() && !imported.selective() && !is_library_import(imported.name) &&
                imported.qualifier() == qualifier)
                return &imported;
        }
        return nullptr;
    }

    // 한정자가 file이 직접 가져온 로컬 모듈이면 그 모듈 번호다. 다른 소스가 가져온 모듈은 보이지 않는다.
    // 로더를 거치지 않은 소스(REPL, 영향 분석, 편집기 탐색)에서 로컬 import의 한정자를 쓰면 다른 이름으로
    // 해석하지 않고 거부한다.
    std::optional<std::uint32_t> imported_module(const std::string& qualifier, const std::string& path,
                                                 Position pos) const {
        if (const auto target = linked_import(qualifier, pos)) return target;
        if (const auto* imported = unloaded_import(qualifier))
            fail(pos, "E_MODULE_UNSUPPORTED",
                 "`" + path + "` uses local module `" + imported->name +
                     "`, which this command does not load; check, run, build or test the source file by its path");
        return std::nullopt;
    }

    std::string resolve_concept_key(std::uint32_t file, const std::string& name, Position pos) const {
        if (const auto sep = name.find("::"); sep != std::string::npos) {
            const std::string qualifier = name.substr(0, sep);
            const std::string member = name.substr(sep + 2);
            if (const auto target = imported_module(qualifier, name, pos)) {
                return scoped_name(*target, member);
            }
        }
        return scoped_name(file, name);
    }

    std::string direct_import_hint(const std::string& qualifier, Position pos) const;

    std::string member_key(std::uint32_t target, const std::string& name, LinkedExport::Kind kind) const {
        const auto [file, member] = modules::member_origin(program_.modules, target, name, kind);
        return scoped_name(file, member);
    }

    // `한정자::name`이 가리키는 다른 모듈의 공개 구조체·열거형이다. 한정자가 이 소스의 로컬 import가 아니면 nullptr.
    const StructInfo* foreign_type(const std::string& qualifier, const std::string& name, const std::string& path,
                                   Position pos) const;

    const StructInfo* selected_type(const std::string& name, Position pos) const {
        const auto* selected = modules::selected_member(program_.modules, pos.file, name);
        if (selected && selected->kind == LinkedExport::Kind::Type)
            return &analysis_.structures.at(scoped_name(selected->owner, selected->member));
        return nullptr;
    }

    const Constant* named_constant(const Expr& e) const;

    void collect_constants() {
        for (const Constant& constant : program_.constants) {
            const auto key = scoped_name(constant.pos.file, constant.name);
            if (constant.name == "assert" || analysis_.functions.contains(key) || analysis_.structures.contains(key) ||
                !constants_.emplace(key, &constant).second)
                fail(constant.pos, "E_NAME", "constant `" + constant.name + "` conflicts with another declaration in this module");
        }
        for (const Constant& constant : program_.constants) evaluate_constant(constant, constant.pos);
    }

    ExprInfo evaluate_constant(const Constant& constant, Position use);

    std::optional<Kind> builtin_nonfinite(const Expr& e) const {
        if ((e.text == "f64::NAN" || e.text == "f64::INFINITY") && !imported_module("f64", e.text, e.pos))
            return Kind::Number;
        if (e.text == "f32::NAN" && !imported_module("f32", e.text, e.pos)) return Kind::Float32;
        return std::nullopt;
    }

    std::optional<double> explicit_f64_nonfinite(const Expr& expression) const;

    bool builtin_duration_constructor(const Expr& e) const {
        return e.kind == Expr::Kind::Call && !e.closure_invocation && e.text == "Duration::from_secs_f64" &&
               !imported_module("Duration", e.text, e.pos) && !nominal("Duration", e.pos);
    }

    static bool constexpr_arithmetic(std::string_view op) {
        return op == "+" || op == "-" || op == "*" || op == "/" || op == "%";
    }

    bool is_constexpr_cast_target(const Type& target, const Expr& operand) const {
        if (target.is_borrowed_value() || target.kind == Kind::Phi) return false;
        switch (target.kind) {
        case Kind::Int8:
        case Kind::Int16:
        case Kind::UInt8:
        case Kind::UInt16:
        case Kind::UInt32:
        case Kind::UInt64:
        case Kind::USize:
        case Kind::Char:
            return !target.quantity;
        case Kind::Int32:
        case Kind::Int64:
        case Kind::Float32:
            return true;
        case Kind::Number:
            return !target.quantity || explicit_f64_nonfinite(operand).has_value();
        default:
            return false;
        }
    }

    bool is_bound_type_parameter(std::string_view name) const {
        const auto* binding = type_binding_;
        if (!binding) return false;
        if (local_types_ && local_types_->find(binding->parameter)) return false;
        return binding->find(compact(name)) != nullptr;
    }

    bool constexpr_cast(const Expr& e) const {
        if (e.kind != Expr::Kind::Cast || e.args.size() != 1 || !e.cast_type) return false;
        if (e.cast_type->kind == TypeExpr::Kind::Named && is_bound_type_parameter(e.cast_type->base)) return false;
        try {
            return is_constexpr_cast_target(resolve_type(*e.cast_type, e.pos), e.args.front());
        } catch (const Diagnostic&) {
            return false;
        }
    }

    void require_constant_expression(const Expr& e, const Scope* locals = nullptr) const;

    static bool constexpr_scalar(const Type& type) {
        return type.kind == Kind::Int8 || type.kind == Kind::Int16 ||
               type.kind == Kind::Int32 || type.kind == Kind::Int64 || is_unsigned_integer(type.kind) ||
               type.kind == Kind::Bool || type.kind == Kind::Char ||
               type.kind == Kind::Number || type.kind == Kind::Float32 ||
               type.kind == Kind::RangeValue || is_terminology_code(type.kind) ||
               (type.kind == Kind::Text && !type.owned_text);
    }

    void require_constexpr_statements(const std::vector<Statement>& body) const {
        for (const Statement& statement : body) {
            using S = Statement::Kind;
            if ((statement.kind == S::Let && !statement.is_mutable && !statement.is_const) ||
                statement.kind == S::Return || statement.kind == S::Tail || statement.kind == S::Expression) {
                for (const auto& value : statement.values) require_constexpr_expression(value);
            } else {
                fail(statement.pos, "E_TYPE", "constexpr fn supports immutable let bindings, return and pure expressions");
            }
        }
    }

    void require_constexpr_expression(const Expr& e) const;

    void check_constant_call(const Function& fn, Position at);

    Type check_constant_value(const Expr& expr, const Scope& scope, const Type& expected) {
        const bool previous = std::exchange(checking_constant_value_, true);
        InferScope infer_scope(*this);
        try {
            const Type actual = check_expected(expr, scope, expected);
            bool unit_mismatch = false;
            bool preserve_unit_mismatch_kind = false;
            if (contains_infer_var(actual)) {
                if (!try_unify(expected, actual, expr.pos, &unit_mismatch) &&
                    unit_mismatch && actual.is_numeric_var() && !expected.is_numeric_var() &&
                    (expected.kind == Kind::Float32 || expected.kind == Kind::Number ||
                     expected.kind == Kind::Int32 || expected.kind == Kind::Int64)) {
                    preserve_unit_mismatch_kind = true;
                }
            }
            Type resolved = actual;
            finalize_inference(nullptr, &resolved, expr.pos);
            if (preserve_unit_mismatch_kind) {
                resolved.kind = expected.kind;
                resolved.infer_var = 0;
            }
            checking_constant_value_ = previous;
            return resolved;
        } catch (...) {
            checking_constant_value_ = previous;
            throw;
        }
    }

    bool i32_constant_tree(const Expr& e) const {
        const auto& info = analysis_.exprs.at(&e);
        if (resolve_type_vars(info.type).kind != Kind::Int32) return false;
        if (info.i32_literal) return true;
        return (e.kind == Expr::Kind::Unary || e.kind == Expr::Kind::Binary) &&
            std::ranges::all_of(e.args, [&](const Expr& arg) { return i32_constant_tree(arg); });
    }

    struct ConstantScope {
        const ConstantScope* parent = nullptr;
        std::map<std::string, ExprInfo> locals;

        const ExprInfo* find(const std::string& name) const {
            if (const auto local = locals.find(name); local != locals.end()) return &local->second;
            return parent ? parent->find(name) : nullptr;
        }
    };

    struct ConstantReturn {
        ExprInfo value;
    };

    ExprInfo fold_constant(const Expr& e) const {
        std::size_t remaining = 100'000;
        return fold_constant(e, ConstantScope{}, remaining);
    }

    ExprInfo fold_constant_call(const Expr& e, const ExprInfo& info,
                                const ConstantScope& scope, std::size_t& remaining) const;

    ExprInfo fold_constant_body(const std::vector<Statement>& body, ConstantScope& scope,
                                std::size_t& remaining) const {
        for (const auto& statement : body) {
            using S = Statement::Kind;
            auto value = statement.values.empty() ? ExprInfo{} : fold_constant(statement.values.front(), scope, remaining);
            if (statement.kind == S::Return) throw ConstantReturn{std::move(value)};
            if (statement.kind == S::Tail) return value;
            if (statement.kind == S::Let) scope.locals.emplace(statement.name, std::move(value));
        }
        return {};
    }

    static bool constant_compare(std::string_view op, const ExprInfo& left, const ExprInfo& right) {
        if (left.i8_literal) return compare_numbers(op, *left.i8_literal, *right.i8_literal);
        if (left.i16_literal) return compare_numbers(op, *left.i16_literal, *right.i16_literal);
        if (left.i32_literal) return compare_numbers(op, *left.i32_literal, *right.i32_literal);
        if (left.i64_literal) return compare_numbers(op, *left.i64_literal, *right.i64_literal);
        if (left.char_literal) return compare_numbers(op, *left.char_literal, *right.char_literal);
        if (left.f32_literal) return compare_numbers(op, *left.f32_literal, *right.f32_literal);
        if (left.unsigned_literal) return compare_numbers(op, *left.unsigned_literal, *right.unsigned_literal);
        if (const auto* number = std::get_if<float>(&left.constant_scalar))
            return compare_numbers(op, *number, std::get<float>(right.constant_scalar));
        if (const auto* number = std::get_if<double>(&left.constant_scalar))
            return compare_numbers(op, *number, std::get<double>(right.constant_scalar));
        return (left.constant_scalar == right.constant_scalar) == (op == "==");
    }

    ExprInfo fold_constant(const Expr& e, const ConstantScope& scope, std::size_t& remaining) const;

    static GenericEnumKey generic_enum_key(const Type& payload, const StructInfo* error = nullptr) {
        const auto& raw_leaf = leaf_type(payload);
        const auto& leaf = (raw_leaf.kind == Kind::Phi && raw_leaf.element) ? leaf_type(*raw_leaf.element) : raw_leaf;
        // 셀마다 위치가 다시 시작한다. 지역 명목 타입이나 좌표 표지는 같은 철자와
        // 행·열이더라도 선언의 식별자를 공유하지 않는다. 중첩 Result는 이미 intern한 타입을 참조한다.
        return {type_identity(payload), leaf.struct_info(), leaf.frame.marker.get(), leaf.target.marker.get(), error};
    }

    static std::vector<GenericEnumKey> tuple_key(const std::vector<Type>& fields) {
        std::vector<GenericEnumKey> key;
        key.reserve(fields.size());
        for (const Type& field : fields) key.push_back(generic_enum_key(field));
        return key;
    }

    const StructInfo& tuple_type(std::vector<Type> fields, Position pos) const;

    const StructInfo* explicit_result(const Type& success, const Type& error, Position pos) const;

    static bool storable_option_payload(const Type& payload) {
        const Type& leaf = leaf_type(payload);
        return leaf.kind != Kind::Void && leaf.kind != Kind::Never &&
            leaf.kind != Kind::Closure && leaf.kind != Kind::TaskScope &&
            !leaf.is_borrowed() && !is_sync_guard(leaf) &&
            !unresolved_result(leaf);
    }

    const StructInfo& option_type(const Type& payload, Position pos) const;

    const StructInfo* vector_type_of(const Type& element, Position pos) const;

    const StructInfo& arc_type(const Type& payload, Position pos) const;
    const StructInfo& box_type(const Type& payload, Position pos) const;
    const StructInfo& mutex_type(const Type& payload, Position pos) const;
    const StructInfo& mutex_guard_type(const Type& payload, Position pos) const;
    const StructInfo& rwlock_type(const Type& payload, Position pos) const;
    const StructInfo& rwlock_read_guard_type(const Type& payload, Position pos) const;
    const StructInfo& rwlock_write_guard_type(const Type& payload, Position pos) const;

    std::vector<GenericEnumKey> generic_args_key(const std::vector<Type>& arguments) const {
        std::vector<GenericEnumKey> out;
        out.reserve(arguments.size());
        for (const auto& arg : arguments) out.push_back(generic_enum_key(arg));
        return out;
    }

    const StructInfo& structure_instance(const StructInfo& origin, std::vector<Type> arguments, Position pos) const;
    const StructInfo& structure_instance(const StructInfo& origin, Type argument, Position pos) const {
        std::vector<Type> one;
        one.push_back(std::move(argument));
        return structure_instance(origin, std::move(one), pos);
    }

    // 타입 표기 `Name` 또는 `한정자::Name`을 path가 있는 위치(pos.file)에서 해석한다. 사용자 타입이 아니면 nullptr.
    const StructInfo* nominal(const std::string& path, Position pos, TypeLookup lookup = TypeLookup::Ordinary) const;
    const StructInfo* nominal_generic(const std::string& base, const std::vector<TypeExpr>& args, Position pos,
                                      TypeLookup lookup = TypeLookup::Ordinary) const;
    const Type& resolve_type_alias(StructInfo& info, Position use_pos) const;
    const StructInfo* unwrap_alias_struct(const StructInfo* info, Position pos) const;
    void require_exported_alias_target_visible(const Type& type, Position at, const std::string& alias_name) const;

    // 직접 가져온 모듈이 name이라는 공개 구조체·열거형을 내보내면 한정한 표기를 알려 준다. 비공개 타입과
    // 간접으로 연결된 모듈의 이름은 드러내지 않는다.
    std::string imported_type_hint(std::uint32_t file, const std::string& name) const {
        if (program_.modules.empty()) return {};
        std::string hint;
        for (const auto& [qualifier, target] : program_.modules.at(file).imports) {
            const auto it = analysis_.structures.find(member_key(target, name, LinkedExport::Kind::Type));
            if (it != analysis_.structures.end() && it->second.decl->exported)
                hint += (hint.empty() ? "; an imported module exports it as `" : "` or `") + qualifier + "::" + name;
        }
        return hint.empty() ? hint : hint + "`";
    }

    static bool is_identifier(std::string_view text) {
        return !text.empty() && std::ranges::all_of(text, is_word_char);
    }

    // 진단에서 file의 작성자가 이 타입을 쓰는 표기다. 직접 가져온 모듈의 타입은 한정자를 붙이고, 이 파일에서
    // 이름을 쓸 수 없는 타입은 정의 모듈의 전체 이름으로 쓴다.
    std::string spelled(const StructInfo& info, std::uint32_t file) const;

    std::string module_of(const StructInfo& info) const {
        if (!info.module.empty()) return "module `" + info.module + "`";
        return program_.module_name.empty() ? std::string("the entry source") : "module `" + program_.module_name + "`";
    }

    // 다른 모듈의 비공개 구조체·열거형 값이 그 모듈 밖의 식에 나타나지 않게 한다. 배열은 원소 타입까지 본다.
    // 공개 구조체 안의 비공개 필드 타입은 그 구조체를 통째로 넘기는 일을 막지 않는다. 값이 그 타입으로
    // 드러나는 지점(다른 모듈의 함수 서명, 필드 읽기, 변형의 생성과 분해)에서만 부른다.
    void require_visible(const Type& type, Position at, const std::string& what) const;

    // 소멸자 호출 가능성을 셀 때는 배열의 원소 타입까지 내려간다. 길이가 0인 배열에는 실제로 해제할 원소가 없다.
    const std::vector<const Function*>* destructors_of(const Type& type) const {
        const Type* t = &type;
        while (t->kind == Kind::Array ||
               ((t->kind == Kind::Cell || t->kind == Kind::Channel || t->kind == Kind::Phi) && t->element)) {
            if (t->kind == Kind::Array && t->length == 0) return nullptr;
            t = t->element.get();
        }
        return t->kind == Kind::Struct ? &t->structure->destructors : nullptr;
    }

    void resolve_layout(StructInfo& info, int nesting) const;
    void drain_indirection_layouts() const;
    void propagate_cyclic_layout_traits() const;
    void finalize_deferred_destructors();

    void collect_fields(FieldLayout& layout, const std::vector<Parameter>& fields, const std::string& name) const {
        for (const Parameter& field : fields) {
            if (!field.name.empty() && !layout.field_indices.emplace(field.name, layout.fields.size()).second)
                fail(field.pos, "E_NAME", "duplicate field `" + field.name + "` in `" + name + "`");
            Type type = resolve_type(field.type);
            if (type.kind == Kind::Void) fail(field.pos, "E_TYPE", "a field cannot have type void");
            if (type.kind == Kind::Slice)
                fail(field.pos, "E_TYPE", "a field cannot have slice type `" + type_text(type) + "`");
            layout.fields.push_back(std::move(type));
        }
    }

    template<class Pred>
    static bool type_contains_matching(const Type& t, const Pred& pred, std::unordered_set<const StructInfo*>& seen) {
        if (pred(t)) return true;
        if (t.element && type_contains_matching(*t.element, pred, seen)) return true;
        if (!t.structure || !seen.insert(t.structure).second) return false;
        if (const Type* vec_elem = t.structure->vector_element(); vec_elem && type_contains_matching(*vec_elem, pred, seen))
            return true;
        if (const Type* sp = t.structure->sync_payload(); sp && type_contains_matching(*sp, pred, seen))
            return true;
        if (const Type* aliased = t.structure->aliased_type(); aliased && type_contains_matching(*aliased, pred, seen))
            return true;
        if (const BoundedRange* br = t.structure->bounded_range(); br && type_contains_matching(br->base, pred, seen))
            return true;
        for (const Type& f : t.structure->fields)
            if (type_contains_matching(f, pred, seen)) return true;
        for (const Type& a : t.structure->all_type_arguments())
            if (type_contains_matching(a, pred, seen)) return true;
        for (const VariantInfo& v : t.structure->variants)
            for (const Type& f : v.fields)
                if (type_contains_matching(f, pred, seen)) return true;
        return false;
    }

    static bool is_reserved_primitive_or_builtin(std::string_view name) {
        return is_reserved_builtin_type_name(name);
    }

    static void require_user_structure_name(const std::string& name, Position pos) {
        if (is_reserved_primitive_or_builtin(name))
            fail(pos, "E_NAME", "type `" + name + "` conflicts with a built-in type");
    }

    static void check_reserved_type_parameter_name(const FieldName& tp, std::string_view kind_label) {
        if (is_reserved_type_parameter_name(tp.name)) {
            const char first = kind_label.empty()
                ? 't' : static_cast<char>(std::tolower(static_cast<unsigned char>(kind_label.front())));
            const std::string_view article =
                (first == 'a' || first == 'e' || first == 'i' || first == 'o' || first == 'u') ? "an " : "a ";
            fail(tp.pos, "E_NAME",
                 "choose " + std::string(article) + std::string(kind_label) +
                     " type parameter distinct from built-in types");
        }
    }

    template<class Scalar>
    static RangeBounds<Scalar> checked_bounds(Scalar lower, Scalar upper, const Expr& interval) {
        const bool inclusive = is_inclusive_range(interval.text);
        if (lower > upper || (lower == upper && !inclusive))
            fail(interval.pos, "E_TYPE", "a range type must contain at least one value");
        return {lower, upper, inclusive};
    }

    static float parse_float32_bound(const Expr& e, const Type& base);

    BoundedRange resolve_bounded_range(const RangeTypeDeclaration& declaration) const;

    void collect_structures();

    // 같은 AST 선언을 다시 검사해도 같은 명목 타입이 되어야 한다. 재검사에서는 이미 만든
    // 선언을 현재 이름 표에 넣고, 다른 선언의 같은 철자와는 합치지 않는다.
    void declare_local_structure(const Statement& statement, LocalTypes& scope);

    void collect_signatures();
    static std::string impl_receiver_spelling(const ImplDecl& impl_decl);
    void check_cloneable_type(const Type& t, Position pos, bool phi_context = false,
                              std::unordered_set<const StructInfo*>* seen = nullptr);
    bool match_impl_type_args(const ImplDecl& impl_decl, const StructInfo& target,
                              std::vector<Type>& matched_out) const;
    std::vector<std::pair<std::string, Type>> resolve_impl_assoc_types(
        const ImplDecl& impl_decl, const MethodTypeBinding* target_binding,
        const StructInfo* self_struct, Position call_pos) const;

    // 서명은 호출 이름이 아니라 선언 주소에 연결한다. 블록마다 이름이 같거나 모듈 함수를
    // 가리는 함수도 각 선언 위치에서 해석한 매개변수 타입과 Result 추론 상태를 유지한다.
    void collect_signature(const Function& fn);

    // 본문과 기본식을 검사하기 전에 이름을 넣어 자기 재귀를 허용한다. 뒤따르는 선언은
    // 아직 이름 표에 없으며, 호출되지 않는 지역 함수도 선언에 도달하면 검사한다.
    void declare_local_function(const Function& fn, LocalFunctions& names);

    void check_main();

    void check_parameter_defaults(const Function& fn) {
        if (fn.defaults.empty()) return;
        for (std::size_t i = 0; i < fn.defaults.size(); ++i) {
            if (!fn.defaults[i]) continue;
            check_default(*fn.defaults[i], fn, i, fn.defaults[i]->pos);
        }
    }

    // 기본식은 선언의 이름 공간에서 인자 없는 합성 함수로 검사한다. 슬롯 타입을 먼저
    // 고정하고 검사 중인 식을 별도로 표시해 생략 호출 사이의 순환을 이미 검사한 값과 구별한다.
    void check_default(const Function& value, const Function& owner, std::size_t slot, Position at);

    // -- 본문 -------------------------------------------------------------

    static const Expr& single_value(const Statement& st) {
        if (st.values.size() != 1) {
            fail(st.pos, "E_TYPE", "malformed statement: exactly one expression was expected");
        }
        return st.values.front();
    }

    // 문자열을 반환하는 피호출자는 그 결과의 대여 출처가 필요할 때 먼저 검사할 수 있다.
    // 검사 도중의 재귀 호출이나 문서에서 생략한 본문은 출처 미확인 상태로 남긴다.
    void check_function_body(const Function& fn);

    void check_body(const Function& fn);

    void remember_diagnostic_origin(const Function& fn) {
        if (!diagnostic_origin_) diagnostic_origin_ = &fn;
    }

    static bool unresolved_result(const Type& type) {
        const Type& r = type.referent();
        return is_checked_result(r) && r.structure->is_inferred_result();
    }

    static bool bare_result_variant(std::string_view name) { return name == "Ok" || name == "Err"; }

    struct ResultShadowing {
        bool ok;
        bool err;
        bool qualified_module;
        bool qualified_ok;
        bool qualified_err;

        void bind(std::string_view name) {
            if (name == "Ok") ok = true;
            if (name == "Err") err = true;
        }
        void bind(const Pattern& pattern) {
            if (pattern.kind == Pattern::Kind::Binding) bind(pattern.path);
            for (const PatternField& field : pattern.fields) bind(field.pattern);
        }
        bool hides(std::string_view name) const { return name == "Ok" ? ok : err; }
        bool hides_qualified(std::string_view name) const {
            return qualified_module || (name == "Result::Ok" ? qualified_ok : qualified_err);
        }
    };

    ResultShadowing result_shadowing(const Scope& scope, Position at) const;

    // 다른 갈래의 구체 Result를 먼저 읽어야 생성자 페이로드에 타입을 줄 수 있다.
    // 분기 안에서 같은 이름을 선언하면 일반 호출을 생성자로 분류하지 않는다.
    static bool needs_result_context(const Expr& expression, ResultShadowing shadowing);

    void infer_result_from(const Type& expected, const Type& actual, Position at) {
        if (!unresolved_result(expected) || !is_checked_result(actual) || unresolved_result(actual)) return;
        require_signature_type(result_error_type(*expected.struct_info()), result_error_type(*actual.struct_info()), at,
                               "inferred Result error type");
        finish_result(materialize_default(result_success_type(*actual.struct_info()), at), at);
    }

    // 서명과 먼저 확인한 식이 같은 임시 Result를 가리킨다. 그 레이아웃을 제자리에서
    // 확정해야 이전 Err의 타입과 새 Ok 페이로드·소멸자 정보가 함께 유지된다.
    void finish_result(const Type& success, Position pos);

    enum class Inference { Checking, Complete, Failed };

    void infer_result(const Function& fn, Position at);

    void check_predicate(const Expr& predicate, const Scope& scope) {
        const LoopTarget boundary(loop_break_, nullptr);
        const bool previous = std::exchange(in_contract_, true);
        const Scope* outer = std::exchange(predicate_outer_, &scope);
        const Type type = check_expr(predicate, scope);
        predicate_outer_ = outer;
        in_contract_ = previous;
        require_assignable(simple_type(Kind::Bool), type, predicate.pos, "contract predicate");
    }

    void note_call(const Function& callee, Position at, std::string display_name = {}) {
        if (in_cell_) restricted_calls_.push_back({at, &callee, "REPL call", display_name});
        // 콘솔 셀에는 호출자가 없다. 검사된 모듈의 효과 그래프를 셀 간에 유지한다.
        if (!in_cell_ && current_function_) callers_[&callee].push_back(current_function_);
        if (in_phi_map_) restricted_calls_.push_back({at, &callee, "Phi.map closure", std::move(display_name)});
        else if (in_contract_) restricted_calls_.push_back({at, &callee, "contract predicate", std::move(display_name)});
    }

    void note_drops(const Type& type, Position at) {
        if (const auto* targets = destructors_of(type)) {
            for (const Function* dtor : *targets) note_call(*dtor, at);
        }
    }

    // 관찰 가능한 연산에서 거꾸로 추적한다. 이렇게 하면 상호 재귀 보조 함수와 전방 선언된
    // 보조 함수, 암묵적 소멸자의 간접 효과도 찾는다.
    void add_callees(Callers& callees) const {
        for (const auto& [callee, sources] : callers_)
            for (const auto* caller : sources) callees[caller].push_back(callee);
    }

    Effects module_effects(const Effects* loaded = nullptr) const {
        const auto with_loaded = [&](const FunctionSet& direct, FunctionSet Effects::*category) {
            if (!loaded) return reaching_callers(callers_, direct);
            FunctionSet known = loaded->*category;
            known.insert(direct.begin(), direct.end());
            return reaching_callers(callers_, known);
        };
        return {with_loaded(writes_output_, &Effects::output), with_loaded(reads_input_, &Effects::input),
                with_loaded(task_effects_, &Effects::tasks), with_loaded(live_io_effects_, &Effects::live_io),
                with_loaded(cell_writes_, &Effects::cell_writes), with_loaded(ffi_effects_, &Effects::ffi),
                with_loaded(phi_reveal_effects_, &Effects::phi_reveals),
                with_loaded(phi_map_effects_, &Effects::phi_maps),
                with_loaded(assertion_effects_, &Effects::assertions),
                with_loaded(debug_hook_effects_, &Effects::debug_hooks),
                with_loaded(unsafe_block_effects_, &Effects::unsafe_blocks), {}, {}};
    }

    void check_effects(const Effects* loaded_effects);

    void check_return(Position pos, const std::vector<Expr>& values, const Scope& scope);

    Type check_statements(const std::vector<Statement>& statements, Scope& scope,
                          bool function_body = false, const Type* expect = nullptr,
                          std::size_t* checked_prefix = nullptr);

    static bool is_owned_future(const Type& type) {
        const Type& r = type.referent();
        return r.kind == Kind::Struct && r.structure->owned_future() != nullptr;
    }

    static const Pattern* whole_binding_pattern(const Statement& st, const Type& type) {
        if ((!is_checked_result(type) && !is_owned_future(type)) ||
            !std::ranges::all_of(st.patterns, [](const Pattern& pattern) {
            return pattern.kind == Pattern::Kind::Binding;
        })) return nullptr;
        return &st.patterns.front();
    }

    static bool explicit_discard(const Statement& st) {
        return !st.is_mutable && st.annotation.name.empty() && st.values.size() == 1 &&
               st.patterns.size() == 1 && st.patterns.front().kind == Pattern::Kind::Wildcard;
    }

    void track_binding_use(const Statement& st, Scope& scope, const std::string& name) {
        auto& binding = scope.locals.at(name);
        if (!is_checked_result(binding) && !is_owned_future(binding)) return;
        // 문맥에 따라 블록을 다시 검사할 때도 같은 선언의 읽기 기록을 사용한다.
        binding.checked_use = &st;
        binding_uses_.try_emplace(&st, BindingUse::Unread);
        // 재대입 검사는 흐름을 따르는 이동 검사가 맡는다. 여기서는 대상 선언만 알린다.
        if (st.kind == Statement::Kind::Let && st.is_mutable)
            checked_vars_[&st] = is_checked_result(binding) ? MoveQueries::CheckedValue::Result
                                                            : MoveQueries::CheckedValue::Future;
    }

    void read_binding(const BindingType& binding) {
        if (binding.checked_use) binding_uses_.at(binding.checked_use) = BindingUse::Read;
    }

    void check_binding_use(const Statement& st, const Scope& scope);

    Type check_effect_statement(const Expr& e, const Scope& scope) {
        const Type value = check_expr(e, scope);
        if (is_checked_result(value))
            fail(e.pos, "E_TYPE", "unused Result; handle it or bind it with `let _ =`");
        if (is_owned_future(value))
            fail(e.pos, "E_TYPE", "unused owned future; await it or bind it with `let _ =`");
        return value;
    }

    void require_new_binding(const std::string& name, const Scope& scope, Position pos) const {
        if (scope.locals.contains(name))
            fail(pos, "E_NAME", "`" + name + "` is already declared in `" + current_function_->name +
                 "`; choose a new name for a second binding in the same scope");
    }

    Type binding_type(const Statement& st, const Scope& scope);

    Type cell_reference_type(const TypeExpr& ref) const;

    static bool cell_address(const Expr& e) {
        return e.kind == Expr::Kind::Unary && e.text == "&";
    }

    static bool is_mut_borrow(const Expr& e) {
        return e.kind == Expr::Kind::Unary && e.text == "&mut";
    }

    static bool cell_alias(const Expr& e, const Scope& scope) {
        if (e.kind != Expr::Kind::Name) return false;
        const auto* binding = scope.find(e.text);
        return binding && binding->is_cell_ref() && !binding->captured_cell;
    }

    bool cell_address(const Expr& e, const Scope& scope) {
        if (!cell_address(e)) return false;
        const Expr& owner = e.args.front();
        if (owner.kind == Expr::Kind::Name) capture_contextual_none(owner, scope);
        const auto* binding = owner.kind == Expr::Kind::Name ? scope.find(owner.text) : nullptr;
        return binding && (binding->kind == Kind::Cell || binding->captured_cell);
    }

    static std::size_t scope_level(const Scope& scope) {
        std::size_t depth = 0;
        for (const Scope* parent = scope.parent; parent; parent = parent->parent) ++depth;
        return depth;
    }

    // minimum_level은 지금 벗어나는 스코프의 깊이다. 블록 결과는 바깥에 살아 있는
    // 소유자를 계속 빌릴 수 있고, 함수 반환은 깊이 0부터 모든 지역 소유자를 확인한다.
    static void reject_local_text_escape(const Type& type, std::size_t minimum_level, Position pos) {
        for (const auto& loan : type.text_loans) {
            if (loan.origin == TextLoan::Origin::Local && loan.index >= minimum_level)
                fail(pos, "E_LIFETIME", "borrow of `" + loan.owner +
                     "` outlives its local String owner. Return an owned String or keep the borrow within its owner's scope");
        }
    }

    // 필드·원소·캡처 등에 넣으면 개별 대여 출처를 저장한 값의 수명에 맞춰 추적하지 않는다.
    // 대여한 값은 소유 복사가 필요하다. 리터럴이나 정적 문자열 뷰처럼 대여 출처가 없는 값은 허용한다.
    static void require_storable_text(const Type& type, Position pos) {
        if (!type.text_loans.empty())
            fail(pos, "E_BORROW", "a borrowed string cannot be stored here. Use String::from to make an owned copy");
    }

    static void borrow_vector_element(Type& type, const FieldName& binding, std::size_t level);

    // String과 &str은 둘 다 텍스트다. 일반 대입 가능성만 확인하면 명시적인
    // 대여나 소유 복사가 필요한 변환까지 통과하므로 텍스트 표현도 대조한다.
    static void require_text_representation(const Type& expected, const Type& actual, Position pos) {
        const Type& want = leaf_type(expected);
        const Type& have = leaf_type(actual);
        if (want.is_str_ref() && have.is_owned_text())
            fail(pos, "E_TYPE", "an owned String needs an explicit borrow to use it as &str. Use &owner or keep the String type");
        if (want.is_owned_text() && !have.text_loans.empty())
            fail(pos, "E_BORROW", "a borrowed string needs String::from to make an owned copy");
    }

    Type check_cell_reference(const Expr& e, const Scope& scope);

    Type check_shared_structure_argument(const Expr& e, const Scope& scope);
    Type check_exclusive_structure_argument(const Expr& e, const Scope& scope);
    Type check_reborrow_chain(const Expr& borrow_expr, const Expr& deref_operand, const Scope& scope, bool is_mut);
    Type resolve_ref_target_type(const TypeExpr& ref_expr, Position pos, bool exclusive) const;
    Type resolve_fn_ptr_type(const TypeExpr& expr, Position pos, int rank) const;
    Type check_fn_ptr_closure(const Expr& e, const Scope& outer, const Type& expect);
    void check_fn_ptr_call_args(const Expr& e, const Scope& scope, const FnPtrSig& sig,
                                std::size_t arg_offset, ExprInfo& info);

    static const Expr& field_root(const Expr& e) {
        const Expr* root = &e;
        while (root->kind == Expr::Kind::Field ||
               (root->kind == Expr::Kind::Unary && root->text == "*")) {
            root = &root->args.front();
        }
        return *root;
    }

    static const Expr& place_root(const Expr& e) {
        const Expr* root = &e;
        while (root->kind == Expr::Kind::Field || root->kind == Expr::Kind::Index ||
               (root->kind == Expr::Kind::Unary && root->text == "*")) {
            root = &root->args.front();
        }
        return *root;
    }

    static const BindingType* place_binding(const Expr& e, const Scope& scope) {
        const Expr& root = place_root(e);
        return root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
    }

    static bool shared_structure_place(const Expr& e, const Scope& scope) {
        const auto* binding = place_binding(e, scope);
        return binding && binding->is_borrowed_value();
    }

    const Function* receiver_method(const Type& type, const std::string& name) const;

    // 인스턴스마다 표현식·지역 함수·기본식의 주소가 달라야 서로 다른 타입 검사가 겹치지 않는다.
    void bind_method_tree(Function& function, const MethodTypeBinding& binding) {
        analysis_.method_bindings.emplace(&function, &binding);
        for (auto& parameter_default : function.defaults) {
            if (!parameter_default) continue;
            auto clone = std::make_shared<Function>(*parameter_default);
            bind_method_tree(*clone, binding);
            parameter_default = std::move(clone);
        }
        for (auto& clause : function.contracts) bind_method_expr(clause.predicate, binding);
        bind_method_statements(function.body, binding);
    }

    void bind_method_expr(Expr& expr, const MethodTypeBinding& binding) {
        for (auto& child : expr.args) bind_method_expr(child, binding);
        bind_method_statements(expr.body, binding);
    }

    void bind_method_statements(std::vector<Statement>& statements, const MethodTypeBinding& binding) {
        for (auto& statement : statements) {
            if (statement.function) {
                auto clone = std::make_shared<Function>(*statement.function);
                bind_method_tree(*clone, binding);
                statement.function = std::move(clone);
            }
            for (auto& value : statement.values) bind_method_expr(value, binding);
        }
    }

    const Function& specialize_method(const Function& declaration, std::vector<Type> arguments, Position call,
                                      bool definition_probe = false);
    const Function& specialize_method(const Function& declaration, Type argument, Position call,
                                      bool definition_probe = false) {
        std::vector<Type> one;
        one.push_back(std::move(argument));
        return specialize_method(declaration, std::move(one), call, definition_probe);
    }

    const Function& specialize_explicit_method(const Function& declaration, const TypeExpr& first,
                                               const std::vector<TypeExpr>& extras, Position call) {
        const auto tps = declaration.all_type_parameters();
        const std::size_t got = 1 + extras.size();
        if (got != tps.size()) {
            fail(first.pos, "E_TYPE",
                 "method `" + declaration.name + "` expects " + std::to_string(tps.size()) +
                     " type argument(s), got " + std::to_string(got));
        }
        std::vector<Type> args;
        args.reserve(got);
        auto check_one = [&](const TypeExpr& ref, std::size_t idx) {
            Type argument = resolve_type(ref);
            if (argument.kind != Kind::Void && !storable_option_payload(argument))
                fail(ref.pos, "E_TYPE", "a method type argument must be a storable value type or void");
            require_type_bound(declaration, idx, argument, ref.pos);
            args.push_back(std::move(argument));
        };
        check_one(first, 0);
        for (std::size_t i = 0; i < extras.size(); ++i) check_one(extras[i], i + 1);
        return specialize_method(declaration, std::move(args), call);
    }

    static bool is_fn_callback_bound(const Function& fn) {
        return !fn.associated_type.empty() && fn.type_bound && fn.type_bound->name == "Fn";
    }

    void require_type_bound(const Function& declaration, std::size_t idx, const Type& arg, Position pos) const;

    const Function& specialize_explicit_free(const Function& declaration, const std::vector<TypeExpr>& type_args,
                                             Position call);

    // 02 §2.7 definition-site generic checking: concept-bounded and Quantity-bounded generics are
    // checked via opaque witness specialization (probe_bounded_generic_definition). Unbounded generic
    // functions/methods that are never specialized in a module are probed here for T-independent errors;
    // Fn callback methods require a concrete closure argument and remain deferred until call sites.
    bool unspecialized_generic_method(const Function& fn) const {
        if (!fn.type_parameter || is_fn_callback_bound(fn)) return false;
        const auto it = analysis_.method_instance_counts.find(&fn);
        return it == analysis_.method_instance_counts.end() || it->second == 0;
    }

    bool has_bounded_generic_for_probe(const Function& fn) const {
        if (!fn.type_parameter || fn.omitted_body || fn.uses_receiver_type_parameter || is_fn_callback_bound(fn))
            return false;
        const auto bounds = fn.all_type_bounds();
        return std::ranges::any_of(bounds, [](const auto& b) { return b.has_value() && b->name != "Fn"; });
    }

    // 문장이 적은 식별자 낱말을 모두 모은다. 타입 표기·경로·필드·패턴·지역 함수와 클로저 안까지 본다.
    // 더 많이 모으면 덜 보고할 뿐이므로 문자열 리터럴의 낱말도 그대로 넣는다.
    struct Mentions {
        std::unordered_set<std::string> names;
        bool returns = false;       // return·`?`·`?.`·꼬리 식처럼 함수 결과 타입을 쓰는 자리가 있다.
        bool type_argument = false; // 명시 타입 인자로 제네릭 메서드를 부른다(자기 자신의 재특수화도 여기다).
    };

    static void mention_text(std::string_view text, Mentions& m);
    static void mention_type_expr(const TypeExpr& type, Mentions& m);

    static void mention_pattern(const Pattern& pattern, Mentions& m) {
        mention_text(pattern.path, m);
        for (const auto& field : pattern.fields) {
            mention_text(field.field.name, m);
            mention_pattern(field.pattern, m);
        }
    }

    static void mention_expr(const Expr& e, Mentions& m);

    static void mention_function(const Function& fn, Mentions& m);

    static void mention_statement(const Statement& st, Mentions& m);

    // 타입 매개변수에 닿는 이름은 그 매개변수와, 타입 표기에 그것을 쓰는 매개변수(제네릭 구조체 메서드의
    // `self`도 `Box<T>`처럼 적힌다)다. 이런 이름을 적거나, 타입 인자로 제네릭 메서드를 부르거나, 결과 타입이
    // 닿을 때 결과 자리를 쓰는 문장은 닿는 문장이다. 닿는 문장이 적은 이름은 모두 닿는 이름이 된다(그 문장이
    // 값·이동·대여 상태를 바꿀 수 있다). 타입 인자 없는 `Box`나 `Self`는 어떤 `T`에서도 오류라 따로 두지 않는다.
    struct DefinitionTaint {
        std::vector<bool> statements; // 본문의 최상위 문장마다
        std::unordered_set<std::string> names;
        bool result = false;
        bool contracts = false;
    };

    static bool touches(const Mentions& used, const std::unordered_set<std::string>& names) {
        return std::ranges::any_of(used.names, [&](const std::string& name) { return names.contains(name); });
    }

    static DefinitionTaint definition_taint(const Function& fn);

    bool top_level_origin() const {
        if (!diagnostic_origin_) return false;
        for (const Function& fn : program_.functions)
            if (&fn == diagnostic_origin_) return true;
        for (const Structure& structure : program_.structures)
            if (structure.destructor && &*structure.destructor == diagnostic_origin_) return true;
        return false;
    }

    // 시험 특수화는 버리는 분석에서 만든다. 지금 분석의 특수화·인스턴스·지역 함수 목록에 남지 않으므로
    // MIR 변환과 실행기는 이 검사의 영향을 받지 않는다. 보고할 진단이 없으면 비어 있다.
    std::optional<Diagnostic> probe_generic_definition(const Function& fn, Type argument,
                                                       const DefinitionTaint& taint) const;

    std::optional<Diagnostic> probe_bounded_generic_definition(std::size_t fn_index) const;

    void check_generic_definition(const Function& fn) {
        const DefinitionTaint taint = definition_taint(fn);
        // 복사 가능한 두 스칼라와 이동 전용 소유 문자열이다. 시험 타입이 닿는 문장을 통과해야 그 뒤 문장에
        // 이르므로 여럿을 쓴다. 보고하는 진단은 `T`와 무관하므로 어느 시험 타입에서 얻어도 같다.
        const Type probes[] = {simple_type(Kind::Int32), simple_type(Kind::Bool), owned_string_type()};
        for (const Type& argument : probes)
            if (auto diagnostic = probe_generic_definition(fn, argument, taint)) throw *diagnostic;
    }

    void check_bounded_generic_definition(std::size_t fn_index) {
        if (auto diagnostic = probe_bounded_generic_definition(fn_index)) throw *diagnostic;
    }

    struct CaptureUse {
        FieldName use;
        bool borrows = false;
    };

    struct AsyncMemberDiagnostic {
        Position pos;
        const char* code = nullptr;
        std::string message;
    };

    static bool borrowed_live_capture(const BindingType& binding, const Function& function) {
        return is_live_handle(binding.kind) && std::ranges::any_of(function.params, [&](const Parameter& parameter) {
            return parameter.pos == binding.position && parameter.type.is_live_handle_borrow();
        });
    }

    bool borrowed_async_capture(const BindingType& binding) const {
        return binding.is_borrowed() || !binding.text_loans.empty() ||
            !is_owned(binding) || borrowed_live_capture(binding, *current_function_);
    }

    static bool text_observer(const std::string& path) {
        return path == "text::field" || path == "text::field_count" || path == "text::byte_len" ||
            path == "text::contains_only" || path == "text::trim" || path == "text::contains" ||
            path == "text::starts_with" || path == "text::ends_with" || path == "text::replace" ||
            path == "text::byte_at" || path == "text::slice" || path == "text::index_of" ||
            path == "text::parse_i32_ok" || path == "text::parse_i32" ||
            path == "text::parse_i64_ok" || path == "text::parse_i64";
    }

    bool borrows_call_arguments(const Expr& call) const {
        const std::string path = compact(call.text);
        if (!(text_observer(path) || path == "io::println" || path == "log::info" ||
              path == "trace::audit" || path == "String::from")) return false;
        if (associated_callee(path, call.pos)) return false;
        const auto* owner = enum_owner(path, call.pos, call.path_generic.get());
        if (owner && owner->variant_indices.contains(variant_name(path))) return false;
        return path != "String::from" || (!owner && !imported_module("String", path, call.pos));
    }

    // 비동기 클로저의 캡처 사전 분류에서 캡처한 값에 없는 필드·메서드 접근을 소유 캡처로 오분류하지 않기 위한
    // 판별이다(ANO-011). `check_field`·`check_method`와 같은 위치·코드·문구를 만든다.
    std::optional<AsyncMemberDiagnostic> async_missing_member(const Expr& e, const Type& receiver) const;

    // 가려지지 않은 바깥 이름의 첫 사용 순서는 숨은 매개변수의 순서가 된다.
    // let의 초기식은 새 이름을 등록하기 전에 검사하고, 매치와 조건의 패턴은 해당 갈래에만 적용한다.
    std::vector<CaptureUse> closure_free_names(const Expr& closure, const Scope& outer,
                                               std::vector<AsyncMemberDiagnostic>* unresolved = nullptr);

    [[noreturn]] static void reject_async_capture(Position pos, const std::string& name, bool borrows) {
        if (borrows)
            fail(pos, "E_BORROW", "an async closure cannot capture a borrow of `" + name + "`");
        fail(pos, "E_TYPE", "capturing owned value `" + name + "` in an async closure is not supported");
    }

    void check_async_captures(const Expr& closure, const Scope& outer) {
        std::vector<AsyncMemberDiagnostic> unresolved;
        const auto captures = closure_free_names(closure, outer, &unresolved);
        for (const auto& capture : captures)
            if (capture.borrows) reject_async_capture(closure.pos, capture.use.name, true);
        if (!unresolved.empty()) {
            const auto& member = unresolved.front();
            fail(member.pos, member.code, member.message);
        }
        if (!captures.empty()) reject_async_capture(closure.pos, captures.front().use.name, false);
    }

    // move 클로저가 받은 Cell은 호출마다 숨은 매개변수로 공유 대여한다. 일반 클로저는
    // 캡처 없이 검사하며, 즉시 호출에서만 실제 인자의 타입으로 생략한 매개변수 타입을 채운다.
    void add_closure_capture(ClosureCaptureContext& context, Signature& signature, const FieldName& use);

    // None이 실제 변형이면 구문상의 바인딩은 사라진다. 바깥 값을 정말로 읽는
    // 지점에서만 캡처를 추가하며, 일반 바인딩이면 기존 어휘 스코프가 우선한다.
    void capture_contextual_none(const Expr& e, const Scope& scope) {
        if (!closure_captures_ || e.text != "None" || scope.find(e.text)) return;
        if (e.kind == Expr::Kind::Name) capture_contextual_none(*closure_captures_, {e.pos, e.text});
        else if (e.kind == Expr::Kind::Call) {
            const auto* outer = closure_captures_->outer.find(e.text);
            if (outer && outer->referent().kind == Kind::Closure) capture_contextual_none(*closure_captures_, {e.pos, e.text});
        }
    }

    void capture_contextual_none(ClosureCaptureContext& context, const FieldName& use);

    void start_future_result(const Type& error, Position at);

    Type check_future_return(const Expr& e, const Scope& scope, bool tail);

    Type check_async_move(const Expr& e, const Scope& outer);

    static void reject_omitted_closure(const Expr& e) {
        if (e.omitted_block)
            fail(*e.omitted_block, "E_SYNTAX", "an omitted closure body is only allowed as a task scope body");
    }

    const ClosureInfo& check_closure(const Expr& e, const Scope& outer,
                                     const Type* retain_element = nullptr,
                                     const Type* phi_map_input = nullptr, bool phi_pure = true,
                                     const Type* second_input = nullptr,
                                     const std::vector<Type>* expected_params = nullptr,
                                     const Type* expected_result = nullptr);

    Type record_closure(const Expr& e, const ClosureInfo& closure) {
        ExprInfo info;
        info.type = simple_type(Kind::Closure);
        info.type.closure = info.closure = &closure;
        info.type.structure = &closure.environment.info;
        return record(e, std::move(info));
    }

    Type check_callback_argument(const Expr& e, const Scope& scope, const Function* callee_decl = nullptr);

    const Function& specialize_quantity_function(const Function& declaration, const Expr& call,
                                                 const Scope& scope);

    const Function& specialize_callback_method(const Function& declaration, const Expr& call, const Scope& scope);

    Type check_let(const Statement& st, Scope& scope);

    void require_function_result(const Function& fn, const Signature& sig, const Type& actual,
                                 Position pos);

    // -- 호환성 규칙 --------------------------------------------------

    // `have` 타입의 값이 왜 `want`가 아닌지 설명한다(둘 다 단위가 다른
    // Number인 경우). 정확한 변환이 없으면 단위 라이브러리 자체의
    // 진단(차원 불일치 또는 표현 불가능한 배율)을 조언으로 쓴다.
    static std::string unit_advice(const Type& want, const Type& have, Position pos);

    // 아핀(점) 단위를 가진 Number: Cel 또는 [degF].
    static bool is_point_quantity(const Type& t) {
        return t.kind == Kind::Number && is_affine_unit(t.unit);
    }

    void require_assignable(const Type& expected, const Type& actual, Position pos,
                            const std::string& what) const;

    // 같은 이름의 다른 선언이다. 레이아웃이 같아도 섞지 않으며, 두 정의 위치를 알려 준다.
    std::string distinct_note(const StructInfo& expected, const StructInfo& actual) const;

    static void require_value(const Type& t, Position pos, const std::string& what) {
        if (t.kind == Kind::Void) {
            fail(pos, "E_TYPE", what + " needs a value, but the expression produces no value (void)");
        }
    }

    void require_signature_type(const Type& expected, const Type& actual, Position pos,
                                const std::string& what) const;

    void require_displayable(const Type& t, Position pos, const std::string& what) const;

    static void require_positional(const Expr& e, const std::string& name) {
        if (!e.argument_labels.empty()) {
            const auto label = std::ranges::find_if(e.argument_labels, [](const FieldName& field) {
                return !field.name.empty();
            });
            fail(label->pos, "E_TYPE", "`" + name + "` accepts only positional arguments");
        }
    }

    static void require_arity(const Expr& e, const std::string& name, std::size_t expected,
                              std::size_t given) {
        require_positional(e, name);
        if (expected != given) {
            fail(e.pos, "E_TYPE",
                 "`" + name + "` expects " + plural_arguments(expected) + " but " +
                     std::to_string(given) + (given == 1 ? " was" : " were") + " given");
        }
    }

    // -- 식 --------------------------------------------------------

    Type record(const Expr& e, ExprInfo info);

    Type record(const Expr& e, Type t) {
        ExprInfo info;
        info.type = std::move(t);
        return record(e, std::move(info));
    }

    Type record_i32_literal(const Expr& e, std::string_view digits, bool negative, Type type = simple_type(Kind::Int32)) {
        ExprInfo info;
        info.type = std::move(type);
        info.i32_literal = parse_i32_literal(digits, negative, e.pos);
        return record(e, std::move(info));
    }

    static const Expr* integer_quantity_literal(const Expr& e) {
        const auto& candidate = e.kind == Expr::Kind::Unary && (e.text == "-" || e.text == "+") ? e.args.front() : e;
        return candidate.kind == Expr::Kind::Number && !candidate.unit.empty() && is_integer_literal(candidate.text)
            ? &candidate : nullptr;
    }

    // 함수 본문 스코프 숫자 추론기 헬퍼다.
    static bool allows_infer_kind(const InferVar& var, Kind kind) noexcept;
    std::string format_display_type(const Type& raw, std::unordered_set<const StructInfo*>& seen) const;
    std::uint32_t find_var(std::uint32_t id) const;
    Type fresh_int_var(InferFlavor flavor, Unit unit, bool quantity, Position pos) const;
    Type fresh_float_var(Unit unit, bool quantity, Position pos) const;
    void mark_bound_to_local(const Type& type) const;
    bool contains_infer_var(const Type& type) const;
    Type resolve_type_vars(const Type& type) const;
    Type default_type_of_var(std::uint32_t root) const;
    Type materialize_type(const Type& type, Position pos, bool apply_default) const;
    Type materialize_default(const Type& type, Position pos) const;
    std::string display_type(const Type& type) const;
    void set_var_int_only(std::uint32_t id, Position pos) const;
    void set_var_float_only(std::uint32_t id) const;
    void propagate_float_width(const Type& type, Kind float_kind, Position pos) const;
    bool try_unify(const Type& expected, const Type& actual, Position pos, bool* unit_mismatch = nullptr) const;
    void populate_literal_site(const LiteralSite& site, const Type& concrete) const;
    void materialize_var_literals(std::uint32_t root, const Type& concrete) const;
    void validate_unary_types(const Expr& e, const std::string& op, const Type& operand, Position pos);
    Type validate_binary_types(const Expr& e, const std::string& op, Type left, Type right, Position pos,
                               bool record_result);
    void validate_cast_types(const Expr& e, const Expr& operand, const Type& source, const Type& target,
                             std::optional<double> special, bool record_result);
    void finalize_inference(Scope* persist_scope = nullptr, Type* result_out = nullptr, Position result_pos = {});

    Type check_expr(const Expr& e, const Scope& scope, const Type* expect = nullptr);

    Type check_expected(const Expr& e, const Scope& scope, const Type& expected) {
        return check_expr(e, scope, &expected);
    }

    static std::uint64_t unsigned_max(Kind kind) {
        if (kind == Kind::UInt8) return std::numeric_limits<std::uint8_t>::max();
        if (kind == Kind::UInt16) return std::numeric_limits<std::uint16_t>::max();
        if (kind == Kind::UInt32) return std::numeric_limits<std::uint32_t>::max();
        return std::numeric_limits<std::uint64_t>::max();
    }

    std::optional<Type> check_unsigned_literal(const Expr& e, const Type& expected);

    std::uint64_t check_const_unsigned(const Expr& e, const Type& expected,
                                       const Scope* locals = nullptr);

    std::optional<Type> check_i64_literal(const Expr& e, const Type& expected, bool contextual_duration = true);

    std::optional<Type> check_narrow_signed_literal(const Expr& e, const Type& expected);

    Type resolve_expr(const Expr& e, const Scope& scope, const Type* expect);

    // 성공 값은 피연산자의 Ok에서 꺼낸다. Err일 때는 같은 오류 값을 현재 함수의
    // 반환 레이아웃으로 다시 감싸므로 피연산자와 반환형의 성공 타입이 달라도 된다.
    const Type& propagation_target(const Expr& e) const {
        if (current_function_->parameter_default)
            fail(e.pos, "E_TYPE", "`?` cannot leave a parameter default expression");
        if (in_cell_ || (in_closure_ && !current_function_->is_async) || in_contract_ || scope_depth_ > 0)
            fail(e.pos, "E_TYPE", "`?` cannot return from this context");
        const Type& returned = analysis_.signatures.at(current_function_).result;
        if (!is_checked_result(returned))
            fail(e.pos, "E_TYPE", "`?` requires a function returning Result");
        return returned;
    }

    Type check_propagation(const Expr& e, const Scope& scope);

    Type check_optional_chain(const Expr& e, const Scope& scope, const Type* expect, bool outer_option);

    Type check_coalesce(const Expr& e, const Scope& scope, const Type* expect);

    Type check_if(const Expr& e, const Scope& scope, const Type* expect);

    void require_result_pattern(const Pattern& p, const Type& type) const {
        if (p.kind == Pattern::Kind::Variant && bare_result_variant(p.path) && !is_checked_result(type))
            fail(p.pos, "E_TYPE", "pattern `" + p.path + "` requires a Result subject or payload, got " + type_text(type));
    }

    static bool bare_option_variant(std::string_view name) { return name == "Some" || name == "None"; }

    static void require_option_pattern(const Pattern& p, const Type& type) {
        if (p.kind == Pattern::Kind::Variant && bare_option_variant(p.path) && !is_option(type))
            fail(p.pos, "E_TYPE", "pattern `" + p.path + "` requires an Option subject or payload, got " + type_text(type));
    }

    void check_scalar_pattern(const Pattern& p, const Type& t);

    // 이름 있는 변형은 필드 이름으로, 튜플 변형은 순서로 슬롯을 결정한다. 같은 필드를 두 번 바인딩하는 패턴도 검사한다.
    PatternInfo resolve_variant_pattern(const Pattern& p, const StructInfo& owner, Scope& names);

    PatternInfo resolve_tuple_pattern(const Pattern& pattern, const Type& subject, Scope& names);

    struct PatternDomain {
        using Row = std::vector<const Pattern*>; // nullptr은 이 필드의 모든 값과 일치한다.
        static constexpr std::size_t coverage_budget = 100000;
        enum class Coverage { Covered, Missing, Unknown };
        struct PayloadCoverage {
            std::vector<Row> rows;
            bool truncated = false;
        };
        struct Gap {
            std::int64_t value;
            bool uncertain = false;
        };
        Type type;
        std::string spelling; // 열거형을 패턴의 파일에서 쓰는 표기다(예: model::Event).
        const Analysis& analysis;
        std::int32_t low = 0, high = 0;
        PatternCoverage covered;
        std::unordered_set<std::string_view> strings;
        std::map<std::int32_t, PayloadCoverage> payloads;
        std::size_t stored_cells = 0;

        static std::pair<std::int32_t, std::int32_t> scalar_bounds(Kind kind) {
            if (kind == Kind::Bool) return {0, 1};
            if (kind == Kind::JobPriority) return {0, static_cast<std::int32_t>(JobPriority::High)};
            if (kind == Kind::RoundingMode) return {0, static_cast<std::int32_t>(RoundingMode::HalfEven)};
            if (kind == Kind::Int8) return {std::numeric_limits<std::int8_t>::min(),
                                           std::numeric_limits<std::int8_t>::max()};
            if (kind == Kind::Int16) return {std::numeric_limits<std::int16_t>::min(),
                                            std::numeric_limits<std::int16_t>::max()};
            // 정수 패턴은 아직 정해지지 않은 정수 변수를 i32로 정한다(check_scalar_pattern).
            if (kind == Kind::Int32 || kind == Kind::IntVar)
                return {std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()};
            if (kind == Kind::Char) return {0, 0x10FFFF};
            return {0, 0};
        }

        PatternDomain(Type t, std::string enum_spelling, const Analysis& checked)
            : type(std::move(t)), spelling(std::move(enum_spelling)), analysis(checked) {
            const Type& val = type.referent();
            if (is_enum(val)) high = static_cast<std::int32_t>(val.structure->variants.size()) - 1;
            else std::tie(low, high) = scalar_bounds(val.kind);
            if (val.kind == Kind::Char) covered.add(0xD800, 0xDFFF);
        }

        Row row(const Pattern* p, const VariantInfo& v) const {
            Row cells(v.fields.size(), nullptr);
            if (p) {
                const auto& info = analysis.patterns.at(p);
                for (std::size_t i = 0; i < p->fields.size(); ++i)
                    if (analysis.tests_pattern_value(p->fields[i].pattern)) cells[info.fields[i]] = &p->fields[i].pattern;
            }
            return cells;
        }

        const VariantInfo& variant(const Pattern* p) const { return *analysis.patterns.at(p).variant; }

        // 한 열을 구체화할 때 같은 행의 다른 필드에 걸린 제약을 함께 유지한다.
        // 탐색 한도를 넘으면 누락된 경우가 있을 수 있다고 판단한다.
        Coverage uncovered(const Row& candidate, const std::vector<Row>& prior, const std::vector<const Type*>& types,
                           std::size_t& work, unsigned depth) const {
            if (prior.empty()) return Coverage::Missing;
            const auto width = std::max<std::size_t>(candidate.size(), 1);
            if (depth == 256 || work / width < prior.size()) return Coverage::Unknown;
            work -= width * prior.size();
            const auto concrete = [](const Pattern* p) { return p != nullptr; };
            if (std::ranges::any_of(prior, [&](const Row& r) { return std::ranges::none_of(r, concrete); }))
                return Coverage::Covered;
            std::size_t col = 0;
            while (!candidate[col] && std::ranges::none_of(prior, [&](const Row& r) { return r[col] != nullptr; })) ++col;
            const auto specialize = [&](const auto& accepts, const VariantInfo* v = nullptr) {
                const auto expanded_width = std::max<std::size_t>(types.size() - 1 + (v ? v->fields.size() : 0), 1);
                if (work / expanded_width <= prior.size()) return Coverage::Unknown;
                work -= expanded_width * (prior.size() + 1);
                std::vector<const Type*> fields = types;
                fields.erase(fields.begin() + col);
                if (v) for (const Type& field : v->fields) fields.push_back(&field);
                const auto expand = [&](const Row& r) {
                    Row child = r;
                    child.erase(child.begin() + col);
                    if (v) {
                        auto slots = row(r[col], *v);
                        child.insert(child.end(), slots.begin(), slots.end());
                    }
                    return child;
                };
                std::vector<Row> matching;
                for (const Row& r : prior)
                    if (!r[col] || accepts(*r[col])) matching.push_back(expand(r));
                return uncovered(expand(candidate), matching, fields, work, depth + 1);
            };
            const Pattern* chosen = candidate[col];
            const Type& subject = types[col]->referent();
            if (is_enum(subject)) {
                const auto test = [&](const VariantInfo& v) {
                    return specialize([&](const Pattern& p) { return &variant(&p) == &v; }, &v);
                };
                if (chosen) return test(variant(chosen));
                for (const auto& v : subject.structure->variants) {
                    const auto result = test(v);
                    if (result != Coverage::Covered) return result;
                }
                return Coverage::Covered;
            }
            if (subject.kind == Kind::Text) {
                // 와일드카드를 검사할 때 이 열의 모든 문자열을 허용하는 기존 행만 나머지 경우를 덮을 수 있다.
                // 그 행들이 나머지 경우를 덮으면 이 열의 개별 리터럴도 모두 덮는다.
                return specialize([&](const Pattern& p) { return chosen && p.literal == chosen->literal; });
            }
            // 추론 중인 페이로드 칸은 변수가 정해진 뒤에도 변수로 남는다. 이 열의 패턴이 검사한 타입을 쓴다.
            Kind kind = subject.kind;
            if (subject.is_numeric_var())
                for (const Row& r : prior) if (r[col]) kind = analysis.patterns.at(r[col]).scalar_kind;
            const auto [lo, hi] = chosen ? std::pair{chosen->lo, chosen->hi} : scalar_bounds(kind);
            if (work / 2 < prior.size()) return Coverage::Unknown;
            work -= 2 * prior.size();
            std::vector<std::int32_t> boundaries{lo};
            for (const Row& r : prior) if (const Pattern* p = r[col]) {
                if (lo < p->lo && p->lo <= hi) boundaries.push_back(p->lo);
                if (lo <= p->hi && p->hi < hi) {
                    std::int32_t next = p->hi + 1;
                    if (subject.kind == Kind::Char && next >= 0xD800 && next <= 0xDFFF) next = 0xE000;
                    if (next <= hi) boundaries.push_back(next);
                }
            }
            // 두 경계 사이에서는 각 구간의 포함 여부가 바뀌지 않는다.
            std::ranges::sort(boundaries);
            boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());
            for (const auto value : boundaries) {
                if (subject.kind == Kind::Char && value >= 0xD800 && value <= 0xDFFF) continue;
                const auto result = specialize([&](const Pattern& p) { return p.lo <= value && value <= p.hi; });
                if (result != Coverage::Covered) return result;
            }
            return Coverage::Covered;
        }

        Coverage coverage(const Row& candidate, const PayloadCoverage& prior, const VariantInfo& v) const {
            std::vector<const Type*> types;
            for (const auto& type : v.fields) types.push_back(&type);
            std::size_t work = coverage_budget;
            const auto result = uncovered(candidate, prior.rows, types, work, 0);
            return result == Coverage::Missing && prior.truncated ? Coverage::Unknown : result;
        }

        // str에서는 구간 [0, 0]이 열린 나머지를 나타낸다. 이는 catch-all만이
        // 덮을 수 있다. 리터럴 키는 파싱된 프로그램의 바이트를 빌린다.
        bool include(const Pattern& pattern, std::int32_t lo, std::int32_t hi, bool guarded) {
            if (lo > hi || !covered.first_missing(lo, hi)) return false;
            if (pattern.kind == Pattern::Kind::String)
                return guarded ? !strings.contains(pattern.literal) : strings.insert(pattern.literal).second;
            if (is_enum(type)) {
                if (analysis.pattern_variant(pattern)) {
                    const bool nested = std::ranges::any_of(pattern.fields, [&](const PatternField& f) {
                        return analysis.tests_pattern_value(f.pattern);
                    });
                    if (const auto prior = payloads.find(lo); prior != payloads.end()) {
                        const auto& v = variant(&pattern);
                        if (coverage(row(&pattern, v), prior->second, v) == Coverage::Covered) return false;
                    }
                    if (nested) {
                        if (!guarded) {
                            auto& prior = payloads[lo];
                            const auto& v = variant(&pattern);
                            if (v.fields.size() <= coverage_budget - stored_cells) {
                                stored_cells += v.fields.size();
                                prior.rows.push_back(row(&pattern, v));
                            } else prior.truncated = true;
                        }
                        return true;
                    }
                } else if (!missing()) return false;
            }
            if (!guarded) covered.add(lo, hi);
            return true;
        }

        std::optional<Gap> missing() const {
            if (low > high) return std::nullopt;
            for (auto first = covered.first_missing(low, high); first; first = covered.first_missing(*first + 1, high)) {
                const auto it = payloads.find(*first);
                if (it == payloads.end()) return Gap{*first};
                const auto& v = type.referent().structure->variants.at(*first);
                const auto result = coverage(row(nullptr, v), it->second, v);
                if (result != Coverage::Covered) return Gap{*first, result == Coverage::Unknown};
                if (*first == high) break;
            }
            return std::nullopt;
        }

        std::string witness(Gap gap) const {
            const auto value = gap.value;
            const Type& r = type.referent();
            if (is_enum(r)) {
                const auto name = spelling + "::" + r.structure->variants.at(value).decl->name.name;
                const auto it = payloads.find(value);
                return it != payloads.end() ? (gap.uncertain ? "all payloads of " : "a payload of ") + name : name;
            }
            if (r.kind == Kind::Bool) return value ? "true" : "false";
            if (r.kind == Kind::Char) {
                const auto cp = static_cast<std::uint32_t>(value);
                if (cp >= 0x20 && cp <= 0x7E) {
                    if (cp == '\'' || cp == '\\') return std::string("'\\") + static_cast<char>(cp) + "'";
                    return std::string("'") + static_cast<char>(cp) + "'";
                }
                static constexpr char kHex[] = "0123456789ABCDEF";
                std::string hex;
                for (int shift = 20; shift >= 0; shift -= 4) {
                    const auto nib = (cp >> shift) & 0xFu;
                    if (nib != 0 || !hex.empty() || shift == 0) hex.push_back(kHex[nib]);
                }
                return "'\\u{" + hex + "}'";
            }
            if (r.kind == Kind::JobPriority)
                return "task::Priority::" + std::string(job_priority_names.at(value));
            if (r.kind == Kind::RoundingMode)
                return "RoundingMode::" + std::string(rounding_mode_names.at(value));
            if (r.kind == Kind::Text) return "other strings";
            return std::to_string(value);
        }
    };

    // 누락된 변형은 패턴을 쓴 파일의 표기로 알려 준다.
    PatternDomain domain_for(Type type, Position at) const {
        // Vec 원소처럼 StructInfo에서 꺼낸 타입은 변수가 정해진 뒤에도 변수로 남는다. 범위를 구하기 전에 푼다.
        type = resolve_type_vars(type);
        std::string spelling = is_enum(type) ? spelled(*type.struct_info(), at.file) : std::string();
        return PatternDomain(std::move(type), std::move(spelling), analysis_);
    }

    static bool integer_patterns(const std::vector<Pattern>& patterns) {
        return std::ranges::any_of(patterns, [](const Pattern& p) { return p.kind == Pattern::Kind::Integer; });
    }

    // 반환하는 대상에는 런타임 값이 없다. 그래도 작성된 패턴이 각 갈래의 타입을 결정한다.
    void infer_pattern_type(Type& type, const std::vector<Pattern>& patterns) const {
        for (const Pattern& p : patterns) {
            if (p.kind == Pattern::Kind::Boolean) type = simple_type(Kind::Bool);
            if (p.kind == Pattern::Kind::Char) type = simple_type(Kind::Char);
            if (p.kind == Pattern::Kind::JobPriority) type = simple_type(Kind::JobPriority);
            if (p.kind == Pattern::Kind::RoundingMode) type = simple_type(Kind::RoundingMode);
            if (p.kind == Pattern::Kind::String) type = simple_type(Kind::Text);
            if (p.kind == Pattern::Kind::Variant)
                if (const auto* owner = enum_owner(p.path, p.pos)) type = struct_type(*owner);
        }
    }

    void align_alternatives(const Pattern& p, const Pattern& first, const Scope& names, const Scope& expected);

    Scope check_alternatives(const std::vector<Pattern>& patterns, PatternDomain& domain,
                             const Scope& outer, bool guarded, bool& reachable, bool borrowed_subject = false);

    // 값 있는 break는 가장 가까운 반복문이 `loop`일 때만 쓴다. 한 `loop`의 break는 모두 값을 주거나 모두 주지 않는다.
    void check_break(const Expr& e, const Scope& scope, LoopBreaks& target);

    // `loop`은 break로만 끝난다. break가 없으면 발산하고, 값 없는 break만 있으면 void, 값 있는 break가 있으면 그 값의 타입이다.
    Type check_loop(const Expr& e, const Scope& scope, const Type* expect);

    Type check_while(const Expr& e, const Scope& scope);

    const Function& check_async_producer(const Type& producer, const Expr& source, const Scope& scope);

    Type check_for(const Expr& e, const Scope& scope);

    Type check_pattern_let(const Statement& st, Scope& scope);

    Type check_match(const Expr& e, const Scope& scope, const Type* expect);

    Type check_number(const Expr& e, const Type* expect);

    // 변형 경로 `Enum::Variant`(경로를 쓴 소스의 열거형) 또는 `한정자::Enum::Variant`(그 소스가 직접 가져온
    // 모듈의 공개 열거형)의 열거형이다. 열거형 경로가 아니면 nullptr이다. 공개 열거형의 변형은 모두 공개다.
    const StructInfo* enum_owner(const std::string& path, Position pos, const PathGeneric* pg = nullptr) const;

    const VariantInfo& lookup_variant(const StructInfo& owner, const std::string& path, Position pos) const {
        const auto it = owner.variant_indices.find(variant_name(path));
        if (it == owner.variant_indices.end()) fail(pos, "E_NAME", "unknown enum variant `" + path + "`");
        return owner.variants[it->second];
    }

    static std::string variant_name(const std::string& path) {
        const auto sep = path.rfind("::");
        return sep == path.npos ? path : path.substr(sep + 2);
    }

    // 연관 함수의 키는 호출에 쓴 한정자나 별칭이 아니라 실제 구조체 선언의 이름과 파일이다.
    const Function* associated_callee(const std::string& path, Position pos) const;

    // 열거형으로 해석하지 못한 변형 경로를 설명한다. `Enum::Variant`의 Enum이 이 파일의 타입이 아니고 직접 가져온
    // 모듈의 공개 타입이면 한정한 표기를, `q::Enum::Variant`의 q가 이 파일의 import가 아니면 직접 import가
    // 필요하다는 것을 알린다. Enum이 이 파일의 import 한정자이면 모듈 경로이므로 알리지 않는다. 다른 소스가
    // 가져온 모듈은 드러내지 않는다.
    std::string enum_path_hint(const std::string& path, Position pos) const;

    Type check_none(const Expr& e, const Scope& scope, const Type* expect) {
        if (!expect || !is_option(*expect))
            fail(e.pos, "E_TYPE", "`" + e.text + "` needs an expected Option type");
        return check_variant(e, scope, *expect->struct_info(), VariantForm::Unit);
    }

    bool is_builtin_none(const Expr& e, const Scope& scope) {
        if (e.kind != Expr::Kind::Name) return false;
        if (e.text == "Option::None")
            return !enum_owner(e.text, e.pos) && !imported_module("Option", e.text, e.pos) &&
                !associated_callee(e.text, e.pos);
        if (e.text != "None") return false;
        capture_contextual_none(e, scope);
        return !scope.find(e.text) && !function_name(e) && !named_constant(e);
    }

    bool function_name(const Expr& e) const {
        const bool variant = e.text == "None" || e.text == "Some" || e.text == "Ok" || e.text == "Err";
        const auto* selected = variant ? modules::selected_member(program_.modules, e.pos.file, e.text) : nullptr;
        return (local_functions_ && local_functions_->find(e.text)) ||
            analysis_.functions.contains(scoped_name(e.pos.file, e.text)) ||
            (selected && selected->kind == LinkedExport::Kind::Function);
    }

    bool needs_variant_context(const Expr& e, const Scope& scope);

    Type check_name(const Expr& e, const Scope& scope, bool shared_observation = false,
                    const Type* expect = nullptr, bool read = true);

    Type check_construct(const Expr& e, const Scope& scope);

    Type check_tuple(const Expr& e, const Scope& scope, const Type* expect);

    Type check_variant(const Expr& e, const Scope& scope, const StructInfo& owner, VariantForm form);

    void check_initializers(const Expr& e, const Scope& scope, const FieldLayout& layout,
                            const std::vector<Parameter>& fields, ExprInfo& info);

    // 해석된 명목 선언의 본문이 생략됐을 때만 필드 사용 위치를 문서 조각으로 보고한다.
    // 완전한 선언의 오타나 비공개 필드는 호출자가 일반 진단으로 처리한다.
    [[noreturn]] void omitted_field(const StructInfo& structure, const std::string& field, Position pos) const {
        fail(pos, "E_DOC_FRAGMENT", "field `" + field + "` of struct `" + spelled(structure, pos.file) +
             "` needs its omitted declaration. Declare the field or mark the document example as a fragment");
    }

    Type check_field(const Expr& e, const Scope& scope);

    Type check_format(const Expr& e, const Scope& scope);

    std::vector<Type> check_args(const Expr& e, std::size_t first, const Scope& scope) {
        std::vector<Type> types;
        for (std::size_t i = first; i < e.args.size(); ++i) {
            types.push_back(check_expr(e.args[i], scope));
        }
        return types;
    }

    Type check_result_constructor(const Expr& e, const Scope& scope, const Type* expect, const std::string& path);

    Type check_some(const Expr& e, const Scope& scope, const Type* expect, const std::string& path);

    Type check_call(const Expr& e, const Scope& scope, const Type* expect);

    // 인자 목록은 소스 순서 그대로 두고 슬롯 대응만 만든다. 생략된 슬롯에는 선언에서
    // 검사한 기본식을 연결한다. 클로저 캡처의 숨은 슬롯은 이름 인자에서 접근할 수 없다.
    const StructInfo* bounded_range_owner(const std::string& path, Position at) const;

    Type check_bounded_range_constructor(const Expr& e, const std::string& path, const Scope& scope,
                                         const StructInfo& range);

    Type check_duration_conversion(const Expr& e, const std::string& path, const Scope& scope);

    void bind_arguments(const Expr& e, const Function& fn, const std::string& path,
                        std::size_t hidden, ExprInfo& info, bool resolve_defaults = true);

    // 인자와 결과는 같은 모듈 안의 호출과 같은 규칙으로 검사한다. path는 작성한 호출 경로이며 진단에 그대로 쓴다.
    Type check_user_call(const Expr& e, const Function& fn, const std::string& path, const Scope& scope,
                         const ClosureInfo* closure = nullptr, const Type* checked_receiver = nullptr);

    // `한정자::함수` 호출을 이 소스가 직접 가져온 모듈의 공개 함수로 해석한다. 한정자가 이 소스의 로컬 import가
    // 아니면 nullptr을 돌려주어 내장 함수와 같은 일반 진단으로 넘긴다. 다른 소스가 가져온 모듈은 여기서 보이지 않는다.
    const Function* module_callee(const Expr& e, const std::string& path, const StructInfo* owner) const;

    void require_imported_signature(const Function& fn, Position pos, const std::string& path) const {
        if (fn.type_parameter) return;
        const Signature& sig = analysis_.signatures.at(&fn);
        require_visible(sig.result, pos, "the result of `" + path + "`");
        for (std::size_t i = 0; i < sig.params.size(); ++i)
            require_visible(sig.params[i], pos, "parameter `" + fn.params[i].name + "` of `" + path + "`");
    }

    // 직접 가져온 모듈이 같은 이름의 함수를 공개하면 한정자를 붙인 호출을 알려 준다. 비공개 함수와
    // 간접으로 연결된 모듈의 이름은 드러내지 않는다.
    std::string imported_hint(std::uint32_t file, const std::string& name) const {
        if (program_.modules.empty() || name.find(':') != std::string::npos) return {};
        std::string hint;
        for (const auto& [qualifier, target] : program_.modules.at(file).imports) {
            const auto it = analysis_.functions.find(member_key(target, name, LinkedExport::Kind::Function));
            if (it != analysis_.functions.end() && it->second->exported)
                hint += (hint.empty() ? "; an imported module exports it as `" : "` or `") + qualifier + "::" + name;
        }
        return hint.empty() ? hint : hint + "`";
    }

    static void check_live_borrow(const Expr& arg) {
        if (arg.kind != Expr::Kind::Name || arg.text.find("::") != std::string::npos)
            fail(arg.pos, "E_MOVE", "borrow requires a named local resource; bind the value before this call");
    }

    std::optional<Type> check_live_call(const Expr& e, const std::string& path, const Scope& scope);

    // 순수 텍스트 내장 함수이다. 모든 인자를 순서대로 매개변수 타입(필드 인덱스는
    // i32 문맥)에 대해 검사하므로, 보호된 데이터는 E_PHI로 거부되고
    // 조기 반환하는 인자가 있으면 호출은 never가 된다.
    Type check_text_call(const Expr& e, const std::string& path, const Scope& scope);

    // `Cel::from_absolute(t)`의 결과는 f64[Cel]이고 `DegF::from_absolute(t)`의 결과는 f64[[degF]]다.
    // f64[K]나 f64[[degR]]로 표현한 절대 온도를 온도점으로 바꿀 때 이 두 생성자 중 하나를 쓴다.
    // 인자는 하나이며, 온도 차원의 비율 척도 값이어야 한다.
    // 보호된 값, 단위 없는 f64, 이미 변환한 온도점, 다른 차원의 값은 거부한다.
    // 엔진은 인자를 한 번만 평가한 뒤 배율과 오프셋을 적용한다.
    // 변환에는 각 단위에 정의된 정확한 계수를 사용한다.
    Type check_from_absolute(const Expr& e, const std::string& path, const Scope& scope);

    // 원자적 연산은 동기적이지만 관찰 가능하므로 순수하지 않다.
    // 원자적 연산은 외부에서 관측할 수 있는 효과다. 계약식에서 수행하지 못하게 하고 함수의 효과 정보에도 기록한다.
    void note_atomic_effect(Position pos, const std::string& what) {
        if (in_contract_) fail(pos, "E_TYPE", "a contract or assert predicate cannot " + what);
        note_task_effect();
    }

    // 스코프·spawn·채널·타이머·시계·원자 연산은 함수의 태스크 효과다. 가져온 모듈에서도 같은 규칙으로 쓰며,
    // 연산의 위치(파일·행·열)는 세 엔진의 태스크 런타임까지 그대로 전달되어 실패를 그 파일의 경로로 보고한다.
    void note_task_effect() {
        task_effects_.insert(current_function_);
    }

    // `.load()` => i32 및 `.store(i32)` => void이며, 둘 다 순차적 일관성을 따른다.
    Type check_atomic_method(const Expr& e, const Scope& scope);

    Type check_cell_method(const Expr& e, const Scope& scope);

    Type check_protect_constructor(const Expr& e, const std::string& path, const Scope& scope,
                                   const Type* expected);

    Type check_owned_text_copy(const Expr& e, const Type& input) {
        ExprInfo info;
        info.builtin = Builtin::StringFrom;
        info.type = input.kind == Kind::Never ? input : owned_string_type();
        return record(e, std::move(info));
    }

    Type check_float_method(const Expr& e, const Scope& scope, const Type& receiver);
    Type check_checked_div_method(const Expr& e, const Scope& scope, const Type& receiver);

    Type check_method(const Expr& e, const Scope& scope, const Type* expect);

    Type check_vector_method(const Expr& e, const Scope& scope, const Type& vector);

    Type check_slice_method(const Expr& e, const Scope& scope, const Type& slice);

    static bool is_slice_method_name(std::string_view name) {
        return name == "len" || name == "is_empty" || name == "get" || name == "first" || name == "last";
    }

    // -- 태스크와 채널 ---------------------------------------------------

    // `.await`, task::scope 및 spawn은 async fn의 본문에서만 쓸 수 있으며,
    // 계약이나 assert 술어, 소멸자에서는 절대 쓸 수 없다.
    void require_task_context(Position pos, const std::string& what);

    // 피연산자는 즉시 소비되는 비동기 연산으로 검사한다.
    Type check_operand(const Expr& operand, const Scope& scope) {
        const Expr* saved = std::exchange(immediate_, &operand);
        const Type t = check_expr(operand, scope);
        immediate_ = saved;
        return t;
    }

    Type check_await(const Expr& e, const Scope& scope);

    // 직접 await되지 않으면 거부한다. 본문은 블록 하나여야 하며 결과는 void다.
    Type check_scope(const Expr& e, const Scope& scope);

    // task::scope 또는 task::timeout_at의 본문을 바깥 이름을 가리는 새
    // 바인더(타입 TaskScope) 아래에서 검사하며, 본문은 void이다.
    void check_scope_body(const Expr& e, const Expr& block, const Scope& scope, const char* what);

    // `task::timeout_at(deadline, async |s| { ... }).await` => bool: 본문이 완료되면
    // true, 마감 시각이 먼저 지나면 false이다. 마감 시각은
    // 바인더가 생기기 전에 호출자의 스코프에서 검사되는 절대 i32 틱이며,
    // 그 범위는 평가할 때 검증한다.
    Type check_timeout(const Expr& e, const Scope& scope);

    Type check_channel_method(const Expr& e, const Scope& scope);

    Type check_sync_method(const Expr& e, const Scope& scope, const Type& receiver,
                           const Type& target_type, bool shared_owner);

    Type check_scope_method(const Expr& e, const Scope& scope, const Type& binder);

    Type check_integer_unit_convert(const Expr& e, const Scope& scope, const Type& receiver);

    // CL-07: 네이티브 워커 스레드 경계에서의 Sync/Send 정적 판정이다.
    // Sync: 여러 스레드에서 공유 참조(&T)로 안전하게 읽을 수 있는 타입. Cell<i32>와 이를 포함한 복합 타입은 !Sync다.
    // Send: 소유권을 다른 스레드로 옮길 수 있는 타입. 참조/스코프/클로저와 !Sync를 감싼 Arc<T>는 !Send다.
    struct SendSyncMemo;
    static bool eval_send_sync(const Type& t, bool want_sync, SendSyncMemo& memo);
    static bool is_sync_type(const Type& t);
    static bool is_send_type(const Type& t);

    // 역참조로 읽을 수 있는 복사 타입이다. 03-safety의 Copy 가운데 시제품이 대여한 패턴에서 묶는 스칼라
    // (bool, i32, i64, f32, f64와 단위 수량)만 받는다. 범위 타입과 그 밖의 값은 아직 받지 않는다.
    static bool dereferenceable_copy(const Type& type) {
        if (type.is_borrowed() || type.owned_text || type.structure) return false;
        return type.kind == Kind::Bool || type.kind == Kind::Int32 || type.kind == Kind::Int64 ||
               type.kind == Kind::Float32 || type.kind == Kind::Number;
    }

    // `*name`은 대여한 패턴이 묶은 복사 가능한 스칼라만 읽는다. 결과는 그 바인딩의 타입(단위 포함)의 사본이다.
    // 복사할 수 없는 대여 값의 역참조는 대여에서 소유 값을 빼내므로 E_BORROW, 대여한 바인딩이지만 아직 받지 않는
    // 타입(u8 등 다른 정수, 범위 타입, str)은 지원 범위 밖이므로 E_TYPE, 참조가 아닌 값도 E_TYPE이다.
    Type check_dereference(const Expr& e, const Scope& scope);

    Type check_unary(const Expr& e, const Scope& scope, const Type* expect = nullptr);

    Type check_slice_borrow(const Expr& e, const Scope& scope, bool is_mut, const Type* expect);

    bool is_param_borrowed_slice_origin(const Expr& expr, const Scope& scope,
                                        std::string* local_name = nullptr) const;
    void check_slice_return_origin(const Expr& expr, const Scope& scope) const;

    Type check_assign(const Expr& e, const Scope& scope);

    Type check_binary(const Expr& e, const Scope& scope, const std::string& op,
                      const Type* expect = nullptr);

    // 온도 점(아핀 단위: Cel 또는 [degF])이 관여하는 산술이다.
    // 두 피연산자는 모두 수이고 적어도 하나는 점이다. 허용되는 것은 다음뿐이다.
    //   P - P => P의 고유 간격 (Cel => K, [degF] => [degR])
    //   P + D, D + P, P - D => P, 여기서 D는 정확히 P의 고유 간격이다.
    // 그 밖의 점 합과 차는 거부한다. 양쪽 모두 P의 척도 위에 있으므로
    // 값은 일반 f64 `+`/`-`로 결합한다.
    // 두 온도 점의 덧셈과 눈금이 다른 점끼리의 연산은 E_UNIT으로 거부한다.
    static Type check_point_arithmetic(const Expr& e, const std::string& op, const Type& left,
                                       const Type& right);

    // -- 배열 ---------------------------------------------------------------

    // 배열 원소 하나를 검사한다. `want`는 (문맥이나 앞선 원소에서 온) 기대 원소 타입이며,
    // 아무것도 이를 제약하지 않으면 null이다.
    Type check_element(const Expr& arg, const Scope& scope, const Type* want) {
        const Type t = want ? check_expected(arg, scope, *want) : check_expr(arg, scope);
        require_value(t, arg.pos, "an array element");
        require_storable_text(t, arg.pos);
        return t;
    }

    Type check_array(const Expr& e, const Scope& scope, const Type* expect);

    Type check_index(const Expr& e, const Scope& scope);

    Type check_cast(const Expr& e, const Scope& scope);

    void forget_expr(const Expr& e);

    const Program& program_;
    mutable const MethodTypeBinding* type_binding_ = nullptr;
    bool structures_collected_ = false;
    bool declarations_collected_ = false;
    mutable std::vector<StructInfo*> deferred_destructor_layouts_{};
    mutable std::vector<StructInfo*> deferred_indirection_layouts_{};
    mutable std::unordered_set<const Structure*> active_structure_instances_;
    std::map<std::string, const Constant*> constants_;
    std::map<const Constant*, ExprInfo> constant_values_;
    std::set<const Constant*> pending_constants_;
    struct ConstexprBody {
        const Function* function;
        std::size_t depth;
    };
    std::vector<ConstexprBody> constexpr_active_;
    std::map<const Function*, std::size_t> constexpr_depth_;
    bool checking_constant_value_ = false;
    const Function* current_function_ = nullptr;
    ClosureCaptureContext* closure_captures_ = nullptr;
    bool in_contract_ = false;
    bool in_phi_map_ = false;
    const Expr* scoped_spawn_call_ = nullptr;
    int unsafe_depth_ = 0;
    std::unordered_map<std::string, Signature> extern_functions_;
    const Scope* predicate_outer_ = nullptr; // 실행 중인 술어가 관찰만 할 수 있는 바인딩이다.
    LoopBreaks* loop_break_ = nullptr; // break가 대상으로 하는 현재 루프다.
    const Type* cast_expect_ = nullptr; // 바깥 `as T` 캐스트가 피연산자에 전달하는 문맥 타입이다.
    Callers callers_;
    std::unordered_set<const Function*> writes_output_;
    bool uses_owned_ = false;
    FunctionSet live_io_effects_;
    FunctionSet ffi_effects_;
    FunctionSet phi_reveal_effects_;
    FunctionSet phi_map_effects_;
    FunctionSet assertion_effects_;
    FunctionSet debug_hook_effects_;
    FunctionSet unsafe_block_effects_;
    std::unordered_set<const Function*> reads_input_; // io::read_line을 직접 호출하는 함수다.
    std::unordered_set<const Function*> task_effects_; // 태스크, 채널, 원자 변수 또는 시계에 대한 관찰 가능한 연산이다.
    struct RestrictedCall {
        Position pos;
        const Function* callee;
        const char* context;
        std::string display_name{};
    };
    struct SupervisedChild {
        Position pos;
        const Function* callee;
        std::string name;
    };
    std::unordered_set<const Function*> cell_writes_;
    std::vector<RestrictedCall> restricted_calls_;
    std::vector<SupervisedChild> supervised_children_;
    std::vector<Diagnostic> prefix_diagnostics_;
    std::unordered_map<const Statement*, BindingUse> binding_uses_;
    std::unordered_map<const Statement*, MoveQueries::CheckedValue> checked_vars_; // 다시 대입할 수 있는 검사 대상 선언이다.
    std::size_t local_body_recovery_limit_ = 0;
    bool sort_body_diagnostics_ = false;
    const Function* diagnostic_origin_ = nullptr; // 실패한 가장 안쪽의 선언 또는 본문이다.
    // 정의 지점 검사의 버리는 분석에서만 쓴다. 시험하는 선언과 다른 제네릭 메서드의 특수화가 실패하면
    // 그 오류는 그 메서드의 몫이므로 시험 결과를 판정하지 않는다.
    const Function* probe_root_ = nullptr;
    const Function* probe_body_ = nullptr; // 시험 특수화의 본문이다.
    bool probe_foreign_failure_ = false;
    bool concept_probe_ = false;
    std::uint32_t concept_probe_file_ = 0;
    enum class ProbePhase { Before, Statements, AfterStatements, Moves };
    ProbePhase probe_phase_ = ProbePhase::Before; // 시험 특수화 본문의 검사 단계다.
    std::size_t probe_statement_ = 0;             // 검사하다 실패한 최상위 문장의 번호다.
    const Expr* immediate_ = nullptr; // `.await` 또는 `.spawn(...)`이 소비하는 피연산자다.
    const Expr* discarded_call_ = nullptr; // `let _ =`가 바로 폐기하는 초기화 식이다.
    int scope_depth_ = 0;             // 현재 함수를 감싸는 task::scope 본문들이다.
    mutable const LocalTypes* local_types_ = nullptr;
    const LocalFunctions* local_functions_ = nullptr;
    std::unordered_map<const Statement*, const StructInfo*> local_declarations_;
    std::unordered_map<const Function*, Inference> inference_;
    std::unordered_map<const Function*, bool> text_bodies_;
    Analysis& analysis_;
    const MarkerIdentities* marker_identities_;
    const Analysis* compiled_cell_;
    FunctionSet checking_defaults_;
    bool uses_frozen_defaults_ = false;
    bool checking_cell_ = false;
    bool has_cell_specializations_ = false;
    bool doc_omissions_ = false;
    bool in_cell_ = false;
    bool in_closure_ = false;
    mutable bool checking_test_only_decl_ = false;
    FunctionSet test_only_locals_;
    mutable InferCtx* infer_ctx_ = nullptr;
    Unit mm_;
};

inline void Checker::forget_expr(const Expr& e) {
    for (const Expr& arg : e.args) forget_expr(arg);
    for (const Statement& st : e.body) forget_statement(st);
}

inline void Checker::forget_statement(const Statement& st) {
    binding_uses_.erase(&st);
    checked_vars_.erase(&st);
    local_declarations_.erase(&st);
    for (const Expr& v : st.values) forget_expr(v);
    if (st.function) forget_function(*st.function);
}

inline void Checker::forget_function(const Function& fn) {
    text_bodies_.erase(&fn);
    inference_.erase(&fn);
    constexpr_depth_.erase(&fn);
    callers_.erase(&fn);
    for (auto& [_, list] : callers_) std::erase(list, &fn);
    writes_output_.erase(&fn);
    live_io_effects_.erase(&fn);
    ffi_effects_.erase(&fn);
    phi_reveal_effects_.erase(&fn);
    phi_map_effects_.erase(&fn);
    assertion_effects_.erase(&fn);
    debug_hook_effects_.erase(&fn);
    unsafe_block_effects_.erase(&fn);
    reads_input_.erase(&fn);
    task_effects_.erase(&fn);
    cell_writes_.erase(&fn);
    checking_defaults_.erase(&fn);
    test_only_locals_.erase(&fn);
    if (diagnostic_origin_ == &fn) diagnostic_origin_ = nullptr;
    std::erase_if(restricted_calls_, [&](const RestrictedCall& rc) { return rc.callee == &fn; });
    std::erase_if(supervised_children_, [&](const SupervisedChild& sc) { return sc.callee == &fn; });
    for (const auto& c : fn.contracts) forget_expr(c.predicate);
    for (const auto& def : fn.defaults) {
        if (def) forget_function(*def);
    }
    for (const Statement& st : fn.body) forget_statement(st);
}

inline MethodTypeBinding make_type_binding(const std::vector<FieldName>& params, const std::vector<Type>& arguments) {
    MethodTypeBinding binding{params[0].name, arguments[0], {}};
    for (std::size_t i = 1; i < params.size() && i < arguments.size(); ++i) {
        binding.extra.emplace_back(params[i].name, arguments[i]);
    }
    return binding;
}

} // namespace salus::engine_detail
