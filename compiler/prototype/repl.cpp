#include "repl.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "i32.hpp"
#include "mir.hpp"
#include "modules.hpp"
#include "project.hpp"
#include "recording.hpp"
#include "reload_interface.hpp"
#include "scalar_io.hpp"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <ostream>
#include <sstream>
#include <utility>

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

struct Options { std::optional<std::string> module, input; bool native = false, sanitize_native = false; };

std::optional<Options> parse_options(int argc, char** argv, std::ostream& diagnostics) {
    Options options;
    for (int i = 0; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--input" && !options.input && i + 1 < argc) {
            options.input = argv[++i];
        } else if (arg == "--sanitize-native" && !options.sanitize_native) {
            options.sanitize_native = true;
        } else if (arg == "--engine") {
            if (options.native || i + 1 == argc || std::string_view(argv[i + 1]) != "native") {
                diagnostics << native_usage;
                return std::nullopt;
            }
            options.native = true;
            ++i;
        } else if (arg.empty() || arg.starts_with('-') || options.module) {
            diagnostics << (options.native ? native_usage : "usage: salus repl [--input FILE] [MODULE.sal]\n");
            return std::nullopt;
        } else {
            options.module = arg;
        }
    }
    if (options.sanitize_native && !options.native) {
        diagnostics << native_usage;
        return std::nullopt;
    }
    return options;
}

