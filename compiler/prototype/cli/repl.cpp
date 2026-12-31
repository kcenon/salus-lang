#include "repl.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "mir.hpp"
#include "mir_verify.hpp"
#include "modules.hpp"
#include "native_object.hpp"
#include "project.hpp"
#include "recording.hpp"
#include "reload_interface.hpp"
#include "scalar_io.hpp"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

namespace salus {
namespace {

constexpr std::string_view help =
    ":help            show commands\n"
    ":type EXPR       show the type without evaluating the expression\n"
    ":own NAME        inspect the binding's ownership\n"
    ":trace on|off    toggle scheduler events\n"
    ":load PATH       load a Salus module into a fresh scope\n"
    ":reset           clear bindings and keep the loaded module\n"
    ":{ ... :}        enter one cell on multiple lines\n"
    ":quit            leave the REPL (EOF also quits)\n";

constexpr std::string_view whitespace = " \t\n\v\f\r";
constexpr std::string_view native_usage = "usage: salus repl --engine native [--sanitize-native] [--input FILE] MODULE.sal|FILE.salproj\n";

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(whitespace);
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(whitespace) - first + 1);
}

enum class PromptLine { Single, Multiline };

// 여러 줄 셀은 소스로 모은다. 닫는 줄만 명령으로 해석한다.
std::optional<PromptLine> read_prompt_line(std::istream& commands, std::ostream& diagnostics, bool interactive,
                                     std::string& line) {
    const auto read = [&](std::string_view prompt) {
        if (interactive) diagnostics << prompt << std::flush;
        if (!diagnostics) return false;
        if (!std::getline(commands, line)) {
            if (interactive) diagnostics << '\n';
            return false;
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
    };
    if (!read("salus> ")) return std::nullopt;
    if (trim(line) != ":{") return PromptLine::Single;
    std::string block;
    while (read("  ...> ")) {
        if (trim(line) == ":}") {
            line.swap(block);
            return PromptLine::Multiline;
        }
        block.append(line).push_back('\n');
    }
    diagnostics << "unterminated multiline cell discarded\n";
    return std::nullopt;
}

enum class ReplEngineOption { Mir, Ast, Native };

struct Options {
    std::optional<std::string> module, input;
    std::optional<ReplEngineOption> engine;
    bool sanitize_native = false;
};

std::optional<Options> parse_options(int argc, char** argv, std::ostream& diagnostics) {
    Options options;
    for (int i = 0; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--input" && !options.input && i + 1 < argc) {
            options.input = argv[++i];
        } else if (arg == "--sanitize-native" && !options.sanitize_native) {
            options.sanitize_native = true;
        } else if (arg == "--engine") {
            if (options.engine.has_value() || i + 1 == argc) {
                diagnostics << native_usage;
                return std::nullopt;
            }
            const std::string_view val = argv[++i];
            if (val == "mir") options.engine = ReplEngineOption::Mir;
            else if (val == "ast") options.engine = ReplEngineOption::Ast;
            else if (val == "native") options.engine = ReplEngineOption::Native;
            else {
                diagnostics << native_usage;
                return std::nullopt;
            }
        } else if (arg.empty() || arg.starts_with('-') || options.module) {
            diagnostics << (options.engine == ReplEngineOption::Native
                                ? native_usage
                                : "usage: salus repl [--input FILE] [MODULE.sal]\n");
            return std::nullopt;
        } else {
            options.module = arg;
        }
    }
    if (options.sanitize_native && options.engine != ReplEngineOption::Native) {
        diagnostics << native_usage;
        return std::nullopt;
    }
    return options;
}

// 진단은 범주와 위치를 표시한다. 읽지 않은 바인딩의 진단에는 선언 이름도 표시한다.
// 셀의 식, 파일 경로, 프로그램 입력은 콘솔 출력에 그대로 반영하지 않는다.
void report(std::ostream& out, const Diagnostic& d, std::string_view where) {
    out << where << ':' << d.pos.line << ':' << d.pos.column << ": [" << d.code << "] ";
    if (d.unused_binding || d.code == "E_AST") out << d.message;
    else if (d.code == "E_RUNTIME") out << "execution failed; bindings cleared";
    else if (d.code == "E_NAME") out << "unknown or duplicate name";
    else if (d.code == "E_MOVE") out << "invalid use of ownership";
    else if (d.code == "E_UNIT") out << "incompatible units";
    else if (d.code == "E_PHI") out << "protected data cannot be used here";
    else if (d.code == "E_SYNTAX") out << "invalid Salus syntax";
    else out << "static check failed";
    out << '\n';
}

void report_native_detail(std::ostream& out, const Diagnostic& d, std::string_view where) {
    out << where << ':' << d.pos.line << ':' << d.pos.column << ": [" << d.code << "] " << d.message << '\n';
}

constexpr std::string_view native_help =
    "EXPR             evaluate a checked expression (end with ; to discard the result)\n"
    "let NAME = EXPR  keep an immutable binding (var declares a mutable binding)\n"
    ":type EXPR       show the type without evaluating the expression\n"
    ":own NAME        inspect the binding's ownership\n"
    ":load PATH       load a Salus module or project into a fresh scope\n"
    ":reset           clear bindings and keep the loaded module and breakpoints\n"
    ":{ ... :}        enter one cell on multiple lines\n"
    ":reload          compile and load updated function bodies\n"
    ":break NAME      add a breakpoint before nested calls to an entry or qualified function\n"
    ":breaks          list native call breakpoints\n"
    ":clear [NAME]    clear one native call breakpoint or all of them\n"
    ":help            show commands\n"
    ":quit            leave the REPL (EOF also quits)\n";

constexpr std::string_view native_pause_help =
    ":reload        compile and load updated function bodies\n"
    ":break NAME    add a native call breakpoint\n"
    ":breaks        list native call breakpoints\n"
    ":clear [NAME]  clear one native call breakpoint or all of them\n"
    ":continue      enter the pending call and continue execution\n"
    ":cancel        unwind the current invocation\n"
    ":help          show paused commands\n"
    ":quit          unwind the invocation and leave the REPL (EOF also quits)\n";

void print_native_number(std::ostream& output, double number, std::string_view unit) {
    output << format_number(number);
    if (!unit.empty()) output << ' ' << unit;
    output.put('\n');
}

bool is_native_value(const detail::Type& type, bool allow_owned) {
    using detail::Kind;
    const auto* leaf = &type;
    while (leaf->kind == Kind::Array) leaf = leaf->element.get();
    leaf = &leaf->referent();
    const auto kind = leaf->kind;
    if (kind == Kind::Phi) return !leaf->element || is_native_value(*leaf->element, allow_owned);
    return (allow_owned && (kind == Kind::Struct || kind == Kind::Secret)) ||
           kind == Kind::Int32 || kind == Kind::Bool || kind == Kind::Text || kind == Kind::Number ||
           detail::is_terminology_code(kind) ||
           kind == Kind::Point || kind == Kind::Affine || kind == Kind::PatientId;
}

