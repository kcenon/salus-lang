// Command-line driver for the Salus compiler.
//
//   salus check FILE   parse and verify FILE; silent on success
//   salus check --stdin NAME   verify standard input, using NAME in diagnostics
//   salus run [--engine ast|mir] [options] FILE
//   salus emit-llvm [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE
//   salus build -o OUTPUT [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE
//   salus debug [--editor] [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE
//
// Exit status:
//   0  success (including -h / --help), or a debug session ended by its client
//   1  a language diagnostic or runtime error was reported
//   2  invalid arguments, unreadable files or a schedule that cannot be replayed
//   3  schedule exploration stopped with untested branches at a configured bound

#include "mir.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "cli_recording.hpp"
#include "cli_test.hpp"
#include "cli_trace.hpp"
#include "editor_text.hpp"
#include "format.hpp"
#include "replay_fingerprint.hpp"
#include "repl.hpp"
#include "navigation.hpp"
#include "project.hpp"
#include "scalar_io.hpp"
#include "schedule_path.hpp"
#include "syntax.hpp"

#include <algorithm>
#include <exception>
#include <charconv>
#include <iostream>
#include <map>
#include <cstddef>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {

constexpr int exit_ok = 0;
constexpr int exit_diagnosed = 1;
constexpr int exit_usage = 2;
constexpr int exit_limited = 3;

constexpr std::string_view usage_text =
    "usage: salus check [--library] [--max-errors N] FILE\n"
    "       salus check [--library] [--max-errors N] --stdin NAME\n"
    "       salus inspect FILE | --stdin\n"
    "       salus project FILE.salproj\n"
    "       salus project --check FILE.salproj | --stdin NAME\n"
    "       salus verify FILE.salproj\n"
    "       salus fmt [--check] [--indent-width N | --use-tabs] FILE | --stdin\n"
    "       salus repl [--input FILE] [MODULE.sal]\n"
    "       salus test [--list] [--json] [--filter NAME] [--verifies ID] [--engines=ast|mir|native|both] [--input FILE] [FILE|DIR]\n"
    "       salus trace [--json] [--requirements IDS.txt] [FILE|DIR]\n"
    "       salus trace --impact REV|BASE..TIP|BASE...TIP [--json] [FILE|DIR]\n"
    "       salus run [--engine ast|mir] [--schedule ORDER | --schedule-path TOKEN] [--input FILE] [trace options] FILE\n"
    "       salus run [--engine ast|mir] --explore-schedules [--max-schedules N] [--schedule-depth N] [--input FILE] FILE\n"
    "       salus run --record SESSION.salrec [--embed-input] [--input FILE] [--engine ast|mir] [--schedule ORDER] FILE\n"
    "       salus replay SESSION.salrec [--source FILE] [--input FILE] [--debug [--editor] | --engine ast|mir]\n"
    "       salus replay SESSION.salrec --info\n"
    "       salus emit-llvm [--sanitize-native] [--schedule ORDER | --schedule-path TOKEN] [trace options] FILE\n"
    "       salus build -o OUTPUT [--sanitize-native] [--schedule ORDER | --schedule-path TOKEN] [trace options] FILE\n"
    "       salus debug [--record SESSION.salrec [--embed-input]] [--editor] [--schedule ORDER | --schedule-path TOKEN] [--input FILE] [trace options] FILE\n"
    "       salus -h | --help\n"
    "\n"
    "  check  parse and verify FILE without running it\n"
    "         --library allows a module without a main function\n"
    "         --max-errors N reports up to N independent diagnostics (default 1)\n"
    "         --stdin NAME reads the source from standard input and labels diagnostics with NAME\n"
    "  inspect  emit editor symbols, types and references as JSON; --stdin reads the current buffer\n"
    "  project  print resolved entry, checks and requirements paths as JSON\n"
    "  verify   check the project entry, trace requirements, then compare AST, MIR and native tests\n"
    "           check, run, build, debug and emit-llvm also accept a .salproj as FILE; test and trace use its checks\n"
    "  fmt    print formatted source. --check returns 1 when formatting would change it\n"
    "         default indent is 4 spaces; --indent-width accepts 1 to 16\n"
    "  repl   open a checked interactive session; type :help to list commands\n"
    "  test   run #[test] functions (default ast); both compares AST, MIR and native outcomes\n"
    "         list or filter tests by name and verification ID; default path is the current directory\n"
    "  trace  check static implementation and test links, optionally against a requirements list\n"
    "         --impact compares committed Salus functions and lists linked IDs and tests to rerun\n"
    "  run    verify FILE, then execute its main function\n"
    "         ast (default) supports the whole prototype. mir supports string interpolation, RAS/LPS geometry,\n"
    "         channels, virtual timeouts and SeqCst atomics\n"
    "         --schedule receiver-first (default), sender-first, deadline-first, store-first or load-first\n"
    "         --explore-schedules searches task choices and prints a JSON report (exit 3 on a bound)\n"
    "         --max-schedules N (default 256) and --schedule-depth N (default 8) bound this search\n"
    "         --schedule-path TOKEN reproduces a reported order in run, debug, build or emit-llvm\n"
    "         --fingerprint adds an identity for the source and input to an exploration report\n"
    "         --expect-replay ID checks those bytes when reproducing a --schedule-path\n"
    "         --input FILE supplies program input to run/debug; exploration and path replay default to empty input\n"
    "         --record saves an encrypted actual run; --embed-input includes the consumed fixture bytes\n"
    "         deadline-first keeps the parent running at spawn and expires deadlines on ties\n"
    "         store-first queues children in order, load-first queues the newest child first\n"
    "         --trace-tasks writes scheduler events to standard error\n"
    "         --trace-result writes the successful return value of main to standard error\n"
    "  replay  checks the source and input, then reproduces the recorded dispatches, clock and outcome\n"
    "         --info prints the engine, input mode and event count as JSON without running the program\n"
    "  emit-llvm  write LLVM IR lowered from checked MIR to standard output\n"
    "  build  compile the same MIR to a host executable using clang++ (SALUS_CLANGXX overrides it)\n"
    "         --sanitize-native marks LLVM functions for ASan and links the ASan/UBSan runtime from make sanitized-runtime\n"
    "         a task executable accepts --schedule ORDER or --schedule-path TOKEN at launch, and --input FILE\n"
    "         --trace-mir records executed MIR coverage points and their source locations\n"
    "  debug  verify FILE, then run it in the MIR interpreter under a source debugger\n"
    "         reads debugger commands from standard input and writes the debugger to standard error\n"
    "         (type help); reload checks saved bodies for subsequent calls. Program output stays on standard output\n"
    "         watch NAME stops in the writer when a visible AtomicI32 changes in any task\n"
    "         --record retains the points of a live edit; replay --info identifies edited and interrupted sessions\n"
    "         --editor serves an editor instead: commands on descriptor 3, JSON events on descriptor 4\n";

