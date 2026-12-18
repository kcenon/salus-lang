// 파서가 만든 Program을 정적으로 검사하고 실행한다.
//
// 설계 개요
// ---------------
// * `Checker`는 모든 정적 규칙(이름, 인수 개수, 타입, 단위, 프레임
//   및 PHI 보호)을 수행하고 `Analysis`를 만든다. 이는 함수 시그니처와
//   각 `Expr*`를 해석된 타입 및 호출/메서드/캐스트 정보에 대응시키는
//   부가 테이블로 이루어진다.
// * `Interpreter`는 그 부가 테이블만 사용해 프로그램을 평가한다. 타입을
//   다시 계산하지 않으므로 검사와 평가가 어긋날 수 없다.
// * `execute`는 실행할 바로 그 프로그램에 대해 항상 검사기를 먼저 실행하므로,
//   정적으로 잘못된 프로그램은 아무 출력도 내지 않는다.
//
// 진단에는 소스 줄, 문자열 리터럴 내용 또는 보호된 데이터의 값이 절대 포함되지 않는다.
// 타입, 단위, 프레임 및 식별자만 언급한다.

#include "analysis.hpp"
#include "arc_storage.hpp"
#include "engine_internal.hpp"
#include "engine_interpreter.hpp"
#include "engine_checker.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "modules.hpp"
#include "native_text.hpp"
#include "ownership.hpp"
#include "pattern_coverage.hpp"
#include "repl.hpp"
#include "scalar_io.hpp"
#include "scheduler.hpp"
#include "spatial.hpp"
#include "syntax.hpp"
#include "units.hpp"
#include "vector_retain.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus {
namespace {

using namespace detail;
using namespace engine_detail;

// ---------------------------------------------------------------------------
// 검사기
// ---------------------------------------------------------------------------


// 모듈 표현식 메타데이터는 모듈만큼 오래 유지된다. 콘솔 셀의
// 트리는 부분 타입 검사 후를 포함해 submit이 반환될 때까지만 유지된다.
struct CellMetadata {
    Analysis& analysis;
    const Statement& cell;
    const CellBindings& bindings;
    std::size_t module_markers;