// 진단은 사용자가 작성한 토큰을 언급할 수 있다. 범주와 위치를 표시하되
// 셀, 파일 경로, 프로그램 입력을 콘솔 출력에 그대로 반영하지 않는다.
void report(std::ostream& out, const Diagnostic& d, std::string_view where) {
    out << where << ':' << d.pos.line << ':' << d.pos.column << ": [" << d.code << "] ";
    if (d.code == "E_RUNTIME") out << "execution failed; bindings cleared";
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
    "NAME(ARGS)       call an entry function or QUALIFIER::NAME with i32, bool or str literals\n"
    ":type CALL       show the result type without calling it\n"
    ":reload          compile and load updated function bodies\n"
    ":break NAME      pause before nested calls to an entry or qualified function\n"
    ":clear           clear the native call breakpoint\n"
    ":help            show commands\n"
    ":quit            leave the REPL (EOF also quits)\n";

constexpr std::string_view native_pause_help =
    ":reload    compile and load updated function bodies\n"
    ":continue  enter the pending call and continue execution\n"
    ":cancel    unwind the current invocation\n"
    ":help      show paused commands\n"
    ":quit      unwind the invocation and leave the REPL (EOF also quits)\n";

const char* native_type(mir::Type type) {
    if (type == mir::Type::I32) return "i32";
    if (type == mir::Type::Bool) return "bool";
    if (type == mir::Type::Text) return "str";
    return "unit";
}

struct NativeSession {
    std::vector<modules::File> files;
    std::vector<LinkedModule> graph;
    std::vector<Program> interfaces;
    mir::Module module;
    mir::NativeReplLibrary library;
    std::map<std::pair<std::uint32_t, std::string_view>, mir::Index> functions;

    NativeSession(std::vector<modules::File> sources, std::vector<LinkedModule> modules, std::vector<Program> parts,
                  mir::Module code, void* context, mir::NativeReplLibrary::Dispatch dispatch,
                  mir::NativeReplLibrary::Write write, mir::NativeReplLibrary::Read read, bool sanitize_native)
        : files(std::move(sources)), graph(std::move(modules)), interfaces(std::move(parts)),
          module(std::move(code)), library(module, context, dispatch, write, read, sanitize_native) {
        for (mir::Index i = 0; i < module.functions.size(); ++i) {
            const auto& function = module.functions[i];
            functions.emplace(std::pair{function.pos.file, std::string_view(function.name)}, i);
        }
    }

    mir::Index resolve(std::string_view path, Position pos) const {
        const auto separator = path.find("::");
        const bool qualified = separator != std::string::npos;
        const std::string name(qualified ? path.substr(separator + 2) : path);
        std::pair<std::uint32_t, std::string> origin{0, name};
        if (qualified) {
            const auto& imports = graph.front().imports;
            const auto target = imports.find(std::string(path.substr(0, separator)));
            if (target == imports.end() || name.find(':') != std::string::npos)
                throw Diagnostic{pos, "E_NAME", "unknown native function"};
            origin = modules::member_origin(graph, target->second, name, LinkedExport::Kind::Function);
            const auto& declarations_here = interfaces.at(origin.first).functions;
            const auto declared = std::ranges::find(declarations_here, origin.second, &Function::name);
            if (declared != declarations_here.end() && !declared->exported)
                throw Diagnostic{pos, "E_MODULE_PRIVATE", "native function is private to its defining module"};
        }
        const auto found = functions.find({origin.first, origin.second});
        if (found == functions.end()) throw Diagnostic{pos, "E_NAME", "unknown native function"};
        return found->second;
    }

    void submit(std::string_view text, bool type_only, std::ostream& output) const {
        const auto cell = parse_repl_cell(text);
        if ((cell.kind != Statement::Kind::Tail && cell.kind != Statement::Kind::Expression) ||
            cell.values.front().kind != Expr::Kind::Call)
            throw Diagnostic{cell.pos, "E_TYPE", "expected a direct native function call"};
        const auto& call = cell.values.front();
        const auto index = resolve(call.text, call.pos);
        const auto& function = module.functions[index];
        if (call.args.size() != function.parameters)
            throw Diagnostic{call.pos, "E_TYPE", "wrong number of arguments"};

        using OwnedText = std::unique_ptr<native::Text, decltype(&salus_text_release)>;
        std::vector<OwnedText> text_args;
        std::vector<mir::NativeReplValue> args(function.parameters);
        for (std::size_t i = 0; i < function.parameters; ++i) {
            const auto& value = call.args[i];
            if (function.slots[i] == mir::Type::Bool && value.kind == Expr::Kind::Boolean) {
                args[i].scalar = value.text == "true";
                continue;
            }
            if (function.slots[i] == mir::Type::Text && value.kind == Expr::Kind::String) {
                if (!type_only) {
                    OwnedText text(native::make_text(value.text), salus_text_release);
                    args[i].text = text.get();
                    text_args.push_back(std::move(text));
                }
                continue;
            }
            const bool negative = value.kind == Expr::Kind::Unary && value.text == "-";
            const auto& digits = negative ? value.args.front() : value;
            if (function.slots[i] != mir::Type::I32 || digits.kind != Expr::Kind::Number ||
                !digits.unit.empty() || !is_decimal_integer(digits.text))
                throw Diagnostic{value.pos, "E_TYPE", "expected a literal matching the parameter type"};
            args[i].scalar = parse_i32_literal(digits.text, negative, value.pos);
        }

        if (type_only) output << native_type(function.result) << '\n';
        else {
            mir::NativeReplValue result;
            library.call(index, 1, args.data(), &result);
            const OwnedText owned(result.text, salus_text_release);
            if (cell.kind == Statement::Kind::Tail) {
                if (function.result == mir::Type::I32) output << result.scalar << '\n';
                else if (function.result == mir::Type::Bool) output << (result.scalar ? "true\n" : "false\n");
                else if (function.result == mir::Type::Text) output << "<masked>\n";
            }
        }
    }
};

struct NativeCallInterrupted { bool quit; };
using NativeDispatch = std::function<void(std::uint32_t, std::string_view, std::int32_t,
                                          const mir::NativeReplValue*, std::uint64_t, mir::NativeReplValue*)>;
struct NativeCallbacks {
    std::istream& input;
    std::ostream& output;
    NativeDispatch dispatch;
};

extern "C" void dispatch_native_call(void* context, std::uint32_t file, const char* name, std::int32_t depth,
                                     const mir::NativeReplValue* args, std::uint64_t arity, mir::NativeReplValue* result) {
    static_cast<NativeCallbacks*>(context)->dispatch(file, name, depth, args, arity, result);
}

extern "C" native::Text* read_native_input(void* context) {
    auto& callbacks = *static_cast<NativeCallbacks*>(context);
    if (!callbacks.output.flush()) throw NativeCallInterrupted{true};
    std::string line;
    if (!read_text_line(callbacks.input, line)) return nullptr;
    return native::make_text(std::move(line));
}

extern "C" void write_native_output(void* context, std::int32_t kind, std::int32_t value,
                                    const char* data, std::uint64_t size) {
    auto& out = static_cast<NativeCallbacks*>(context)->output;
    switch (static_cast<mir::NativeReplOutput>(kind)) {
    case mir::NativeReplOutput::I32: out << std::to_string(value) << '\n'; break;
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
    NativeCallbacks callbacks{input, output, {}};
    std::shared_ptr<const NativeSession> session;
    std::optional<std::pair<std::uint32_t, std::string>> breakpoint;
    std::vector<modules::File> files;
    const bool project_file = project::is_manifest(path);
    auto load = [&] {
        files.clear();
        std::string entry = std::filesystem::absolute(path).string();
        if (project_file) {
            const auto manifest = replay::regular_file(entry);
            if (!manifest) throw project::LoadError{entry, {{}, "E_PROJECT_IO", "cannot read the project manifest"}, 2};
            entry = project::load(entry, *manifest).entry;
        }
        if (session && entry != session->files.front().path)
            throw std::runtime_error("project entry changed; restart the native REPL");
        auto bytes = replay::regular_file(entry);
        if (!bytes) throw std::runtime_error(project_file ? "cannot read module file: " + entry : "cannot read module file");
        files.push_back({entry, std::move(*bytes), {}});
        auto declarations = parse(files.front().text);
        constexpr const char* changed_graph = "module graph changed; restart the native REPL";
        modules::link(declarations, std::filesystem::path(entry).parent_path(), files, [&](const std::string& imported) {
            if (session && std::ranges::find(session->files, imported, &modules::File::path) == session->files.end())
                throw std::runtime_error(changed_graph);
            return replay::regular_file(imported);
        });
        if (session) {
            if (!std::ranges::equal(files, session->files, [](const auto& a, const auto& b) {
                    return a.path == b.path && a.module == b.module;
                }) || !mir::same_reload_graph(declarations.modules, session->graph))
                throw std::runtime_error(changed_graph);
            if (std::ranges::equal(files, session->files, {}, &modules::File::text, &modules::File::text)) return false;
        }
        if (!declarations.structures.empty()) throw std::runtime_error("native REPL does not support nominal types");
        auto interfaces = mir::split_reload_interfaces(files);
        if (session) {
            for (std::size_t i = 0; i < interfaces.size(); ++i) {
                if (!mir::compare_reload(session->interfaces[i], interfaces[i]).compatible)
                    throw std::runtime_error("module interface changed; restart the native REPL" +
                        (files.size() > 1 ? " (" + files[i].path + ')' : std::string{}));
            }
        }
        auto code = mir::lower(declarations, detail::analyze(declarations, false));
        if (files.size() > 1 || project_file)
            for (const auto& file : files) code.sources.push_back(file.path);
        session = std::make_shared<NativeSession>(std::move(files), std::move(declarations.modules),
                                                  std::move(interfaces), std::move(code), &callbacks,
                                                  dispatch_native_call, write_native_output, read_native_input,
                                                  sanitize_native);
        return true;
    };
    auto report_load = [&](const std::exception& error) { diagnostics << "salus repl: " << error.what() << '\n'; };
    auto report_source = [&](const Diagnostic& d) {
        const bool named = project_file || files.size() > 1 || (session && session->files.size() > 1);
        const std::string fallback = named ? path : "module";
        const auto& where = named ? modules::path_of(files, d, fallback) : fallback;
        if (d.code.starts_with("E_" "MODULE_")) report_native_detail(diagnostics, d, where);
        else report(diagnostics, d, where);
    };
    auto report_project = [&](const project::LoadError& error) {
        report_native_detail(diagnostics, error.diagnostic, error.file);
    };
    auto reload = [&] {
        try {
            diagnostics << (load() ? "Native module reloaded.\n" : "Native module unchanged.\n");
            return;
        } catch (const Diagnostic& d) { report_source(d); }
        catch (const project::LoadError& error) { report_project(error); }
        catch (const std::exception& error) { report_load(error); }
        diagnostics << "previous native module kept\n";
    };
    auto report_cell = [&](const Diagnostic& d) {
        if (d.code == "E_MODULE_PRIVATE") report_native_detail(diagnostics, d, "cell");
        else report(diagnostics, d, "cell");
    };
    callbacks.dispatch = [&](std::uint32_t file, std::string_view name, std::int32_t depth,
                             const mir::NativeReplValue* args, std::uint64_t arity, mir::NativeReplValue* result) {
        if (breakpoint && breakpoint->first == file && breakpoint->second == name) {
            if (!output.flush()) throw NativeCallInterrupted{true};
            diagnostics << "Paused before native call: " << session->graph.at(file).name << "::" << name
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
                if (command == ":reload") reload();
                else if (command == ":help") diagnostics << native_pause_help;
                else diagnostics << "invalid paused command; type :help for commands\n";
            }
        }
        // Pin the generation after the pause so a pending call sees the newest code. On return or unwind the
        // caller's own pin still protects its suspended native instructions and data.
        const auto generation = session;
        const auto index = generation->functions.at({file, name});
        if (generation->module.functions[index].parameters != arity)
            throw std::logic_error("native REPL call signature changed");
        generation->library.call(index, depth, args, result);
    };
    try { load(); }
    catch (const Diagnostic& d) { report_source(d); return 1; }
    catch (const project::LoadError& error) { report_project(error); return error.status; }
    catch (const std::exception& error) { report_load(error); return 2; }

    if (interactive) diagnostics << "Salus native REPL. Type :help for commands.\n";
    std::string line;
    while (output && diagnostics) {
        if (interactive) diagnostics << "salus> " << std::flush;
        if (!std::getline(commands, line)) {
            if (interactive) diagnostics << '\n';
            break;
        }
        const auto text = trim(line);
        if (text.empty()) continue;
        if (text == ":quit") break;
        const auto split = text.find_first_of(whitespace);
        const auto command = text.substr(0, split);
        if (text == ":help") {
            diagnostics << native_help;
        } else if (text == ":reload") {
            reload();
        } else if (text == ":clear") {
            breakpoint.reset();
            diagnostics << "Native breakpoint cleared.\n";
        } else if (command == ":break" && split != text.npos) {
            try {
                const auto index = session->resolve(trim(text.substr(split)), {});
                const auto& function = session->module.functions[index];
                breakpoint = std::pair{function.pos.file, function.name};
                diagnostics << "Native breakpoint set: " << session->graph.at(function.pos.file).name << "::"
                            << function.name << ".\n";
            } catch (const Diagnostic& d) { report_cell(d); }
        } else {
            const bool type_only = split != text.npos && command == ":type";
            if (!type_only && text.starts_with(':')) {
                diagnostics << "invalid command or arguments; type :help for commands\n";
                continue;
            }
            try {
                const auto generation = session;
                generation->submit(type_only ? trim(text.substr(split)) : text, type_only, output);
            }
            catch (const mir::NativeReplPanic& panic) {
                output.flush();
                report_native_detail(diagnostics, panic.diagnostic, panic.source);
            }
            catch (const Diagnostic& d) { report_cell(d); }
            catch (const NativeCallInterrupted& interrupted) {
                if (interrupted.quit) break;
                diagnostics << "Native call cancelled.\n";
            }
            output.flush();
        }
    }
    if (commands.bad() || (!commands && !commands.eof()) || input.bad() || !output.flush() || !diagnostics) {
        diagnostics << "salus repl: console input/output failed\n";
        return 1;
    }
    return 0;
#endif
}

} // namespace