int usage_error(std::string_view problem) {
    std::cerr << "salus: " << problem << '\n' << usage_text;
    return exit_usage;
}

// Prints FILE:LINE:COLUMN: [CODE] message on one line.
void report(const std::string& path, const salus::Diagnostic& diagnostic) {
    std::cerr << salus::cli::diagnostic_line(path, diagnostic);
}

int format_source(int argc, char** argv) {
    bool check_only = false, editor = false, indent_set = false;
    std::string indent(4, ' ');
    int i = 2;
    for (; i < argc - 1; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--check" && !check_only && !editor) check_only = true;
        else if (flag == "--editor" && !editor && !check_only) editor = true;
        else if (flag == "--use-tabs" && !indent_set) { indent = "\t"; indent_set = true; }
        else if (flag == "--indent-width" && !indent_set && i + 2 < argc) {
            const std::string_view number = argv[++i];
            int width = 0;
            const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), width);
            if (error != std::errc{} || end != number.data() + number.size() || width < 1 || width > 16)
                return usage_error("--indent-width requires an integer from 1 to 16");
            indent.assign(width, ' ');
            indent_set = true;
        } else return usage_error("invalid or repeated fmt option");
    }
    if (i != argc - 1) return usage_error("fmt requires a file or --stdin");
    const std::string path = argv[i];
    const bool from_stdin = path == "--stdin";
    if (!from_stdin && path.starts_with("--")) return usage_error("fmt requires a file or --stdin");
    const auto source = from_stdin ? salus::read_bytes(std::cin) : salus::cli::read_file(path);
    if (!source) return usage_error("cannot read source to format");
    try {
        const auto result = salus::formatting::format(*source, indent);
        if (check_only) return *source == result ? exit_ok : exit_diagnosed;
        if (editor) {
            std::string reply = "{\"salusFormat\":1,\"text\":";
            salus::editor::json_string(reply, result);
            std::cout << reply << "}\n";
        } else std::cout << result;
        return std::cout ? exit_ok : exit_usage;
    } catch (const salus::Diagnostic& error) {
        report(from_stdin ? "<stdin>" : path, error);
        return exit_diagnosed;
    }
}

