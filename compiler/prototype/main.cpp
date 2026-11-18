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
//   2  usage error or the source file could not be read

#include "mir.hpp"
#include "syntax.hpp"

#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace {

constexpr int exit_ok = 0;
constexpr int exit_diagnosed = 1;
constexpr int exit_usage = 2;

constexpr std::string_view usage_text =
    "usage: salus check FILE\n"
    "       salus check --stdin NAME\n"
    "       salus run [--engine ast|mir] [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE\n"
    "       salus emit-llvm [--sanitize-native] [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE\n"
    "       salus build -o OUTPUT [--sanitize-native] [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE\n"
    "       salus debug [--editor] [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE\n"
    "       salus -h | --help\n"
    "\n"
    "  check  parse and verify FILE without running it\n"
    "         --stdin NAME reads the source from standard input and labels diagnostics with NAME\n"
    "  run    verify FILE, then execute its main function\n"
    "         ast (default) supports the whole prototype. mir supports string interpolation, RAS/LPS geometry,\n"
    "         channels, virtual timeouts and SeqCst atomics\n"
    "         --schedule receiver-first (default), sender-first, deadline-first, store-first or load-first\n"
    "         deadline-first keeps the parent running at spawn and expires deadlines on ties\n"
    "         store-first queues children in order, load-first queues the newest child first\n"
    "         --trace-tasks writes scheduler events to standard error\n"
    "         --trace-result writes the successful return value of main to standard error\n"
    "  emit-llvm  write LLVM IR lowered from checked MIR to standard output\n"
    "  build  compile the same MIR to a host executable using clang++ (SALUS_CLANGXX overrides it)\n"
    "         --sanitize-native marks LLVM functions for ASan and links the ASan/UBSan runtime from make sanitized-runtime\n"
    "         a task executable accepts --schedule ORDER at launch to override the build default\n"
    "         --trace-mir records executed MIR coverage points and their source locations\n"
    "  debug  verify FILE, then run it in the MIR interpreter under a source debugger\n"
    "         reads debugger commands from standard input and writes the debugger to standard error\n"
    "         (type help); program output stays on standard output\n"
    "         --editor serves an editor instead: commands on descriptor 3, JSON events on descriptor 4\n";

int usage_error(std::string_view problem) {
    std::cerr << "salus: " << problem << '\n' << usage_text;
    return exit_usage;
}

std::optional<std::string> read_source(std::istream& in) {
    std::string contents;
    char buffer[8192];
    while (in.read(buffer, sizeof buffer) || in.gcount() > 0) {
        contents.append(buffer, static_cast<std::size_t>(in.gcount()));
    }
    // A clean stop is end-of-file without a hard error; an empty file is fine.
    if (in.bad() || !in.eof()) {
        return std::nullopt;
    }
    return contents;
}

std::optional<std::string> read_file(const std::string& path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        return std::nullopt;
    }
    std::ifstream in(path, std::ios::binary);
    return in ? read_source(in) : std::nullopt;
}

// Prints FILE:LINE:COLUMN: [CODE] message on one line.
void report(const std::string& path, const salus::Diagnostic& diagnostic) {
    std::string message = diagnostic.message;
    for (char& c : message) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    std::cerr << path << ':' << diagnostic.pos.line << ':' << diagnostic.pos.column
              << ": [" << diagnostic.code << "] " << message << '\n';
}

enum class Action { Check, RunAst, RunMir, EmitLlvm, Build, Debug };

struct Command {
    Action action = Action::Check;
    salus::RunOptions options;
    bool hits = false;
    bool sanitize_native = false;
    bool editor = false;
    std::string output;
};

int compile(const std::string& path, const std::string& source, const Command& command, const char* driver) {
    try {
        const salus::Program program = salus::parse(source);
        const auto& options = command.options;
        auto lower = [&](bool debug) {
            auto module = salus::mir::lower(program, debug);
            if (options.task_trace) module.tasks = true;
            return module;
        };
        switch (command.action) {
        case Action::Check:
            salus::check(program);
            break;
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

} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        const std::string_view arg = argv[1];
        if (arg == "-h" || arg == "--help") {
            std::cout << usage_text;
            return exit_ok;
        }
    }
    if (argc == 4 && std::string_view(argv[1]) == "check" && std::string_view(argv[2]) == "--stdin") {
        const auto source = read_source(std::cin);
        if (!source) {
            std::cerr << "salus: cannot read standard input\n";
            return exit_usage;
        }
        return compile(argv[3], *source, {}, argv[0]);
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
        if (settings.action == Action::RunAst && settings.hits) return usage_error("--trace-mir requires a MIR backend");
        if (settings.action == Action::Build && settings.output.empty()) return usage_error("build requires -o OUTPUT");
        if (settings.editor && !salus::mir::editor_channels_open())
            return usage_error("debug --editor requires a readable descriptor 3 and a writable descriptor 4");
    } else if (command == "check") {
        if (argc != 3) return usage_error("expected check FILE or check --stdin NAME");
    } else {
        return usage_error("unknown command '" + std::string(command) + "'");
    }

    const std::string path = argv[argc - 1];
    const std::optional<std::string> source = read_file(path);
    if (!source) {
        std::cerr << "salus: cannot read '" << path << "'\n";
        return exit_usage;
    }

    return compile(path, *source, settings, argv[0]);
}