void check_native_cell_support(const Statement& cell, const detail::Analysis& analysis) {
    const Expr* unsupported = nullptr;
    for (const Expr* expr : detail::cell_expressions(cell, analysis)) {
        const auto& info = analysis.exprs.at(expr);
        using detail::Builtin;
        using detail::Kind;
        const auto kind = info.type.kind;
        const bool supported_type = is_native_value(info.type, true) ||
            kind == Kind::Void || kind == Kind::Never || kind == Kind::Range;
        // 모듈은 이미 네이티브 검사를 통과했다. 셀이 새로 만드는 효과만 확인한다.
        const auto builtin = info.builtin;
        const bool supported_call = builtin == Builtin::None || builtin == Builtin::Println ||
            builtin == Builtin::Assert || builtin == Builtin::ReadLine ||
            builtin == Builtin::TextField || builtin == Builtin::TextFieldCount ||
            builtin == Builtin::TextByteLen || builtin == Builtin::TextContainsOnly ||
            builtin == Builtin::TextTrim || builtin == Builtin::TextContains ||
            builtin == Builtin::TextStartsWith || builtin == Builtin::TextEndsWith ||
            builtin == Builtin::TextReplace ||
            builtin == Builtin::TextSlice ||
            builtin == Builtin::TextParseI32Ok || builtin == Builtin::TextParseI32 ||
            builtin == Builtin::TextParseI64Ok || builtin == Builtin::TextParseI64 ||
            builtin == Builtin::BoundedRangeFromStr ||
            builtin == Builtin::StringFrom || builtin == Builtin::VecNew || builtin == Builtin::ArcNew ||
            builtin == Builtin::BoxNew || builtin == Builtin::SecretNew ||
            builtin == Builtin::PatientIdNew || builtin == Builtin::PatientIdFromPhi ||
            builtin == Builtin::PhiAggregateCount || builtin == Builtin::PhiAggregateSumI32 ||
            builtin == Builtin::FromAbsolute || builtin == Builtin::PointNew || builtin == Builtin::AffineFlip ||
            builtin == Builtin::PhiNew || builtin == Builtin::LogInfo || builtin == Builtin::TraceAudit;
        if ((!supported_type || !supported_call) &&
            (!unsupported || std::pair{expr->pos.line, expr->pos.column} <
                             std::pair{unsupported->pos.line, unsupported->pos.column})) {
            unsupported = expr;
        }
    }
    if (unsupported) throw Diagnostic{unsupported->pos, "E_TYPE", "unsupported native expression"};
}

using PureFunctions = std::set<std::pair<std::uint32_t, std::string>>;

void add_pure_functions(PureFunctions& names, const detail::FunctionSet& functions) {
    for (const auto* fn : functions)
        if (!fn->parameter_default && !fn->local) names.emplace(fn->pos.file, fn->name);
}

void discard_native_object(native::Object* ptr) noexcept {
    if (!ptr) return;
    std::vector<native::Object*> work{ptr};
    while (!work.empty()) {
        native::Object* cur = work.back();
        work.pop_back();
        if (!cur) continue;
        if (cur->shared_refs.load(std::memory_order_relaxed) != 0 &&
            cur->shared_refs.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            continue;
        }
        std::unique_ptr<native::Object> object(cur);
        object->release_children([&](native::Object* child) { work.push_back(child); });
    }
}

void release_native_value(mir::NativeReplValue& value) {
    salus_text_release(value.text);
    salus_array_release(value.array);
    discard_native_object(value.object);
    value = {};
}

struct NativeBindingFrame {
    // 0번 슬롯은 식 결과를 위해 비워 두며, 셀 사이에는 비어 있다.
    std::vector<mir::NativeReplValue> values{mir::NativeReplValue{}};

    NativeBindingFrame() = default;
    NativeBindingFrame(const NativeBindingFrame&) = delete;
    NativeBindingFrame& operator=(const NativeBindingFrame&) = delete;
    ~NativeBindingFrame() {
        for (auto& value : values) release_native_value(value);
    }
};

struct NativePrompt {
    detail::CellBindings bindings;
    std::vector<std::string> names;
    NativeBindingFrame frame;

    void reset() {
        bindings = {};
        names.clear();
        for (auto& value : frame.values) release_native_value(value);
        frame.values.resize(1);
    }
};

struct NativeSession;

struct ActiveNativeCell {
    const NativeSession& loaded;
    const Function& expression;
    const detail::CellBindings& prior_bindings;
    const detail::Analysis& checked;
    const mir::CallRequirements& calls;
    PureFunctions required_pure;
    const mir::NativeReplLibrary* cell_library = nullptr;
    std::map<std::pair<std::uint32_t, std::string_view>, mir::Index> cell_destructors{};
};

bool changes_required_effects(const detail::Effects& effects, const PureFunctions& required) {
    for (const auto* functions : {&effects.output, &effects.input, &effects.tasks, &effects.live_io,
                                  &effects.cell_writes, &effects.ffi, &effects.phi_reveals, &effects.phi_maps,
                                  &effects.assertions, &effects.debug_hooks, &effects.unsafe_blocks})
        for (const auto* fn : *functions)
            if ((!fn->local || fn->name.starts_with('~')) && required.contains({fn->pos.file, fn->name})) return true;
    return false;
}

// 호출 중 중단점에서 리로드해도 아직 실행하지 않은 이전 코드가 남는다.
// 활성 호출의 조건을 스택에 빌려 두고 복귀·언와인드가 끝나면 제거한다.
struct ActiveNativeCode {
    ActiveNativeCode*& top;
    ActiveNativeCode* outer;
    const mir::CallRequirements& calls;

    ActiveNativeCode(ActiveNativeCode*& stack, const mir::CallRequirements& requirements)
        : top(stack), outer(std::exchange(stack, this)), calls(requirements) {}
    ~ActiveNativeCode() { top = outer; }
};

struct ActiveNativePredicate {
    ActiveNativePredicate*& top;
    ActiveNativePredicate* outer;
    const NativeSession* generation = nullptr;
    PureFunctions required_pure;

    explicit ActiveNativePredicate(ActiveNativePredicate*& stack)
        : top(stack), outer(std::exchange(stack, this)) {}
    ~ActiveNativePredicate() { top = outer; }
};

struct NativeCallInterrupted { bool quit; };
struct NativePredicateEffect {};
struct NativeModuleReadError : std::runtime_error { using std::runtime_error::runtime_error; };
using NativeDispatch = std::function<void(std::uint32_t, std::string_view, std::int32_t, bool,
                                          const mir::NativeReplValue*, std::uint64_t, mir::NativeReplValue*)>;
void add_predicate_destructors(PureFunctions& result, const detail::Effects& effects) {
    detail::FunctionSet destructors;
    for (const auto* fn : detail::reaching_callers(effects.callees, effects.predicate_targets))
        if (fn->name.starts_with('~')) {
            result.emplace(fn->pos.file, fn->name);
            destructors.insert(fn);
        }
    for (const auto* fn : detail::reaching_callers(effects.callees, destructors))
        if (!fn->parameter_default && (!fn->local || fn->name.starts_with('~')))
            result.emplace(fn->pos.file, fn->name);
}

struct NativeCallbacks {
    std::istream& input;
    std::ostream& output;
    std::ostream& diagnostics;
    NativeDispatch dispatch;
    std::function<void(const native::DestructorIdentity&, native::Object*, std::int32_t)> destroy{};
    std::exception_ptr cleanup_failure{};
    PureFunctions required_destructors{};
    unsigned cleanup_depth = 0;
    bool submitting = false;
    bool panic_seen = false;
    bool double_panic = false;
    bool skip_destructors = false;
    ActiveNativeCell* active = nullptr;
    ActiveNativeCode* code = nullptr;
    ActiveNativePredicate* predicate = nullptr;
};