enum class Action { Check, CheckLibrary, RunAst, RunMir, EmitLlvm, Build, Debug };

struct Command {
    Action action = Action::Check;
    unsigned max_errors = 1;
    salus::RunOptions options;
    bool hits = false;
    bool sanitize_native = false;
    bool editor = false;
    std::string output;
    bool explore = false;
    std::optional<unsigned> max_schedules, schedule_depth;
    std::optional<salus::coop::SchedulePath> schedule_path;
    std::optional<std::string> input_file;
    std::optional<std::string> record;
    bool embed_input = false;
    bool fingerprint = false;
    std::optional<salus::replay::Fingerprint> expected;
};

// Speculative runs must not repeat the program's output or audit text on the user's terminal.
struct Discard : std::streambuf {
    int_type overflow(int_type c) override { return traits_type::not_eof(c); }
    std::streamsize xsputn(const char*, std::streamsize n) override { return n; }
};

template<class Execute>
int explore_schedules(const std::string& file, const Command& command, std::istream& input,
                      const std::string& fingerprint, Execute execute) {
    using namespace salus::coop;
    const unsigned limit = command.max_schedules.value_or(256), depth = command.schedule_depth.value_or(8);
    salus::RunOptions options = command.options;
    options.input = &input;
    Discard discard;
    std::ostream sink(&discard);
    struct Outcome { unsigned count = 0; std::string path; };
    std::map<std::optional<int>, Outcome> outcomes;
    std::optional<SchedulePath> path{std::in_place};
    std::optional<salus::Diagnostic> failure;
    bool depth_limited = false;
    unsigned runs = 0;
    while (path && runs < limit) {
        ++runs;
        input.clear();
        input.seekg(0);
        ScheduleRun choices(*path, depth);
        options.choices = &choices;
        try {
            const auto value = execute(options, sink);
            auto& outcome = outcomes[value];
            if (outcome.count++ == 0) outcome.path = format_schedule_path(*path);
        } catch (const salus::Diagnostic& d) {
            if (d.code != "E_RUNTIME") throw;
            failure = d;
        }
        depth_limited |= choices.depth_limited();
        if (failure) break;
        path = choices.next_path();
    }
    const bool run_limited = !failure && path.has_value();
    const bool limited = depth_limited || run_limited;
    std::cout << "{\"status\":\"" << (failure ? "panic" : limited ? "limited" : "complete")
              << "\",\"runs\":" << runs << ",\"maxSchedules\":" << limit << ",\"maxDepth\":" << depth
              << ",\"runLimit\":" << (run_limited ? "true" : "false")
              << ",\"depthLimit\":" << (depth_limited ? "true" : "false") << ",\"outcomes\":[";
    bool comma = false;
    for (const auto& [result, outcome] : outcomes) {
        if (comma) std::cout << ',';
        comma = true;
        std::cout << "{\"result\":" << (result ? std::to_string(*result) : "null") << ",\"runs\":" << outcome.count
                  << ",\"schedulePath\":\"" << outcome.path << "\"}";
    }
    std::cout << ']';
    if (!fingerprint.empty()) std::cout << ",\"fingerprint\":\"" << fingerprint << '"';
    if (failure) {
        std::cout << ",\"failure\":{\"code\":\"E_RUNTIME\",\"line\":" << failure->pos.line
                  << ",\"column\":" << failure->pos.column << ",\"schedulePath\":\""
                  << format_schedule_path(*path) << "\"}";
    }
    std::cout << "}\n" << std::flush;
    if (failure) report(file, *failure);
    return failure ? exit_diagnosed : limited ? exit_limited : exit_ok;
}

