#include "repl.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "i32.hpp"
#include "mir.hpp"
#include "recording.hpp"
#include "reload_interface.hpp"

#include <algorithm>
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
constexpr std::string_view native_usage = "usage: salus repl --engine native MODULE.sal\n";

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(whitespace);
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(whitespace) - first + 1);
}

struct Options { std::optional<std::string> module, input; bool native = false; };

std::optional<Options> parse_options(int argc, char** argv, std::ostream& diagnostics) {
    Options options;
    for (int i = 0; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--input" && !options.input && i + 1 < argc) {
            options.input = argv[++i];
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

constexpr std::string_view native_help =
    "NAME(ARGS)       call a function with i32 or bool literals\n"
    ":type CALL       show the result type without calling it\n"
    ":reload          compile and load updated function bodies\n"
    ":help            show commands\n"
    ":quit            leave the REPL (EOF also quits)\n";

const char* native_type(mir::Type type) {
    if (type == mir::Type::I32) return "i32";
    if (type == mir::Type::Bool) return "bool";
    return "unit";
}

struct NativeSession {
    Program declarations;
    mir::Module module;
    mir::NativeReplLibrary library;

    explicit NativeSession(Program program) : declarations(std::move(program)),
        module(mir::lower(declarations, detail::analyze(declarations, false))), library(module) {}

    void submit(std::string_view text, bool type_only, std::ostream& output) const {
        const auto cell = parse_repl_cell(text);
        if ((cell.kind != Statement::Kind::Tail && cell.kind != Statement::Kind::Expression) ||
            cell.values.front().kind != Expr::Kind::Call)
            throw Diagnostic{cell.pos, "E_TYPE", "expected a direct native function call"};
        const auto& call = cell.values.front();
        const auto& functions = module.functions;
        const auto found = std::ranges::find(functions, call.text, &mir::Function::name);
        if (found == functions.end()) throw Diagnostic{call.pos, "E_NAME", "unknown native function"};
        if (call.args.size() != found->parameters)
            throw Diagnostic{call.pos, "E_TYPE", "wrong number of arguments"};

        std::vector<std::int32_t> args;
        for (std::size_t i = 0; i < found->parameters; ++i) {
            const auto& value = call.args[i];
            if (found->slots[i] == mir::Type::Bool && value.kind == Expr::Kind::Boolean) {
                args.push_back(value.text == "true");
                continue;
            }
            const bool negative = value.kind == Expr::Kind::Unary && value.text == "-";
            const auto& digits = negative ? value.args.front() : value;
            if (found->slots[i] != mir::Type::I32 || digits.kind != Expr::Kind::Number ||
                !digits.unit.empty() || !is_decimal_integer(digits.text))
                throw Diagnostic{value.pos, "E_TYPE", "expected a literal matching the parameter type"};
            args.push_back(parse_i32_literal(digits.text, negative, value.pos));
        }

        if (type_only) output << native_type(found->result) << '\n';
        else {
            const auto result = library.call(static_cast<mir::Index>(found - functions.begin()), args);
            if (cell.kind == Statement::Kind::Tail) {
                if (found->result == mir::Type::I32) output << result << '\n';
                else if (found->result == mir::Type::Bool) output << (result ? "true\n" : "false\n");
            }
        }
    }
};

int run_native_repl(const std::string& path, std::istream& commands, std::ostream& output,
                    std::ostream& diagnostics, bool interactive) {
#if !defined(__APPLE__) && !defined(__linux__)
    (void)path; (void)commands; (void)output; (void)interactive;
    diagnostics << "salus repl: native REPL is supported on macOS and Linux\n";
    return 2;
#else
    std::unique_ptr<NativeSession> session;
    std::string source;
    auto load = [&] {
        auto bytes = replay::regular_file(path);
        if (!bytes) throw std::runtime_error("cannot read module file");
        if (session && *bytes == source) return false;
        auto declarations = parse(*bytes);
        if (!declarations.imports.empty() || !declarations.structures.empty())
            throw std::runtime_error("native REPL requires one module without imports or nominal types");
        if (session && !mir::compare_reload(session->declarations, declarations).compatible)
            throw std::runtime_error("module interface changed; restart the native REPL");
        auto candidate = std::make_unique<NativeSession>(std::move(declarations));
        source = std::move(*bytes);
        session.swap(candidate);
        return true;
    };
    auto report_load = [&](const std::exception& error) { diagnostics << "salus repl: " << error.what() << '\n'; };
    try { load(); }
    catch (const Diagnostic& d) { report(diagnostics, d, "module"); return 1; }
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
        if (text == ":help") {
            diagnostics << native_help;
        } else if (text == ":reload") {
            try {
                diagnostics << (load() ? "Native module reloaded.\n" : "Native module unchanged.\n");
                continue;
            } catch (const Diagnostic& d) { report(diagnostics, d, "module"); }
            catch (const std::exception& error) { report_load(error); }
            diagnostics << "previous native module kept\n";
        } else {
            const auto split = text.find_first_of(whitespace);
            const bool type_only = split != text.npos && text.substr(0, split) == ":type";
            if (!type_only && text.starts_with(':')) {
                diagnostics << "invalid command or arguments; type :help for commands\n";
                continue;
            }
            try { session->submit(type_only ? trim(text.substr(split)) : text, type_only, output); }
            catch (const Diagnostic& d) {
                if (d.code == "E_RUNTIME")
                    diagnostics << "module:" << d.pos.line << ':' << d.pos.column << ": [E_RUNTIME] " << d.message << '\n';
                else report(diagnostics, d, "cell");
            }
            output.flush();
        }
    }
    if (commands.bad() || (!commands && !commands.eof()) || !output.flush() || !diagnostics) {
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
    if (options->native) {
        if (!options->module || options->input) {
            diagnostics << native_usage;
            return 2;
        }
        return run_native_repl(*options->module, commands, output, diagnostics, interactive);
    }
    std::ifstream input_file;
    std::istringstream empty_input;
    if (options->input && !cli::open_binary(input_file, *options->input)) {
        diagnostics << "salus repl: cannot open program input file\n";
        return 2;
    }
    std::istream& input = options->input ? static_cast<std::istream&>(input_file) : empty_input;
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