extern "C" [[noreturn]] void native_repl_panic(void* context, const char* source, std::int32_t line,
                                                std::int32_t column, const char* message) {
    auto& callbacks = *static_cast<NativeCallbacks*>(context);
    mir::NativeReplPanic panic{source, {{line, column}, "E_RUNTIME", message}};
    if (std::exchange(callbacks.panic_seen, true) && !callbacks.double_panic) {
        // 호출자가 두 번째 패닉을 잡기 전에 실패한 소멸자 내부의 예외 정리 코드가 먼저 실행된다.
        callbacks.double_panic = callbacks.skip_destructors = true;
        callbacks.cleanup_failure = std::make_exception_ptr(panic);
    }
    throw panic;
}

extern "C" void native_repl_check_call(void* context, std::int32_t depth, const char* name, const char* source,
                                       std::int32_t line, std::int32_t column) {
    const auto& callbacks = *static_cast<NativeCallbacks*>(context);
    const int limit = call_limit + (callbacks.cleanup_depth ? cleanup_call_reserve : 0);
    if (depth >= limit) {
        const auto message = "recursion limit of " + std::to_string(limit) + " nested calls exceeded in `" + name + "`";
        native_repl_panic(context, source, line, column, message.c_str());
    }
}

extern "C" native::Object* native_repl_new_object(std::int32_t count, std::uint32_t file, const char* name,
                                                   std::int32_t line, std::int32_t column) {
    std::unique_ptr<native::Object> object(salus_owned_new(count, nullptr, nullptr, line, column));
    if (name) object->repl_destructor = std::make_unique<native::DestructorIdentity>(file, name);
    return object.release();
}

extern "C" void native_repl_drop_object(void* context, native::Object* ptr, std::int32_t depth,
                                         std::int32_t unwinding) {
    if (!ptr) return;
    auto& callbacks = *static_cast<NativeCallbacks*>(context);
    std::vector<native::Object*> work{ptr};
    std::int32_t mode = unwinding;
    std::exception_ptr pending_panic;
    while (!work.empty()) {
        native::Object* cur = work.back();
        work.pop_back();
        if (!cur) continue;
        if (cur->shared_refs.load(std::memory_order_relaxed) != 0 &&
            cur->shared_refs.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            continue;
        }
        std::unique_ptr<native::Object> object(cur);
        if (object->repl_destructor && !callbacks.skip_destructors) {
            try {
                struct CleanupDepth {
                    unsigned& value;
                    explicit CleanupDepth(unsigned& count) : value(count) { ++value; }
                    ~CleanupDepth() { --value; }
                } cleanup(callbacks.cleanup_depth);
                callbacks.destroy(*object->repl_destructor, object.get(), depth);
            } catch (const mir::NativeReplPanic&) {
                if (mode && !callbacks.double_panic) callbacks.cleanup_failure = std::current_exception();
                if (!mode && !pending_panic) pending_panic = std::current_exception();
                mode = 1;
            } catch (...) {
                callbacks.skip_destructors = true;
                if (mode && !callbacks.cleanup_failure) callbacks.cleanup_failure = std::current_exception();
                if (!mode && !pending_panic) pending_panic = std::current_exception();
                mode = 1;
            }
        }
        object->release_children([&](native::Object* child) { work.push_back(child); });
    }
    if (!unwinding && pending_panic) std::rethrow_exception(pending_panic);
}

struct NativeSession {
    std::vector<modules::File> files;
    Program program;
    detail::Analysis checked;
    detail::Effects effects;
    detail::MarkerIdentities markers;
    std::vector<Program> interfaces;
    mir::Module module;
    mir::NativeReplLibrary library;
    PureFunctions predicate_destructors;
    std::map<std::pair<std::uint32_t, std::string_view>, mir::Index> functions;
    std::map<std::pair<std::uint32_t, std::string_view>, mir::Index> specializations;

    NativeSession(std::vector<modules::File> sources, Program declarations, std::vector<Program> parts,
                  detail::Analysis analysis, detail::Effects checked_effects, detail::MarkerIdentities identities, mir::Module code,
                  void* context, mir::NativeReplLibrary::Dispatch dispatch,
                  mir::NativeReplLibrary::Write write, mir::NativeReplLibrary::Read read, bool sanitize_native)
        : files(std::move(sources)), program(std::move(declarations)), checked(std::move(analysis)), effects(std::move(checked_effects)),
          markers(std::move(identities)),
          interfaces(std::move(parts)),
          module(std::move(code)), library(module, context, dispatch, write, read, native_repl_panic, native_repl_check_call,
                                           native_repl_new_object, native_repl_drop_object, sanitize_native) {
        add_predicate_destructors(predicate_destructors, effects);
        for (mir::Index i = 0; i < module.functions.size(); ++i) {
            const auto& function = module.functions[i];
            if (function.method_specialization)
                specializations.emplace(std::pair{function.pos.file, std::string_view(function.name)}, i);
            else if (!function.block_local)
                functions.emplace(std::pair{function.pos.file, std::string_view(function.name)}, i);
        }
    }

    const Function* declaration(std::uint32_t file, std::string_view name) const {
        const auto fn = std::ranges::find_if(program.functions, [&](const auto& function) {
            return function.pos.file == file && function.name == name;
        });
        if (fn == program.functions.end()) throw std::logic_error("missing native declaration");
        return &*fn;
    }

    const Function* specialization_declaration(std::uint32_t file, std::string_view name) const {
        const auto instance = std::ranges::find_if(checked.method_instances, [&](const auto& item) {
            return item->body.pos.file == file && item->body.name == name;
        });
        if (instance == checked.method_instances.end()) throw std::logic_error("missing native method specialization");
        return &(*instance)->body;
    }

    std::optional<mir::Index> resolve_associated(std::string_view path, Position pos) const {
        const auto first = path.find("::"), last = path.rfind("::");
        if (first == path.npos) return {};
        std::pair<std::uint32_t, std::string> type{0, std::string(path.substr(0, first))};
        if (first == last) {
            if (const auto* selected = modules::selected_member(program.modules, 0, type.second);
                selected && selected->kind == LinkedExport::Kind::Type)
                type = {selected->owner, selected->member};
        } else {
            const auto& imports = program.modules.front().imports;
            const auto imported = imports.find(type.second);
            if (imported == imports.end()) return {};
            const std::string member(path.substr(first + 2, last - first - 2));
            if (member.find(':') != member.npos) return {};
            type = modules::member_origin(program.modules, imported->second, member, LinkedExport::Kind::Type);
        }
        const auto structure = std::ranges::find_if(program.structures, [&](const Structure& item) {
            return item.pos.file == type.first && item.name == type.second;
        });
        if (structure == program.structures.end() || structure->variants) return {};
        const std::string member = type.second + "::" + std::string(path.substr(last + 2));
        const auto found = functions.find({type.first, member});
        if (found == functions.end()) return {};
        if (type.first && (!structure->exported || !declaration(type.first, member)->exported))
            throw Diagnostic{pos, "E_MODULE_PRIVATE", "native function is private to its defining module"};
        return found->second;
    }