int compile(const std::string& path, const std::string& source, const Command& command, const char* driver,
            salus::replay::Recording* playback = nullptr) {
    try {
        if (playback && playback->identity.source != salus::replay::source_digest(source))
            throw salus::replay::RecordError("replay source has changed");
        std::string source_hash;
        if (command.fingerprint || command.expected) source_hash = salus::replay::source_digest(source);
        if (command.expected && command.expected->source != source_hash) {
            std::cerr << "salus: replay source has changed\n";
            return exit_usage;
        }
        std::vector<salus::Diagnostic> diagnostics;
        const salus::Program program = command.max_errors > 1
            ? salus::parse_for_check(source, diagnostics, command.max_errors) : salus::parse(source);
        auto options = command.options;
        if (command.record || playback) {
            salus::cli::recorded_run(program, source, path, command.record, playback, command.input_file,
                                     command.embed_input, command.action != Action::RunAst, command.action == Action::Debug,
                                     command.editor, command.hits ? &std::cerr : nullptr, options);
            return exit_ok;
        }
        if (command.expected) options.fingerprint = &*command.expected;
        std::optional<salus::coop::ScheduleRun> choices;
        if (command.schedule_path) options.choices = &choices.emplace(*command.schedule_path);
        std::string input_bytes, fingerprint;
        if (command.input_file) {
            auto bytes = salus::cli::read_file(*command.input_file);
            if (!bytes) { std::cerr << "salus: cannot read program input file\n"; return exit_usage; }
            input_bytes = std::move(*bytes);
        }
        if (command.fingerprint) {
            fingerprint = salus::replay::Fingerprint{source_hash, salus::replay::input_digest(source_hash, input_bytes)}.encode();
        }
        const bool native = command.action == Action::Build || command.action == Action::EmitLlvm;
        if (command.expected && !native && command.expected->input != salus::replay::input_digest(source_hash, input_bytes)) {
            std::cerr << "salus: replay input has changed\n";
            return exit_usage;
        }
        std::istringstream input(std::move(input_bytes));
        if (command.input_file || choices) options.input = &input;
        auto lower = [&](bool debug) {
            auto module = salus::mir::lower(program, debug);
            if (options.task_trace || choices) module.tasks = true;
            return module;
        };
        if (command.explore) {
            if (command.action == Action::RunAst) {
                const auto analysis = salus::detail::analyze(program);
                return explore_schedules(path, command, input, fingerprint, [&](const auto& opts, auto& sink) {
                    return salus::detail::execute_checked(analysis, sink, sink, opts);
                });
            }
            const auto module = lower(false);
            return explore_schedules(path, command, input, fingerprint, [&](const auto& opts, auto& sink) {
                return salus::mir::run(module, sink, sink, command.hits ? &std::cerr : nullptr, opts);
            });
        }
        switch (command.action) {
        case Action::Check:
        case Action::CheckLibrary: {
            if (diagnostics.empty()) {
                const bool require_main = command.action == Action::Check &&
                                          std::ranges::none_of(program.functions, &salus::Function::is_test);
                if (command.max_errors == 1) salus::check(program, require_main);
                else salus::detail::collect_diagnostics(program, require_main, command.max_errors, diagnostics);
            }
            for (const auto& diagnostic : diagnostics) report(path, diagnostic);
            return diagnostics.empty() ? exit_ok : exit_diagnosed;
        }
        case Action::RunAst:
            salus::execute(program, std::cout, std::cerr, options);
            break;
        case Action::RunMir:
            salus::mir::run(lower(false), std::cout, std::cerr,
                            command.hits ? &std::cerr : nullptr, options);
            break;
        case Action::Debug:
            salus::mir::debug(lower(true), path, source, command.editor, std::cout, std::cerr,
                              command.hits ? &std::cerr : nullptr, options);
            break;
        case Action::EmitLlvm:
            salus::mir::emit_llvm(lower(false), path, std::cout, command.hits, options, command.sanitize_native);
            break;
        case Action::Build: {
            const auto module = lower(false);
            try {
                salus::mir::build_native(module, path, command.output, driver, command.hits, options, command.sanitize_native);
            } catch (const std::exception& e) {
                std::cerr << "salus: " << e.what() << '\n';
                return exit_usage;
            }
            break;
        }
        }
        std::cout.flush();
        return exit_ok;
    } catch (const salus::replay::RecordError& error) {
        std::cerr << "salus: " << error.what() << '\n';
        return exit_usage;
    } catch (const salus::coop::ScheduleMismatch& mismatch) {
        std::cerr << "salus: " << mismatch.what() << '\n';
        return exit_usage;
    } catch (const salus::Diagnostic& diagnostic) {
        std::cout.flush(); // Output printed before a runtime error stays ahead of it.
        report(path, diagnostic);
    } catch (const std::exception& error) {
        std::cout.flush();
        std::cerr << "salus: internal error: " << error.what() << '\n';
    } catch (...) {
        std::cout.flush();
        std::cerr << "salus: internal error\n";
    }
    return exit_diagnosed;
}