    void erase(const Pattern& pattern) {
        analysis.patterns.erase(&pattern);
        for (const PatternField& field : pattern.fields) erase(field.pattern);
    }
    void erase(const Expr& e) {
        analysis.exprs.erase(&e);
        for (const MatchArm& arm : e.arms)
            for (const Pattern& pattern : arm.patterns) erase(pattern);
        for (const Expr& arg : e.args) erase(arg);
        for (const Statement& st : e.body) erase(st);
    }
    void erase(const Statement& st) {
        analysis.locals.erase(&st);
        for (const Pattern& pattern : st.patterns) erase(pattern);
        for (const Expr& value : st.values) erase(value);
    }
    static bool keeps_marker(const Type& type, const StructInfo* marker) {
        const Type& leaf = leaf_type(type);
        if (marker->coordinate_marker && (leaf.frame.marker == marker->coordinate_marker ||
                                          leaf.target.marker == marker->coordinate_marker))
            return true;
        if (leaf.structure == marker) return true;
        if (leaf.kind != Kind::Struct) return false;
        if (leaf.structure->type_argument) {
            for (const auto& arg : leaf.structure->all_type_arguments()) {
                if (keeps_marker(arg, marker)) return true;
            }
            return false;
        }
        if (leaf.structure->vector_element) return keeps_marker(*leaf.structure->vector_element, marker);
        if (leaf.structure->tuple)
            return std::ranges::any_of(leaf.structure->fields, [&](const Type& field) { return keeps_marker(field, marker); });
        if (leaf.structure->arc) return keeps_marker(leaf.structure->fields.front(), marker);
        if (is_option(leaf)) return keeps_marker(option_payload(*leaf.structure), marker);
        if (!is_checked_result(leaf)) return false;
        return keeps_marker(result_success_type(*leaf.structure), marker) ||
               keeps_marker(result_error_type(*leaf.structure), marker);
    }
    ~CellMetadata() {
        erase(cell);
        auto& markers = analysis.local_structures;
        std::unordered_set<const StructInfo*> unused;
        for (auto marker = markers.begin() + module_markers; marker != markers.end(); ++marker) {
            const auto* info = &(*marker)->info;
            const bool bound = std::ranges::any_of(bindings.types.locals, [&](const auto& binding) {
                return keeps_marker(binding.second, info);
            });
            if (!bound) unused.insert(info);
        }
        // 중첩 Result가 다른 Result를 가리킬 수 있어 삭제 대상을 먼저 모두 모은다.
        std::unordered_set<const StructInfo*> expired;
        auto collect_expired = [&](const auto& table) {
            for (const auto& entry : table) {
                const StructInfo& info = entry.second.info;
                if (std::ranges::any_of(unused, [&](const StructInfo* marker) {
                        return keeps_marker(struct_type(info), marker);
                    }))
                    expired.insert(&info);
            }
        };
        collect_expired(analysis.explicit_results);
        collect_expired(analysis.options);
        collect_expired(analysis.arcs);
        collect_expired(analysis.tuples);
        collect_expired(analysis.vectors);
        for (const auto& [_, instances] : analysis.structure_instances)
            for (const auto& entry : instances) {
                const StructInfo& info = entry.second;
                if (std::ranges::any_of(unused, [&](const StructInfo* marker) {
                        return keeps_marker(struct_type(info), marker);
                    }))
                    expired.insert(&info);
            }
        const auto is_expired = [&](const auto& entry) { return expired.contains(&entry.second.info); };
        std::erase_if(analysis.explicit_results, is_expired);
        std::erase_if(analysis.options, is_expired);
        std::erase_if(analysis.arcs, is_expired);
        std::erase_if(analysis.tuples, is_expired);
        std::erase_if(analysis.vectors, is_expired);
        for (auto& [_, instances] : analysis.structure_instances)
            std::erase_if(instances, [&](const auto& entry) { return expired.contains(&entry.second); });
        std::erase_if(markers, [&](const auto& marker) {
            return unused.contains(&marker->info);
        });
    }
};

} // namespace

// 생성 시 모듈을 Library 모드로 검사하고, 콘솔은 비동기 <repl> 함수로 등록한다.
struct ReplSession::Impl {
    Program module;
    detail::Analysis analysis;
    Function console;
    Checker checker;
    coop::Scheduler scheduler;
    std::ostream& audit;
    ReplInterpreter interpreter;
    detail::CellBindings bindings;
    std::size_t module_markers = 0;

    Impl(Program program, std::istream& in, std::ostream& out, std::ostream& errors)
        : module(std::move(program)), checker(module, analysis), scheduler(RunOptions{}), audit(errors),
          interpreter(analysis, in, out, errors, scheduler, true) {
        checker.check_module(ModuleCheck::Library);
        module_markers = analysis.local_structures.size();
        console.name = "<repl>";
        console.is_async = true;
        analysis.signatures.emplace(&console, detail::Signature{{}, void_type()});
    }

    void clear_bindings() {
        interpreter.clear_values();
        bindings = {};
    }
};

ReplSession::ReplSession(Program module, std::istream& in, std::ostream& out, std::ostream& audit)
    : impl_(std::make_unique<Impl>(std::move(module), in, out, audit)) {}
ReplSession::~ReplSession() = default;