    mir::Index resolve(std::string_view path, Position pos) const {
        if (const auto associated = resolve_associated(path, pos)) return *associated;
        const auto separator = path.find("::");
        const bool qualified = separator != std::string::npos;
        const std::string name(qualified ? path.substr(separator + 2) : path);
        std::pair<std::uint32_t, std::string> origin{0, name};
        if (qualified) {
            const auto& imports = program.modules.front().imports;
            const auto target = imports.find(std::string(path.substr(0, separator)));
            if (target == imports.end() || name.find(':') != std::string::npos)
                throw Diagnostic{pos, "E_NAME", "unknown native function"};
            origin = modules::member_origin(program.modules, target->second, name, LinkedExport::Kind::Function);
            if (origin.first >= interfaces.size())
                throw Diagnostic{pos, "E_NAME", "unknown native function"};
            const auto& declarations_here = interfaces.at(origin.first).functions;
            const auto declared = std::ranges::find(declarations_here, origin.second, &Function::name);
            if (declared != declarations_here.end() && !declared->exported)
                throw Diagnostic{pos, "E_MODULE_PRIVATE", "native function is private to its defining module"};
        } else if (const auto* selected = modules::selected_member(program.modules, 0, name);
                   selected && selected->kind == LinkedExport::Kind::Function) {
            origin = {selected->owner, selected->member};
        }
        if (origin.second.starts_with('~')) throw Diagnostic{pos, "E_NAME", "unknown native function"};
        const auto found = functions.find({origin.first, origin.second});
        if (found == functions.end()) throw Diagnostic{pos, "E_NAME", "unknown native function"};
        return found->second;
    }

    using OwnedText = std::unique_ptr<native::Text, decltype(&salus_text_release)>;

    // 리터럴 인자가 있는 호출은 콘솔의 직접 호출 경로와 기존 중단점 동작을 유지한다.
    std::optional<mir::Type> direct_call(const Expr& call, const detail::Analysis& analysis, bool type_only,
                                         mir::NativeReplValue& result, NativeCallbacks& callbacks) const {
        const auto& checked = analysis.exprs.at(&call);
        const auto* callee = checked.callee;
        if (!callee || call.kind != Expr::Kind::Call) return std::nullopt;
        const auto literal = [&](const Expr& arg) {
            return arg.kind == Expr::Kind::Boolean || arg.kind == Expr::Kind::String ||
                analysis.exprs.at(&arg).i32_literal.has_value();
        };
        for (const auto& arg : call.args)
            if (!literal(arg)) return std::nullopt;
        for (const auto& argument : checked.default_arguments)
            if (!literal(argument.second->default_expression())) return std::nullopt;
        const auto index = functions.at({callee->pos.file, callee->name});
        const auto type = module.functions[index].result;
        if (type_only) return type;
        std::vector<OwnedText> text_args;
        std::vector<mir::NativeReplValue> args(call.args.size() + checked.default_arguments.size());
        const auto supply = [&](const Expr& value, std::size_t slot) {
            auto& parameter = args[slot];
            if (value.kind == Expr::Kind::Boolean) {
                parameter.scalar = value.text == "true";
            } else if (value.kind == Expr::Kind::String) {
                OwnedText text(native::make_text(value.text), salus_text_release);
                parameter.text = text.get();
                text_args.push_back(std::move(text));
            } else {
                parameter.scalar = *analysis.exprs.at(&value).i32_literal;
            }
        };
        for (std::size_t i = 0; i < call.args.size(); ++i)
            supply(call.args[i], checked.argument_slot(i));
        for (const auto& [slot, value] : checked.default_arguments)
            supply(value->default_expression(), slot);
        const ActiveNativeCode invocation(callbacks.code, module.functions[index].call_requirements);
        library.call(index, 1, args.data(), &result);
        return type;
    }

    void submit(std::string_view text, bool type_only, std::ostream& output, NativeCallbacks& callbacks,
                NativePrompt& prompt, mir::NativeReplLibrary::Dispatch dispatch, mir::NativeReplLibrary::Write write,
                mir::NativeReplLibrary::Read read, bool sanitize_native) const {
        auto statement = parse_repl_cell(text);
        const bool declaration = statement.kind == Statement::Kind::Let;
        const bool show_result = statement.kind == Statement::Kind::Tail;
        if ((!declaration && !show_result && statement.kind != Statement::Kind::Expression) ||
            (declaration && type_only))
            throw Diagnostic{statement.pos, "E_TYPE", "expected a native expression or named binding"};
        if (!declaration) statement.kind = Statement::Kind::Tail;
        Function cell{};
        cell.pos = cell.result.pos = statement.pos;
        cell.name = "<repl>";
        for (const auto& name : prompt.names) cell.params.push_back({cell.pos, name, {}});
        cell.body.push_back(std::move(statement));

        auto staged = prompt.bindings;
        detail::FunctionSet required_pure;
        const auto analysis = detail::analyze_repl_cell(program, effects, cell, staged,
                                                       type_only ? nullptr : &required_pure, &markers);
        const auto& root = cell.body.front();
        check_native_cell_support(root, analysis);
        if (declaration && !is_native_value(staged.types.locals.at(root.name), false))
            throw Diagnostic{cell.pos, "E_TYPE", "native prompt bindings require a supported copy type"};
        NativeBindingFrame returned;
        const auto direct = declaration ? std::nullopt :
            direct_call(root.values.front(), analysis, type_only, returned.values.front(), callbacks);
        std::vector<std::string> staged_names;
        mir::Type result_type;
        if (direct) {
            result_type = *direct;
        } else {
            mir::Module code = [&] {
                try {
                    return mir::lower_repl_cell(cell, analysis);
                } catch (mir::VerificationFailure& failure) {
                    if (failure.sources.empty()) failure.sources.push_back("cell");
                    throw;
                }
            }();
            auto& entry = code.functions.front();
            for (const auto& instruction : entry.code) {
                if (instruction.op != mir::Op::Call || instruction.local_closure_call) continue;
                const auto& target = code.functions[instruction.target];
                if (!target.method_specialization) continue;
                const auto index = specializations.at({target.pos.file, target.name});
                entry.call_requirements.include(module.functions[index].call_requirements);
            }
            result_type = entry.result;
            if (result_type == mir::Type::Range)
                throw Diagnostic{cell.pos, "E_TYPE", "native cells cannot return ranges"};
            if (type_only) {
                // 네이티브 제약을 모두 메모리 안에서 검증한다. 컴파일러 프로세스를 시작하거나 파일을 쓰거나 효과를 일으키지 않는다.
                std::ostringstream ir;
                try {
                    mir::emit_repl_llvm(code, ir, sanitize_native, true);
                } catch (mir::VerificationFailure& failure) {
                    if (failure.sources.empty()) failure.sources.push_back("cell");
                    throw;
                }
            } else {
                staged_names = prompt.names;
                if (declaration) staged_names.push_back(root.name);
                returned.values.resize(staged_names.size() + 1);
                const mir::NativeReplLibrary compiled = [&] {
                    try {
                        return mir::NativeReplLibrary(code, &callbacks, dispatch, write, read,
                            native_repl_panic, native_repl_check_call, native_repl_new_object, native_repl_drop_object,
                            sanitize_native, true);
                    } catch (mir::VerificationFailure& failure) {
                        if (failure.sources.empty()) failure.sources.push_back("cell");
                        throw;
                    }
                }();
                ActiveNativeCell active{*this, cell, prompt.bindings, analysis, entry.call_requirements, {},
                                        &compiled, {}};
                for (mir::Index i = 1; i < code.functions.size(); ++i) {
                    const auto& fn = code.functions[i];
                    if (fn.name.starts_with('~') && !fn.code.empty())
                        active.cell_destructors.emplace(std::pair{fn.pos.file, std::string_view(fn.name)}, i);
                }
                add_pure_functions(active.required_pure, required_pure);
                callbacks.active = &active;
                const auto clear_cell = [](NativeCallbacks* context) { context->active = nullptr; };
                const std::unique_ptr<NativeCallbacks, decltype(clear_cell)> active_scope(&callbacks, clear_cell);
                // 셀의 깊이는 0으로 시작한다. 첫 프로그램 호출의 깊이는 1이다.
                compiled.call(0, 0, prompt.frame.values.data() + 1, returned.values.data());
                // 셀이 직접 반환한 소유 값은 셀 라이브러리와 활성 셀 문맥이 살아 있을 때 해제한다.
                native_repl_drop_object(&callbacks, std::exchange(returned.values.front().object, nullptr), 0, 0);
            }
        }
        auto& result = returned.values.front();
        native_repl_drop_object(&callbacks, std::exchange(result.object, nullptr), 0, 0);
        const auto& result_detail = analysis.signatures.at(&cell).result;
        if (type_only) output << (result_type == mir::Type::Unit ? "unit" : detail::type_spelling(result_detail)) << '\n';
        else if (declaration) output << root.name << " : " << detail::type_spelling(staged.types.locals.at(root.name)) << '\n';
        else if (show_result) {
            if (result_detail.kind == detail::Kind::Secret) {
                output << "<secret>\n";
            } else if (result_type.kind != mir::Type::Array && result_type.kind != mir::Type::Struct &&
                detail::is_protected_type(result_detail)) {
                output << "<masked>\n";
            } else if (result_type == mir::Type::I32) {
                output << result.scalar;
                if (!result_detail.unit.symbols.empty()) output << ' ' << unit_text(result_detail.unit);
                output << '\n';
            }
            else if (result_type == mir::Type::Bool) output << (result.scalar ? "true\n" : "false\n");
            else if (result_type == mir::Type::F64)
                print_native_number(output, result.number,
                                    result_detail.unit.symbols.empty() ? std::string{} : unit_text(result_detail.unit));
            else if (result_type == mir::Type::Text || result_type == mir::Type::Phi ||
                     result_type == mir::Type::PatientId) output << "<masked>\n";
            else if (result_type.kind == mir::Type::Array || result_type.kind == mir::Type::Struct) output << '<' << detail::type_spelling(result_detail) << ">\n";
            else if (mir::is_point(result_type))
                output << format_point(detail::type_spelling(result_detail), result.point) << '\n';
            else if (mir::is_affine(result_type)) output << mir::spatial_label(result_type) << '\n';
        }
        // 검사와 실행 중에는 기존 프롬프트 슬롯을 유지한다. 출력까지 성공한 뒤에만
        // 타입·이름·값을 함께 바꾸며, 교체 전 프롬프트 슬롯은 returned가 정리한다.
        if (!type_only && !direct) {
            if (!output.flush()) throw NativeCallInterrupted{true};
            release_native_value(returned.values.front());
            std::swap(prompt.bindings, staged);
            prompt.names.swap(staged_names);
            prompt.frame.values.swap(returned.values);
        }
    }
};

