#include "repl.hpp"
#include "cli_file.hpp"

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

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(whitespace);
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(whitespace) - first + 1);
}

struct Options { std::optional<std::string> module, input; };

std::optional<Options> parse_options(int argc, char** argv) {
    Options options;
    for (int i = 0; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--input" && !options.input && i + 1 < argc) {
            options.input = argv[++i];
        } else if (arg.empty() || arg.starts_with('-') || options.module) {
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

} // namespace

// 명령 스트림과 프로그램 입력을 분리한다. 여러 줄 셀을 모은 뒤 같은 세션에 제출하므로 이전 바인딩을 다음 셀에서도 사용할 수 있다.
int run_repl(int argc, char** argv, std::istream& commands, std::ostream& output,
             std::ostream& diagnostics, bool interactive) {
    const auto options = parse_options(argc, argv);
    if (!options) {
        diagnostics << "usage: salus repl [--input FILE] [MODULE.sal]\n";
        return 2;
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