std::string ReplSession::submit(std::string_view source, bool type_only) {
    Impl& s = *impl_;
    const Statement cell = parse_repl_cell(source);
    if (type_only && cell.kind != Statement::Kind::Tail && cell.kind != Statement::Kind::Expression)
        fail(cell.pos, "E_TYPE", "expected an expression after :type");
    CellMetadata metadata{s.analysis, cell, s.bindings, s.module_markers};
    auto types = s.bindings.types;
    const auto type = s.checker.check_cell(cell, types, s.console);
    auto moves = check_cell_moves(cell, s.bindings.moves, s.checker.move_queries());
    if (type_only) return type_text(type);

    std::string result;
    try {
        s.scheduler.run(s.interpreter.run_cell(cell, result), cell.pos, s.scheduler.now());
    } catch (const Diagnostic&) {
        // 이중 패닉은 루트가 재개되기 전에 모든 태스크를 멈출 수 있다. 그
        // 남은 등록은 언어의 정지 규칙에 따라 버려진다.
        s.interpreter.abandon_after_panic();
        s.clear_bindings();
        throw;
    }
    s.bindings.types = std::move(types);
    s.bindings.moves = std::move(moves);
    if (cell.kind == Statement::Kind::Let) return cell.name + " : " + type_text(type);
    if (cell.kind == Statement::Kind::LetElse) {
        const auto entry = s.analysis.patterns.find(&cell.patterns.front());
        if (entry != s.analysis.patterns.end()) for (const auto& b : entry->second.bindings) {
            if (!result.empty()) result += ", ";
            result += b.name + " : " + type_text(b.type);
        }
    }
    return result;
}

std::string ReplSession::ownership(std::string_view name) const {
    return detail::binding_ownership(impl_->bindings, name);
}

std::string detail::binding_ownership(const CellBindings& bindings, std::string_view name) {
    const std::string key(name);
    const auto* type = bindings.types.find(key);
    if (!type) fail({}, "E_NAME", "unknown binding");
    const auto& paths = bindings.moves.at(key);
    const char* status = paths.contains(std::vector<std::string>{}) ? "moved" :
                         !paths.empty() ? "partially moved" : is_owned(*type) ? "owned" : "copy";
    return key + " : " + type_text(*type) + " (" + status + ")";
}

void ReplSession::set_trace(bool enabled) {
    impl_->scheduler.set_trace(enabled ? &impl_->audit : nullptr);
}

void ReplSession::close() {
    Impl& s = *impl_;
    s.clear_bindings(); // 등록은 비워질 때까지 모든 살아 있는 소유 값을 유지한다.
    if (s.interpreter.has_registrations())
        s.scheduler.run(s.interpreter.close_cell_scope(), {}, s.scheduler.now());
}

// 시드 함수와, 그중 하나를 전이적으로 호출할 수 있는 모든 함수이다.
detail::FunctionSet detail::reaching_callers(const Callers& callers, const FunctionSet& seeds) {
    FunctionSet result = seeds;
    std::vector<const Function*> pending(seeds.begin(), seeds.end());
    while (!pending.empty()) {
        const Function* callee = pending.back();
        pending.pop_back();
        const auto it = callers.find(callee);
        if (it == callers.end()) continue;
        for (const Function* caller : it->second) {
            if (result.insert(caller).second) pending.push_back(caller);
        }
    }
    return result;
}

detail::BuiltinEnum::BuiltinEnum(std::string name, std::vector<std::pair<std::string, std::vector<Type>>> members,
                                 StructInfo::ResultKind result_kind) {
    decl.name = std::move(name);
    decl.exported = true;
    auto& variants = decl.variants.emplace();
    variants.reserve(members.size());
    for (auto& [member, fields] : members) {
        EnumVariant& variant = variants.emplace_back();
        variant.name.name = member;
        variant.form = fields.empty() ? VariantForm::Unit : VariantForm::Tuple;
        variant.fields.resize(fields.size());
        const auto tag = static_cast<std::int32_t>(info.variants.size());
        info.variant_indices.emplace(member, tag);
        VariantInfo& layout = info.variants.emplace_back();
        layout.decl = &variant;
        layout.tag = tag;
        layout.fields = std::move(fields);
        for (const auto& field : layout.fields)
            if (field.structure) info.depth = std::max(info.depth, field.structure->depth + 1);
    }
    info.decl = &decl;
    info.state = StructInfo::State::Ready;
    info.result_kind = result_kind;
}

detail::Type detail::checked_error_type() {
    const Type coordinate = simple_type(Kind::Int64);
    static const BuiltinEnum error("Error", {{"OutOfRange", {coordinate, coordinate, coordinate}}});
    return struct_type(error.info);
}

detail::Type detail::parse_error_type() {
    static const BuiltinEnum error("ParseError", {{"InvalidScalar", {}}, {"OutOfRange", {}}});
    return struct_type(error.info);
}