extern "C" void dispatch_native_call(void* context, std::uint32_t file, const char* name, std::int32_t depth,
                                     std::int32_t predicate, const mir::NativeReplValue* args,
                                     std::uint64_t arity, mir::NativeReplValue* result) {
    static_cast<NativeCallbacks*>(context)->dispatch(file, name, depth, predicate != 0, args, arity, result);
}

extern "C" native::Text* read_native_input(void* context) {
    auto& callbacks = *static_cast<NativeCallbacks*>(context);
    if (!callbacks.output.flush()) throw NativeCallInterrupted{true};
    std::string line;
    if (!read_text_line(callbacks.input, line)) return nullptr;
    return native::make_text(std::move(line));
}

extern "C" void write_native_output(void* context, std::int32_t kind, std::int32_t value,
                                    const char* data, std::uint64_t size, double x, double y, double z) {
    auto& callbacks = *static_cast<NativeCallbacks*>(context);
    auto& out = callbacks.output;
    switch (static_cast<mir::NativeReplOutput>(kind)) {
    case mir::NativeReplOutput::I32:
        out << std::to_string(value);
        if (size) out.put(' ').write(data, static_cast<std::streamsize>(size));
        out.put('\n');
        break;
    case mir::NativeReplOutput::F64:
        print_native_number(out, x, size ? std::string_view(data, size) : std::string_view{});
        break;
    case mir::NativeReplOutput::Point:
        out << format_point(std::string_view(data, size), {x, y, z}) << '\n';
        break;
    case mir::NativeReplOutput::Audit: {
        std::string sink_err;
        if (!out.flush() || !(callbacks.diagnostics << audit_line("<masked>")).flush())
            throw NativeCallInterrupted{true};
        if (!write_structured_audit_sink("audit", "<masked>", &sink_err)) {
            (void)(callbacks.diagnostics << sink_err << '\n').flush();
            throw NativeCallInterrupted{true};
        }
        return;
    }
    case mir::NativeReplOutput::Bool: out << (value ? "true\n" : "false\n"); break;
    case mir::NativeReplOutput::Text:
        if (size) out.write(data, static_cast<std::streamsize>(size));
        out.put('\n');
        break;
    }
    if (!out) throw NativeCallInterrupted{true};
}