// 명령 스트림과 프로그램 입력을 분리한다. 여러 줄 셀을 모은 뒤 같은 세션에 제출하므로 이전 바인딩을 다음 셀에서도 사용할 수 있다.
int run_repl(int argc, char** argv, std::istream& commands, std::ostream& output,
             std::ostream& diagnostics, bool interactive) {
    const auto options = parse_options(argc, argv, diagnostics);
    if (!options) return 2;
    if (options->native && !options->module) {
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
    if (options->native)
        return run_native_repl(*options->module, commands, input, output, diagnostics, interactive,
                               options->sanitize_native);
    std::optional<std::string> source;
    if (options->module && !(source = cli::read_file(*options->module))) {
        diagnostics << "salus repl: cannot read module file\n";
        return 2;
    }
    bool trace = false;
    auto make_session = [&](const std::optional<std::string>& bytes) {
        auto session = std::make_unique<ReplSession>(bytes ? parse(*bytes) : Program{}, input, output, diagnostics);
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
    std::optional<std::string> block;
    std::string line;
    while (output && diagnostics) {
        if (interactive) diagnostics << (block ? "  ...> " : "salus> ") << std::flush;
        if (!std::getline(commands, line)) {
            if (interactive) diagnostics << '\n';
            if (block) diagnostics << "unterminated multiline cell discarded\n";
            break;
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string_view text = trim(line);
        const bool multiline = block.has_value();
        if (multiline) {
            if (text != ":}") {
                block->append(line).push_back('\n');
                continue;
            }
            line = std::move(*block);
            block.reset();
            text = line;
        }
        if (trim(text).empty()) continue;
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
                else if (name == ":{" && arg.empty()) block.emplace();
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
        } catch (const Diagnostic& d) { report(diagnostics, d, where); }
    }
    close(*session);
    if (commands.bad() || (!commands && !commands.eof()) || input.bad() || !output.flush() || !diagnostics) {
        diagnostics << "salus repl: console or program input/output failed\n";
        return 1;
    }
    return clean ? 0 : 1;
}

} // namespace salus