int compile_file(const std::string& path, const Command& command, const char* driver) {
    const auto source = salus::cli::read_file(path);
    if (!source) {
        std::cerr << "salus: cannot read '" << path << "'\n";
        return exit_usage;
    }
    return compile(path, *source, command, driver);
}

std::string entry_file(const std::string& path) {
    return salus::project::is_manifest(path) ? salus::project::load(path).entry : path;
}

int project_command(const std::string& path, const char* driver, bool verify) {
    if (!salus::project::is_manifest(path)) return usage_error("expected a .salproj file");
    const auto project = salus::project::load(path);
    if (!verify) {
        using salus::editor::json_quoted;
        std::cout << "{\"salusProject\":1,\"entry\":" << json_quoted(project.entry)
                  << ",\"checks\":" << json_quoted(project.checks) << ",\"requirements\":"
                  << (project.requirements ? json_quoted(*project.requirements) : "null") << "}\n";
        return std::cout ? exit_ok : exit_usage;
    }
    const int checked = compile_file(project.entry, Command{}, driver);
    if (checked != exit_ok) return checked;
    if (project.requirements) {
        const int traced = salus::cli::trace_sources(project.checks, project.requirements, false);
        if (traced != exit_ok) return traced;
    }
    return salus::cli::project_tests(project.checks, driver);
}

int replay_command(int argc, char** argv) {
    if (argc < 3) return usage_error("replay requires a recording");
    Command settings;
    std::optional<std::string> source_file, engine;
    bool debug = false, info = false;
    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--info" && argc == 4) info = true;
        else if (arg == "--source" && !source_file && i + 1 < argc) source_file = argv[++i];
        else if (arg == "--input" && !settings.input_file && i + 1 < argc) settings.input_file = argv[++i];
        else if (arg == "--engine" && !engine && i + 1 < argc) engine = argv[++i];
        else if (arg == "--debug" && !debug) debug = true;
        else if (arg == "--editor" && !settings.editor) settings.editor = true;
        else if (arg == "--trace-result" && !settings.options.result_trace) settings.options.result_trace = &std::cerr;
        else if (arg == "--trace-tasks" && !settings.options.task_trace) settings.options.task_trace = &std::cerr;
        else return usage_error("invalid or repeated replay option");
    }
    if (engine && (*engine != "ast" && *engine != "mir")) return usage_error("expected --engine ast or mir");
    if (debug && engine) return usage_error("--debug selects the MIR debugger");
    if (settings.editor && (!debug || !salus::mir::editor_channels_open()))
        return usage_error("--editor requires --debug and editor descriptors 3 and 4");
    try {
        auto r = salus::replay::load_recording(argv[2]);
        if (info) {
            const char* input = r.embedded_input ? "embedded" : r.input_size ? "external" : "empty";
            std::cout << "{\"version\":1,\"engine\":\"" << (r.mir ? "mir" : "ast") << "\",\"input\":\"" << input
                      << "\",\"events\":" << r.events.size();
            if (!r.replayable()) {
                std::cout << ",\"replayable\":false,\"interrupted\":" << (r.interrupted ? "true" : "false")
                          << ",\"reloads\":[";
                for (std::size_t i = 0; i < r.reloads.size(); ++i) {
                    const auto& m = r.reloads[i];
                    if (i) std::cout << ',';
                    std::cout << "{\"task\":\"" << m.task << "\",\"revision\":" << m.revision
                              << ",\"line\":" << m.position.line << ",\"column\":" << m.position.column << '}';
                }
                std::cout << ']';
            }
            std::cout << "}\n";
            return exit_ok;
        }
        if (!r.replayable()) throw salus::replay::RecordError("session was reloaded or interrupted; deterministic replay unavailable (use --info)");
        const bool mir = engine ? *engine == "mir" : r.mir;
        settings.action = debug ? Action::Debug : mir ? Action::RunMir : Action::RunAst;
        const auto path = source_file.value_or(r.source_path);
        const auto source = salus::cli::read_file(path);
        if (!source) throw salus::replay::RecordError("cannot read recorded source; use --source FILE");
        return compile(path, *source, settings, argv[0], &r);
    } catch (const salus::replay::RecordError& error) {
        std::cerr << "salus: " << error.what() << '\n';
        return exit_usage;
    }
}

} // namespace