int run_native_repl(const std::string& path, std::istream& commands, std::istream& input, std::ostream& output,
                    std::ostream& diagnostics, bool interactive, bool sanitize_native) {
#if !defined(__APPLE__) && !defined(__linux__)
    (void)path; (void)commands; (void)input; (void)output; (void)interactive; (void)sanitize_native;
    diagnostics << "salus repl: native REPL is supported on macOS and Linux\n";
    return 2;
#else
    std::string source_path = path;
    try {
    NativeCallbacks callbacks{input, output, diagnostics, {}};
    NativePrompt prompt;
    std::shared_ptr<const NativeSession> session;
    std::vector<std::shared_ptr<const NativeSession>> retired_sessions;
    // 같은 import나 재수출 이름으로 중단점을 지울 수 있도록 설정할 때 입력한 이름을 보관한다.
    std::map<std::uint32_t, std::map<std::string, std::string, std::less<>>> breakpoints;
    std::vector<modules::File> files;
    static constexpr const char changed_graph[] = "module graph changed; use :load at the prompt";
    auto build = [&](const std::string& request, const NativeSession* previous) -> std::shared_ptr<const NativeSession> {
        files.clear();
        const bool project_file = project::is_manifest(request);
        std::string entry = std::filesystem::absolute(request).string();
        if (project_file) {
            const auto manifest = replay::regular_file(entry);
            if (!manifest) throw project::LoadError{entry, {{}, "E_PROJECT_IO", "cannot read the project manifest"}, 2};
            entry = project::load(entry, *manifest).entry;
        }
        if (previous && entry != previous->files.front().path)
            throw std::runtime_error("project entry changed; use :load at the prompt");
        auto bytes = replay::regular_file(entry);
        if (!bytes) throw NativeModuleReadError(project_file ? "cannot read module file: " + entry : "cannot read module file");
        files.push_back({entry, std::move(*bytes), {}});
        auto declarations = parse(files.front().text);
        const modules::Reader read = [&](const std::string& imported) {
            if (previous && std::ranges::find(previous->files, imported, &modules::File::path) == previous->files.end())
                throw std::runtime_error(changed_graph);
            return replay::regular_file(imported);
        };
        modules::Prober probe;
        if (previous) probe = [&](const std::string&, const std::string& path, bool declarations) -> modules::Probe {
            const auto found = std::ranges::find(previous->files, path, &modules::File::path);
            if (found == previous->files.end()) return {};
            return {true, declarations ? read(path) : std::nullopt};
        };
        modules::link(declarations, std::filesystem::path(entry).parent_path(), files, read, probe);
        if (previous) {
            if (!std::ranges::equal(files, previous->files, [](const auto& a, const auto& b) {
                    return a.path == b.path && a.module == b.module;
                }) || !mir::same_reload_graph(declarations.modules, previous->program.modules))
                throw std::runtime_error(changed_graph);
            if (std::ranges::equal(files, previous->files, {}, &modules::File::text, &modules::File::text)) return {};
        }
        auto interfaces = mir::split_reload_interfaces(files);
        if (previous) {
            for (std::size_t i = 0; i < interfaces.size(); ++i) {
                if (!mir::compare_reload(previous->interfaces[i], interfaces[i]).compatible)
                    throw std::runtime_error("module interface changed; use :load at the prompt" +
                        (files.size() > 1 ? " (" + files[i].path + ')' : std::string{}));
            }
            const auto confirm_labels = [&](const mir::NamedParameters& names) {
                if (!mir::accepts_named_parameters(declarations, names))
                    throw std::runtime_error("named argument parameters changed; use :load at the prompt");
            };
            for (auto* active = callbacks.code; active; active = active->outer)
                confirm_labels(active->calls.named);
            if (callbacks.active) confirm_labels(callbacks.active->calls.named);
        }
        detail::Effects effects;
        auto analysis = detail::analyze(declarations, false, nullptr, &effects, previous ? &previous->markers : nullptr);
        detail::MarkerIdentities markers;
        if (!analysis.inferred_results.empty()) {
            for (const auto& marker : analysis.local_structures) {
                const auto identity = marker->info.coordinate_marker();
                if (identity) markers.emplace(identity->qualified_name, identity);
            }
        }
        if (callbacks.submitting && changes_required_effects(effects, callbacks.required_destructors))
            throw std::runtime_error("reload would change destructor effects required by native predicates");
        PureFunctions required_pure;
        if (const auto* active = callbacks.active) {
            required_pure = active->required_pure;
            if (changes_required_effects(effects, required_pure))
                throw std::runtime_error("reload would change effects required by the active native cell");
            // 새 호출 그래프도 확인한다. 이전 프레임은 기존 코드에서 간접적으로 호출한 함수에 여전히 도달할 수 있다.
            detail::FunctionSet new_requirements;
            try {
                auto checked_bindings = active->prior_bindings;
                (void)detail::analyze_repl_cell(declarations, effects, active->expression,
                                                checked_bindings, &new_requirements, &markers, &active->checked);
            } catch (const Diagnostic&) {
                throw std::runtime_error("reload would change effects required by the active native cell");
            }
            add_pure_functions(required_pure, new_requirements);
        }
        for (auto* predicate = callbacks.predicate; predicate; predicate = predicate->outer)
            if (changes_required_effects(effects, predicate->required_pure))
                throw std::runtime_error("reload would change effects required by an active native predicate");
        // 새 판에서 소멸자가 있는 타입의 마지막 생성 식을 없앴어도 활성 프레임은 기존 값을 해제할 수 있다.
        auto code = [&] {
            try {
                return mir::lower(declarations, analysis, false, true);
            } catch (mir::VerificationFailure& failure) {
                if (failure.sources.empty()) {
                    for (const auto& file : files) failure.sources.push_back(file.path);
                    if (failure.sources.empty()) failure.sources.push_back(request);
                }
                throw;
            }
        }();
        if (previous && code.inferred_results != previous->module.inferred_results)
            throw std::runtime_error("inferred result type changed; use :load at the prompt");
        const auto confirm_requirements = [&](const mir::CallRequirements& calls) {
            if (!mir::preserves_text_exclusions(code.returned_text, calls.excluded_text))
                throw std::runtime_error("reload would change the borrowed result of a call in active native code");
            if (!mir::preserves_pure_targets(code.effectful_functions, calls.pure_targets))
                throw std::runtime_error("reload would change effects required by active local predicates");
        };
        for (auto* active = callbacks.code; active; active = active->outer) confirm_requirements(active->calls);
        if (callbacks.active) confirm_requirements(callbacks.active->calls);
        if (files.size() > 1 || project_file)
            for (const auto& file : files) code.sources.push_back(file.path);
        try {
            auto candidate = std::make_shared<NativeSession>(
                std::move(files), std::move(declarations), std::move(interfaces), std::move(analysis), std::move(effects), std::move(markers),
                std::move(code),
                &callbacks, dispatch_native_call, write_native_output, read_native_input, sanitize_native);
            if (callbacks.active) callbacks.active->required_pure = std::move(required_pure);
            if (callbacks.submitting)
                callbacks.required_destructors.insert(candidate->predicate_destructors.begin(),
                                                      candidate->predicate_destructors.end());
            return candidate;
        } catch (mir::VerificationFailure& failure) {
            if (failure.sources.empty()) failure.sources.push_back(request);
            throw;
        }
    };
    auto report_load = [&](const std::exception& error) { diagnostics << "salus repl: " << error.what() << '\n'; };
    auto report_source = [&](const Diagnostic& d, const std::string& request, const NativeSession* previous) {
        const bool named = project::is_manifest(request) || files.size() > 1 || (previous && previous->files.size() > 1);
        const std::string fallback = named ? request : "module";
        const auto& where = named ? modules::path_of(files, d, fallback) : fallback;
        if (d.code.starts_with("E_" "MODULE_")) report_native_detail(diagnostics, d, where);
        else report(diagnostics, d, where);
    };
    auto report_project = [&](const project::LoadError& error) {
        report_native_detail(diagnostics, error.diagnostic, error.file);
    };
    auto reload = [&] {
        try {
            if (auto candidate = build(source_path, session.get())) {
                if (callbacks.submitting && session) retired_sessions.push_back(session);
                session = std::move(candidate);
                diagnostics << "Native module reloaded.\n";
            } else diagnostics << "Native module unchanged.\n";
            return;
        } catch (const Diagnostic& d) { report_source(d, source_path, session.get()); }
        catch (const project::LoadError& error) { report_project(error); }
        catch (const std::exception& error) { report_load(error); }
        diagnostics << "previous native module kept\n";
    };
    auto switch_source = [&](std::string request) {
        try {
            auto candidate = build(request, nullptr);
            prompt.reset();
            retired_sessions.clear();
            source_path.swap(request);
            session = std::move(candidate);
            breakpoints.clear();
            if (interactive) diagnostics << "Module loaded.\n";
            return;
        } catch (const Diagnostic& d) { report_source(d, request, nullptr); }
        catch (const project::LoadError& error) { report_project(error); }
        catch (const NativeModuleReadError& error) {
            if (project::is_manifest(request)) report_load(error);
            else {
                diagnostics << "cannot read module file; previous session kept\n";
                return;
            }
        }
        catch (const std::exception& error) { report_load(error); }
        diagnostics << "previous session kept\n";
    };
    auto report_cell = [&](const Diagnostic& d) {
        if (d.code == "E_MODULE_PRIVATE")
            report_native_detail(diagnostics, {d.pos, d.code, "name is private to its defining module"}, "cell");
        else report(diagnostics, d, "cell");
    };
    auto breakpoint_name = [&](std::uint32_t file, const std::string& name) {
        return session->program.modules.at(file).name + "::" + name;
    };
    auto breakpoint_command = [&](std::string_view command, std::string_view arg) {
        if (command == ":breaks" && arg.empty()) {
            if (breakpoints.empty()) diagnostics << "No native breakpoints set.\n";
            else {
                diagnostics << "Native breakpoints:\n";
                for (const auto& [file, names] : breakpoints) {
                    for (const auto& [name, spelling] : names) {
                        const auto qualified = breakpoint_name(file, name);
                        diagnostics << "  " << qualified;
                        if (qualified != spelling) diagnostics << " (clear with " << spelling << ')';
                        diagnostics << '\n';
                    }
                }
            }
        } else if (command == ":clear" && arg.empty()) {
            breakpoints.clear();
            diagnostics << "Native breakpoint cleared.\n";
        } else if ((command == ":break" || command == ":clear") && !arg.empty()) {
            try {
                const auto index = session->resolve(arg, {});
                const auto& function = session->module.functions[index];
                const auto file = function.pos.file;
                if (command == ":break") {
                    breakpoints[file].try_emplace(function.name, arg);
                    diagnostics << "Native breakpoint set: ";
                } else {
                    const auto found = breakpoints.find(file);
                    const bool removed = found != breakpoints.end() && found->second.erase(function.name);
                    if (removed && found->second.empty()) breakpoints.erase(found);
                    diagnostics << (removed ? "Native breakpoint cleared: " : "No native breakpoint set: ");
                }
                diagnostics << breakpoint_name(file, function.name) << ".\n";
            } catch (const Diagnostic& d) { report_cell(d); }
        } else return false;
        return true;
    };
    callbacks.destroy = [&](const native::DestructorIdentity& destructor, native::Object* self, std::int32_t depth) {
        const auto key = std::pair{destructor.file, std::string_view(destructor.name)};
        const auto generation = session;
        if (const auto it = generation->functions.find(key); it != generation->functions.end()) {
            generation->library.destroy(it->second, depth, self);
            return;
        }
        if (const auto it = generation->specializations.find(key); it != generation->specializations.end()) {
            generation->library.destroy(it->second, depth, self);
            return;
        }
        for (auto rev = retired_sessions.rbegin(); rev != retired_sessions.rend(); ++rev) {
            const auto old = *rev;
            if (const auto it = old->specializations.find(key); it != old->specializations.end()) {
                old->library.destroy(it->second, depth, self);
                return;
            }
            if (const auto it = old->functions.find(key); it != old->functions.end()) {
                old->library.destroy(it->second, depth, self);
                return;
            }
        }
        if (callbacks.active) {
            if (const auto it = callbacks.active->loaded.specializations.find(key);
                it != callbacks.active->loaded.specializations.end()) {
                callbacks.active->loaded.library.destroy(it->second, depth, self);
                return;
            }
            if (callbacks.active->cell_library) {
                if (const auto it = callbacks.active->cell_destructors.find(key);
                    it != callbacks.active->cell_destructors.end()) {
                    callbacks.active->cell_library->destroy(it->second, depth, self);
                    return;
                }
            }
        }
        throw std::out_of_range("missing native destructor: " + destructor.name);
    };
    callbacks.dispatch = [&](std::uint32_t file, std::string_view name, std::int32_t depth, bool predicate,
                             const mir::NativeReplValue* args, std::uint64_t arity, mir::NativeReplValue* result) {
        const auto key = std::pair{file, name};
        const NativeSession* pinned = callbacks.active && callbacks.active->loaded.specializations.contains(key)
            ? &callbacks.active->loaded : nullptr;
        std::optional<ActiveNativePredicate> restricted;
        if (predicate || callbacks.predicate) {
            restricted.emplace(callbacks.predicate);
            restricted->required_pure.emplace(file, name);
        }
        // 술어 밖에서 리로드할 때 중단된 호출자의 단언문을 없앴을 수 있다.
        // 이전 호출자가 나중에 그 단언문에 도달하더라도, 이제 효과가 있는 피호출자에는 진입하지 않는다.
        if (restricted && changes_required_effects(session->effects, restricted->required_pure))
            throw NativePredicateEffect{};
        // 깊이 0은 프롬프트의 최외곽 호출을 디스패치한다는 표시다. 실제 함수 깊이는 1부터 시작한다.
        const auto stopped = breakpoints.find(file);
        if (!pinned && !callbacks.cleanup_depth && depth != 0 && stopped != breakpoints.end() && stopped->second.contains(name)) {
            if (!output.flush()) throw NativeCallInterrupted{true};
            diagnostics << "Paused before native call: " << session->program.modules.at(file).name << "::" << name
                        << " (depth " << depth << ").\n" << std::flush;
            std::string line;
            for (;;) {
                if (interactive) diagnostics << "native paused> " << std::flush;
                if (!diagnostics || !std::getline(commands, line)) throw NativeCallInterrupted{true};
                const auto command = trim(line);
                if (command.empty()) continue;
                if (command == ":continue") break;
                if (command == ":cancel") throw NativeCallInterrupted{false};
                if (command == ":quit") throw NativeCallInterrupted{true};
                const auto split = command.find_first_of(whitespace);
                const auto arg = split == command.npos ? std::string_view{} : trim(command.substr(split));
                if (breakpoint_command(command.substr(0, split), arg)) continue;
                if (command == ":reload") reload();
                else if (command == ":help") diagnostics << native_pause_help;
                else diagnostics << "invalid paused command; type :help for commands\n";
            }
        }
        // 멈춤이 끝난 뒤 호출할 판을 고정해 대기 중이던 호출에 최신 코드를 쓴다. 복귀하거나 언와인드할 때에도
        // 호출자가 자신이 실행 중인 판을 보관하므로 중단됐던 네이티브 명령과 데이터가 살아 있다.
        const auto current = session;
        const auto* generation = pinned ? pinned : current.get();
        const auto index = pinned ? generation->specializations.at(key) : generation->functions.at(key);
        if (generation->module.functions[index].parameters != arity)
            throw std::logic_error("native REPL call signature changed");
        if (restricted) {
            restricted->generation = generation;
            if (!restricted->outer || restricted->outer->generation != generation) {
                // 새 판에 중단된 프레임의 호출 그래프에는 없던 피호출자가 생길 수 있다.
                const auto* fn = pinned ? generation->specialization_declaration(file, name) : generation->declaration(file, name);
                add_pure_functions(restricted->required_pure,
                                   detail::reaching_callers(generation->effects.callees, {fn}));
            }
        }
        const ActiveNativeCode invocation(callbacks.code, generation->module.functions[index].call_requirements);
        generation->library.call(index, std::max(depth, 1), args, result);
    };
    try { session = build(source_path, nullptr); }
    catch (const Diagnostic& d) { report_source(d, source_path, nullptr); return 1; }
    catch (const project::LoadError& error) { report_project(error); return error.status; }
    catch (const std::exception& error) { report_load(error); return 2; }

    if (interactive) diagnostics << "Salus native REPL. Type :help for commands.\n";
    std::string line;
    while (output && diagnostics) {
        const auto read = read_prompt_line(commands, diagnostics, interactive, line);
        if (!read) break;
        const bool multiline = *read == PromptLine::Multiline;
        const auto text = trim(line);
        if (text.empty()) continue;
        if (!multiline && text == ":quit") break;
        const auto split = text.find_first_of(whitespace);
        const auto command = multiline ? std::string_view{} : text.substr(0, split);
        const auto arg = split == text.npos ? std::string_view{} : trim(text.substr(split));
        if (breakpoint_command(command, arg)) continue;
        if (command == ":help" && arg.empty()) {
            diagnostics << native_help;
        } else if (command == ":reload" && arg.empty()) {
            reload();
        } else if (command == ":load" && !arg.empty()) {
            switch_source(std::string(arg));
        } else if (command == ":reset" && arg.empty()) {
            prompt.reset();
            if (interactive) diagnostics << "Bindings cleared.\n";
        } else if (command == ":own" && !arg.empty()) {
            try { output << detail::binding_ownership(prompt.bindings, arg) << '\n' << std::flush; }
            catch (const Diagnostic& d) { report_cell(d); }
        } else {
            const bool type_only = command == ":type" && !arg.empty();
            if (!multiline && !type_only && text.starts_with(':')) {
                diagnostics << "invalid command or arguments; type :help for commands\n";
                continue;
            }
            callbacks.cleanup_failure = {};
            callbacks.panic_seen = callbacks.double_panic = callbacks.skip_destructors = false;
            callbacks.required_destructors = session->predicate_destructors;
            std::exception_ptr failure;
            bool quit = false;
            callbacks.submitting = true;
            try {
                const auto generation = session;
                const auto cell = multiline ? std::string_view(line) : type_only ? arg : text;
                generation->submit(cell, type_only, output, callbacks, prompt,
                                   dispatch_native_call, write_native_output, read_native_input, sanitize_native);
            } catch (const NativeCallInterrupted& interrupted) {
                quit = interrupted.quit;
                failure = std::current_exception();
            } catch (...) {
                failure = std::current_exception();
            }
            callbacks.submitting = false;
            retired_sessions.clear();
            if (callbacks.cleanup_failure) failure = std::exchange(callbacks.cleanup_failure, {});
            callbacks.required_destructors.clear();
            try {
                if (failure) std::rethrow_exception(failure);
            } catch (const mir::NativeReplPanic& panic) {
                output.flush();
                if (callbacks.double_panic) {
                    auto diagnostic = panic.diagnostic;
                    diagnostic.message = "double panic while unwinding: " + diagnostic.message;
                    report_native_detail(diagnostics, diagnostic, panic.source);
                    return 1;
                }
                report_native_detail(diagnostics, panic.diagnostic, panic.source);
                if (quit) return 1;
            } catch (const Diagnostic& d) { report_cell(d); }
            catch (const NativePredicateEffect&) {
                diagnostics << "salus repl: a suspended native predicate would call a function with effects\n";
            }
            catch (const std::runtime_error&) { diagnostics << "salus repl: cannot compile or load the native cell\n"; }
            catch (const NativeCallInterrupted& interrupted) {
                if (interrupted.quit) break;
                diagnostics << "Native call cancelled.\n";
            }
            if (quit) break;
            output.flush();
        }
    }
    if (commands.bad() || (!commands && !commands.eof()) || input.bad() || !output.flush() || !diagnostics) {
        diagnostics << "salus repl: console input/output failed\n";
        return 1;
    }
    return 0;
    } catch (const mir::VerificationFailure& failure) {
        output.flush();
        const std::string_view fallback = failure.sources.empty() ? std::string_view(source_path) : std::string_view{};
        diagnostics << mir::format_verification_failure(failure, fallback) << '\n';
        return 1;
    }
#endif
}

} // namespace