detail::Type detail::checked_result_type(bool has_byte) {
    static const BuiltinEnum unit("Result<void>", {{"Ok", {}}, {"Err", {checked_error_type()}}}, StructInfo::ResultKind::Concrete);
    static const BuiltinEnum byte("Result<u8>", {{"Ok", {simple_type(Kind::UInt8)}}, {"Err", {checked_error_type()}}},
                                  StructInfo::ResultKind::Concrete);
    return struct_type(has_byte ? byte.info : unit.info);
}

bool detail::is_checked_result(const Type& type) {
    return type.kind == Kind::Struct && type.structure->result_kind != StructInfo::ResultKind::None;
}

bool detail::is_option(const Type& type) {
    return type.kind == Kind::Struct && type.structure->optional;
}

bool detail::is_unit_enum(const Type& type) {
    return type.kind == Kind::Struct && !type.structure->variants.empty() &&
        !is_option(type) && !is_checked_result(type) &&
        std::ranges::all_of(type.structure->variants, [](const VariantInfo& v) { return v.fields.empty(); });
}

const detail::Type& detail::option_payload(const StructInfo& option) {
    return option.variants.front().fields.front();
}

bool detail::is_unit_result(const Type& type) {
    return is_checked_result(type) && type.structure->result_kind == StructInfo::ResultKind::Concrete &&
        type.structure->variants.front().fields.empty();
}

bool detail::is_main_result(const Type& type) {
    return type.kind == Kind::Struct && type.structure == checked_result_type(false).structure;
}

const detail::Type& detail::result_success_type(const StructInfo& result) {
    static const Type unit;
    const auto& fields = result.variants.front().fields;
    return fields.empty() ? unit : fields.front();
}

const detail::Type& detail::result_error_type(const StructInfo& result) {
    return result.variants.at(1).fields.front();
}

std::size_t detail::GenericEnumHash::operator()(const GenericEnumKey& key) const {
    std::size_t hash = std::hash<std::string>{}(key.payload_type);
    for (const void* identity : std::array<const void*, 4>{key.payload_nominal, key.payload_frame,
                                                            key.payload_target, key.error_nominal})
        hash = hash * 31 + std::hash<const void*>{}(identity);
    return hash;
}

std::size_t detail::TupleHash::operator()(const std::vector<GenericEnumKey>& key) const {
    std::size_t hash = key.size();
    for (const auto& field : key) hash = hash * 31 + GenericEnumHash{}(field);
    return hash;
}

detail::Analysis detail::analyze(const Program& program, bool require_main, Callers* callers, Effects* effects,
                                 const MarkerIdentities* markers) {
    Analysis analysis;
    Checker(program, analysis, markers).check_module(require_main ? ModuleCheck::Program : ModuleCheck::Library,
                                                     callers, nullptr, 1, effects);
    return analysis;
}

detail::Analysis detail::analyze_repl_cell(const Program& program, const Effects& effects, const Function& cell,
                                          CellBindings& staged, FunctionSet* required_pure, const MarkerIdentities* markers,
                                          const Analysis* compiled_cell) {
    Analysis analysis;
    Checker checker(program, analysis, markers, compiled_cell);
    checker.prepare_cell_signatures();
    auto& signature = analysis.signatures.emplace(&cell, Signature{{}, void_type()}).first->second;
    for (const auto& param : cell.params) signature.params.push_back(staged.types.locals.at(param.name));
    const auto& statement = cell.body.front();
    const Type result = checker.check_cell(statement, staged.types, cell, &effects);
    if (statement.kind != Statement::Kind::Let) signature.result = result;
    staged.moves = check_cell_moves(statement, staged.moves, checker.move_queries());
    if (required_pure) *required_pure = checker.required_pure(effects);
    return analysis;
}