int main(int argc, char** argv) try {
    if (argc >= 3 && std::string_view(argv[1]) == "project" && std::string_view(argv[2]) == "--check") {
        const bool from_stdin = argc == 5 && std::string_view(argv[3]) == "--stdin";
        if (!from_stdin && argc != 4) return usage_error("expected project --check FILE or project --check --stdin NAME");
        const std::string path = argv[argc - 1];
        const auto source = from_stdin ? salus::read_bytes(std::cin) : salus::cli::read_file(path);
        if (!source) return usage_error("cannot read project manifest '" + path + "'");
        try { salus::project::parse(*source); }
        catch (const salus::Diagnostic& d) { report(path, d); return exit_diagnosed; }
        return exit_ok;
    }
    if (argc >= 2 && (std::string_view(argv[1]) == "project" || std::string_view(argv[1]) == "verify")) {
        if (argc != 3) return usage_error("expected project or verify followed by a .salproj file");
        return project_command(argv[2], argv[0], std::string_view(argv[1]) == "verify");
    }
    if (argc >= 2 && std::string_view(argv[1]) == "test") return salus::cli::test_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "trace") return salus::cli::trace_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "replay") return replay_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "repl") {
#ifdef _WIN32
        const bool interactive = _isatty(_fileno(stdin));
#else
        const bool interactive = isatty(STDIN_FILENO);
#endif
        return salus::run_repl(argc - 2, argv + 2, std::cin, std::cout, std::cerr, interactive);
    }
    if (argc == 2) {
        const std::string_view arg = argv[1];
        if (arg == "-h" || arg == "--help") {
            std::cout << usage_text;
            return exit_ok;
        }
    }
    if (argc >= 2 && std::string_view(argv[1]) == "fmt") return format_source(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "inspect") {
        if (argc != 3) return usage_error("expected inspect FILE or inspect --stdin");
        const auto source = std::string_view(argv[2]) == "--stdin" ? salus::read_bytes(std::cin)
                                                                  : salus::cli::read_file(argv[2]);
        if (!source) return usage_error("cannot read document to inspect");
        salus::navigation::inspect(*source, std::cout);
        return std::cout ? exit_ok : exit_usage;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "check") {
        Command settings;
        int index = 2;
        bool limit_set = false;
        while (index + 1 < argc) {
            const std::string_view flag = argv[index];
            if (flag == "--library" && settings.action != Action::CheckLibrary) {
                settings.action = Action::CheckLibrary;
                ++index;
            } else if (flag == "--max-errors" && !limit_set && index + 2 < argc) {
                const std::string_view number = argv[index + 1];
                const auto end = number.data() + number.size();
                const auto [last, error] = std::from_chars(number.data(), end, settings.max_errors);
                if (error != std::errc{} || last != end || settings.max_errors == 0)
                    return usage_error("--max-errors expects a positive unsigned integer");
                limit_set = true;
                index += 2;
            } else {
                break;
            }
        }
        // A lone positional path can literally be named "--stdin".
        const bool from_stdin = index + 1 < argc && std::string_view(argv[index]) == "--stdin";
        if (from_stdin) ++index;
        if (index != argc - 1) return usage_error("expected check [--library] [--max-errors N] FILE or --stdin NAME");
        if (!from_stdin) return compile_file(entry_file(argv[index]), settings, argv[0]);
        const auto source = salus::read_bytes(std::cin);
        if (!source) {
            std::cerr << "salus: cannot read standard input\n";
            return exit_usage;
        }
        return compile(argv[index], *source, settings, argv[0]);
    }
    if (argc < 3) return usage_error("expected a command and a source file");
    const std::string_view command = argv[1];
    Command settings;
    auto& options = settings.options;
    if (command == "run" || command == "emit-llvm" || command == "build" || command == "debug") {
        settings.action = command == "run"     ? Action::RunAst
                          : command == "build" ? Action::Build
                          : command == "debug" ? Action::Debug
                                               : Action::EmitLlvm;
        const bool native = command == "emit-llvm" || command == "build";
        bool schedule_set = false, engine_set = false;
        for (int i = 2; i < argc - 1; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--engine" && command == "run" && !engine_set && i + 1 < argc - 1) {
                const std::string_view engine = argv[++i];
                if (engine != "ast" && engine != "mir") return usage_error("expected --engine ast or --engine mir");
                settings.action = engine == "mir" ? Action::RunMir : Action::RunAst;
                engine_set = true;
            } else if (arg == "-o" && command == "build" && settings.output.empty() && i + 1 < argc - 1) {
                settings.output = argv[++i];
            } else if (arg == "--sanitize-native" && native && !settings.sanitize_native) {
                settings.sanitize_native = true;
            } else if (arg == "--editor" && command == "debug" && !settings.editor) {
                settings.editor = true;
            } else if (arg == "--record" && (command == "debug" || command == "run") && !settings.record && i + 1 < argc - 1) {
                settings.record = argv[++i];
            } else if (arg == "--embed-input" && (command == "debug" || command == "run") && !settings.embed_input) {
                settings.embed_input = true;
            } else if (arg == "--explore-schedules" && command == "run" && !settings.explore) {
                settings.explore = true;
            } else if (arg == "--fingerprint" && command == "run" && !settings.fingerprint) {
                settings.fingerprint = true;
            } else if (arg == "--expect-replay" && !settings.expected && i + 1 < argc - 1) {
                settings.expected = salus::replay::Fingerprint::parse(argv[++i]);
                if (!settings.expected) return usage_error("invalid replay fingerprint");
            } else if ((arg == "--max-schedules" || arg == "--schedule-depth") && command == "run" && i + 1 < argc - 1) {
                auto& field = arg == "--max-schedules" ? settings.max_schedules : settings.schedule_depth;
                const std::string_view number = argv[++i];
                unsigned value = 0;
                const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
                if (field || error != std::errc{} || end != number.data() + number.size() ||
                    (arg == "--max-schedules" && !value)) return usage_error("invalid or repeated exploration bound");
                field = value;
            } else if (arg == "--schedule-path" && !settings.schedule_path && i + 1 < argc - 1) {
                settings.schedule_path = salus::coop::parse_schedule_path(argv[++i]);
                if (!settings.schedule_path) return usage_error("invalid schedule path (expected v1 or v1.TASK/WIDTH...)");
            } else if (arg == "--input" && !native && !settings.input_file && i + 1 < argc - 1) {
                settings.input_file = argv[++i];
            } else if (arg == "--trace-mir" && !settings.hits) {
                settings.hits = true;
            } else if (arg == "--trace-tasks" && !options.task_trace) {
                options.task_trace = &std::cerr;
            } else if (arg == "--trace-result" && !options.result_trace) {
                options.result_trace = &std::cerr;
            } else if (arg == "--schedule" && !schedule_set && i + 1 < argc - 1) {
                const std::string_view order = argv[++i];
                if (!salus::select_schedule(order, options))
                    return usage_error("unknown scheduling order '" + std::string(order) + "'");
                schedule_set = true;
            } else {
                return usage_error("unknown, incomplete or repeated option '" + std::string(arg) + "'");
            }
        }
        if (settings.record && (settings.explore || settings.schedule_path))
            return usage_error("--record requires an ordinary run with an optional named schedule");
        if (settings.embed_input && !settings.record) return usage_error("--embed-input requires --record");
        if ((settings.explore && (schedule_set || settings.schedule_path)) || (schedule_set && settings.schedule_path))
            return usage_error("select one of --schedule, --schedule-path and --explore-schedules");
        if (!settings.explore && (settings.max_schedules || settings.schedule_depth))
            return usage_error("exploration bounds require --explore-schedules");
        if (settings.fingerprint && !settings.explore) return usage_error("--fingerprint requires --explore-schedules");
        if (settings.expected && !settings.schedule_path) return usage_error("--expect-replay requires --schedule-path");
        if (settings.action == Action::RunAst && settings.hits) return usage_error("--trace-mir requires a MIR backend");
        if (settings.action == Action::Build && settings.output.empty()) return usage_error("build requires -o OUTPUT");
        if (settings.editor && !salus::mir::editor_channels_open())
            return usage_error("debug --editor requires a readable descriptor 3 and a writable descriptor 4");
    } else {
        return usage_error("unknown command '" + std::string(command) + "'");
    }

    return compile_file(entry_file(argv[argc - 1]), settings, argv[0]);
} catch (const salus::project::LoadError& error) {
    report(error.file, error.diagnostic);
    return error.status;
} catch (const std::exception& error) {
    std::cerr << "salus: " << error.what() << '\n';
    return exit_usage;
}