// 명령 스트림과 프로그램 입력을 분리한다. 여러 줄 셀을 모은 뒤 같은 세션에 제출하므로 이전 바인딩을 다음 셀에서도 사용할 수 있다.
int run_repl(int argc, char** argv, std::istream& commands, std::ostream& output,
             std::ostream& diagnostics, bool interactive) {
    const auto options = parse_options(argc, argv, diagnostics);
    if (!options) return 2;
    const ReplEngineOption selected_engine = options->engine.value_or(ReplEngineOption::Mir);
    if (selected_engine == ReplEngineOption::Native && !options->module) {
        diagnostics << native_usage;
        return 2;
    }
    std::ifstream input_file;
    std::istringstream empty_input;
    if (options->input && !cli::open_binary(input_file, *options->input)) {
        diagnostics << "salus repl: cannot open program input file\n";
        return 2;
    }
    std::istream& input = options->input ? static_cast<std::istream&>(input_file) : empty_input;
    if (selected_engine == ReplEngineOption::Native)
        return run_native_repl(*options->module, commands, input, output, diagnostics, interactive,
                               options->sanitize_native);
    const ReplBackend backend = selected_engine == ReplEngineOption::Ast ? ReplBackend::Ast : ReplBackend::Mir;
    std::optional<std::string> source;
    if (options->module && !(source = cli::read_file(*options->module))) {
        diagnostics << "salus repl: cannot read module file\n";
        return 2;
    }
    bool trace = false;
    auto make_session = [&](const std::optional<std::string>& bytes) {
        Program declarations = bytes ? parse(*bytes) : Program{};
        modules::link_standard(declarations);
        auto session = std::make_unique<ReplSession>(std::move(declarations), input, output, diagnostics, backend);
        session->set_trace(trace);
        return session;
    };
    std::unique_ptr<ReplSession> session;
    try {
        session = make_session(source);
    } catch (const Diagnostic& d) {
        report(diagnostics, d, "module");
        return 1;
    }
    bool clean = true;
    auto close = [&](ReplSession& previous) {
        try { previous.close(); }
        catch (const Diagnostic& d) {
            report(diagnostics, d, "cleanup");
            clean = false;
        }
    };
    if (interactive) diagnostics << "Salus REPL. Type :help for commands.\n";
    std::string line;
    while (output && diagnostics) {
        const auto read = read_prompt_line(commands, diagnostics, interactive, line);
        if (!read) break;
        const bool multiline = *read == PromptLine::Multiline;
        const auto text = trim(line);
        if (text.empty()) continue;
        std::string_view where = "cell";
        try {
            std::string result;
            if (multiline || !text.starts_with(':')) {
                result = session->submit(line, false);
            } else {
                const auto end = text.find_first_of(whitespace);
                const auto name = text.substr(0, end);
                const auto arg = end == text.npos ? std::string_view{} : trim(text.substr(end));
                if (name == ":quit" && arg.empty()) break;
                if (name == ":help" && arg.empty()) diagnostics << help;
                else if (name == ":type" && !arg.empty()) result = session->submit(arg, true);
                else if (name == ":own" && !arg.empty()) result = session->ownership(arg);
                else if (name == ":trace" && (arg == "on" || arg == "off")) {
                    trace = arg == "on";
                    session->set_trace(trace);
                    if (interactive) diagnostics << (trace ? "Task tracing enabled.\n" : "Task tracing disabled.\n");
                } else if ((name == ":reset" && arg.empty()) || (name == ":load" && !arg.empty())) {
                    where = "module";
                    auto bytes = name == ":reset" ? source : cli::read_file(std::string(arg));
                    if (name == ":load" && !bytes) {
                        diagnostics << "cannot read module file; previous session kept\n";
                        continue;
                    }
                    auto next = make_session(bytes);
                    auto previous = std::exchange(session, std::move(next));
                    source = std::move(bytes);
                    close(*previous);
                    if (interactive) diagnostics << (name == ":load" ? "Module loaded.\n" : "Bindings cleared.\n");
                } else diagnostics << "invalid command or arguments; type :help for commands\n";
            }
            if (!result.empty()) output << result << '\n';
            output.flush();
        } catch (const Diagnostic& d) {
            report(diagnostics, d, where);
        } catch (const mir::VerificationFailure& failure) {
            output.flush();
            diagnostics << mir::format_verification_failure(failure, where) << '\n';
            return 1;
        }
    }
    close(*session);
    if (commands.bad() || (!commands && !commands.eof()) || input.bad() || !output.flush() || !diagnostics) {
        diagnostics << "salus repl: console or program input/output failed\n";
        return 1;
    }
    return clean ? 0 : 1;
}

} // namespace salus