std::vector<const Expr*> detail::cell_expressions(const Statement& cell, const Analysis& analysis) {
    std::vector<const Expr*> pending, result;
    std::unordered_set<const Expr*> visited;
    for (const Expr& value : cell.values) pending.push_back(&value);
    while (!pending.empty()) {
        const Expr* e = pending.back();
        pending.pop_back();
        if (!visited.insert(e).second) continue;
        if (const auto checked = analysis.exprs.find(e); checked != analysis.exprs.end()) {
            result.push_back(e);
            for (const auto& argument : checked->second.default_arguments)
                pending.push_back(&argument.second->default_expression());
        }
        for (const Expr& child : e->args) pending.push_back(&child);
        for (const Statement& st : e->body)
            for (const Expr& value : st.values) pending.push_back(&value);
    }
    return result;
}

void detail::collect_diagnostics(const Program& program, bool require_main, std::size_t limit,
                                 std::vector<Diagnostic>& diagnostics, bool doc_omissions) {
    Analysis analysis;
    try {
        const auto mode = doc_omissions ? ModuleCheck::DocLibrary :
            require_main ? ModuleCheck::Program : ModuleCheck::Library;
        Checker(program, analysis).check_module(mode, nullptr, &diagnostics, limit);
    } catch (const Diagnostic& diagnostic) {
        // 선언 또는 모듈 전체의 효과 검사는 본문별로 복구할 수 없다.
        diagnostics.push_back(diagnostic);
    }
}

bool detail::analyze_document(const Program& program, Analysis& analysis) {
    try { Checker(program, analysis).check_module(ModuleCheck::Editor); }
    catch (const Diagnostic&) { return false; } // 잘못된 선언도 여전히 구문상의 위치를 가진다.
    return true;
}

std::string detail::type_spelling(const Type& type) {
    return type_text(type);
}

bool detail::is_protected_type(const Type& type) {
    return engine_detail::is_protected(type);
}

std::string detail::type_identity(const Type& type) {
    if (type.kind == Kind::Closure) {
        const auto& fn = type.closure->body;
        return std::to_string(fn.pos.file) + ":" + fn.name;
    }
    if (is_option(type)) return "Option<" + type_identity(option_payload(*type.structure)) + ">";
    if (is_checked_result(type)) {
        return "Result<" + type_identity(result_success_type(*type.structure)) + "," +
               type_identity(result_error_type(*type.structure)) + ">";
    }
    if (type.kind == Kind::Array)
        return "[" + type_identity(*type.element) + ";" + std::to_string(type.length) + "]";
    if (type.kind == Kind::RangeValue) {
        const Structure& decl = *type.structure->decl;
        return "range:" + scoped_name(decl.pos.file, decl.name) + "@" + position_text(decl.pos);
    }
    if (type.kind == Kind::Struct) {
        const StructInfo& structure = *type.structure;
        if (&structure == checked_error_type().structure) return "builtin:Error";
        if (&structure == parse_error_type().structure) return "builtin:ParseError";
        if (structure.owned_future) {
            const auto& closure = *structure.owned_future;
            std::string identity = "future:" + scoped_name(structure.decl->pos.file, structure.decl->name) + "(";
            for (std::size_t i = 0; i < structure.fields.size(); ++i)
                identity += closure.captures[i].name + ":" + type_identity(structure.fields[i]) + ",";
            return identity + ")->" + type_identity(closure.future_result);
        }
        if (structure.tuple) {
            std::string identity = "(";
            for (const auto& field : structure.fields) identity += type_identity(field) + ",";
            return identity + ")";
        }
        if (structure.vector_element) return "Vec<" + type_identity(*structure.vector_element) + ">";
        if (structure.arc) return "Arc<" + type_identity(structure.fields.front()) + ">";
        if (structure.coordinate_marker) return "struct:" + structure.coordinate_marker->qualified_name;
        const auto nominal = "nominal:" + scoped_name(structure.decl->pos.file, structure.decl->name);
        if (!structure.type_argument) return nominal;
        std::string out = nominal + "<";
        const auto args = structure.all_type_arguments();
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (i) out += ",";
            out += type_identity(args[i]);
        }
        out += ">";
        return out;
    }
    if (type.kind == Kind::Point && type.frame.marker)
        return "Point3<" + type.frame.marker->qualified_name + ">";
    if (type.owned_text) return "String";
    return type_text(type);
}

void check(const Program& program, bool require_main) {
    detail::analyze(program, require_main);
}

} // namespace salus
