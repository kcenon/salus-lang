// Salus 컴파일러의 명령줄 드라이버이다.
//
//   salus check FILE           파일을 파싱하고 검사한다. 성공하면 출력 없이 종료한다.
//   salus check --stdin NAME   표준 입력을 검사하고 진단의 파일명으로 NAME을 쓴다.
//   salus run [--engine ast|mir] [options] FILE
//   salus emit-llvm [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE
//   salus build -o OUTPUT [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE
//   salus debug [--editor] [--schedule ORDER] [--trace-tasks] [--trace-mir] [--trace-result] FILE
//
// 호출자는 종료 상태로 검사와 실행 결과를 구분한다.
//   0  성공(-h / --help 포함), 또는 클라이언트가 종료한 디버그 세션
//   1  언어 진단 또는 런타임 오류가 보고됨
//   2  잘못된 인수, 읽을 수 없는 파일 또는 재생할 수 없는 스케줄
//   3  설정된 한계에서 검사하지 않은 분기가 남은 채 스케줄 탐색이 멈춤

#include "mir.hpp"
#include "mir_verify.hpp"
#include "analysis.hpp"
#include "cli_dap.hpp"
#include "cli_file.hpp"
#include "cli_lsp.hpp"
#include "cli_recording.hpp"
#include "cli_report.hpp"
#include "cli_subcommands.hpp"
#include "cli_test.hpp"
#include "cli_trace.hpp"
#include "editor_text.hpp"
#include "format.hpp"
#include "live_io.hpp"
#include "modules.hpp"
#include "replay_fingerprint.hpp"
#include "third_party/monocypher/monocypher.h"
#include "units.hpp"
#include "version.hpp"
#include "repl.hpp"
#include "navigation.hpp"
#include "project.hpp"
#include "scalar_io.hpp"
#include "schedule_path.hpp"
#include "syntax.hpp"
#include "trace_hit.hpp"

#include <algorithm>
#include <exception>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <cstddef>
#include <optional>
#include <set>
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

bool valid_doc_module_name(std::string_view name) {
    if (!salus::is_library_import(name)) return false;
    auto dot = name.find('.');
    if (dot == name.npos) return false;
    const auto first = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    do {
        name.remove_prefix(dot + 1);
        dot = name.find('.');
        const auto part = name.substr(0, dot);
        if (part.empty() || !first(part.front()) || !std::ranges::all_of(part, [&](char c) {
                return first(c) || (c >= '0' && c <= '9');
            })) return false;
    } while (dot != name.npos);
    return true;
}

constexpr std::string_view kSalusVersion = salus::kSalusVersion;

constexpr std::string_view usage_text =
    "usage: salus <command> [options] [target]\n"
    "\n"
    "Core CLI Commands:\n"
    "  salus new [--template basic|minimal|service|gateway] [--backend standalone|kcenon] DIR\n"
    "  salus run [--engine ast|mir|native] [--input FILE] [options] FILE [-- ARGS...]\n"
    "  salus build [-o OUTPUT] [--release [--anti-attach]] [--backend standalone|kcenon] [--report DIR] [options] FILE\n"
    "  salus check [--library] [--max-errors N] [--project FILE.salproj] FILE | --stdin NAME\n"
    "  salus test [--list] [--json] [--filter NAME] [--verifies ID] [--test-id ID] [--engines=ast|mir|native|both] [--input FILE] [--project FILE.salproj] [FILE|DIR]\n"
    "  salus fmt [--check | --write | --editor] [--indent-width N | --use-tabs] FILE | --stdin\n"
    "  salus repl [--engine native] [--sanitize-native] [--input FILE] [MODULE.sal|FILE.salproj]\n"
    "  salus pkg <verify|lock|add|remove|update|install|tree|list|vendor> [options]\n"
    "  salus doc [--json | --markdown] FILE|DIR\n"
    "  salus lsp\n"
    "  salus dap [--stdio | --listen HOST:PORT --session-token TOKEN] [options]\n"
    "  salus -h | --help | -v | --version\n"
    "\n"
    "Verification, Debugging & Compliance Commands:\n"
    "  salus verify [--requirements IDS.txt] [--evidence FILE]... [--report DIR] [options] FILE.salproj\n"
    "  salus trace [--json] [--requirements IDS.txt] [--evidence FILE]... [FILE|DIR]\n"
    "  salus trace --impact REV|BASE..TIP|BASE...TIP [--json] [FILE|DIR]\n"
    "  salus debug [--show-strings] [--record SESSION.salrec [--embed-input] [--keep-sources DIR [--authenticate-sources]]] [--editor] [--schedule ORDER | --schedule-path TOKEN] [--input FILE] [trace options] FILE\n"
    "  salus run [--engine ast|mir] --explore-schedules [--max-schedules N] [--schedule-depth N] [--fingerprint --debug-sources 1] [--input FILE] FILE\n"
    "  salus run --record SESSION.salrec [--embed-input] [--input FILE] [--engine ast|mir] [--schedule ORDER] FILE\n"
    "  salus replay SESSION.salrec [--sources-from DIR [--require-source-auth]] [--source FILE|FILE.salproj] [--input FILE] [--debug [--editor] [--record NEW.salrec [--keep-sources DIR [--authenticate-sources]]] | --engine ast|mir] [--trace-mir]\n"
    "  salus replay SESSION.salrec --info [--debug-sources 1 [--summary]]\n"
    "  salus sources DIR --keep SESSION.salrec [--keep SESSION.salrec]... [--require-source-auth] [--prune]\n"
    "  salus project FILE.salproj | --check (FILE.salproj | --stdin NAME)\n"
    "  salus inspect [--project FILE.salproj] (FILE | --stdin [NAME])\n"
    "  salus emit-llvm [--release [--anti-attach]] [--no-salus-runtime] [--sanitize-native] [--schedule ORDER | --schedule-path TOKEN] [trace options] FILE\n"
    "  salus audit [options] FILE|FILE.salproj\n"
    "  salus lint [options] FILE|FILE.salproj\n"
    "  salus bindgen [options] HEADER.h\n"
    "  salus sbom [options] FILE.salproj\n"
    "  salus provenance [options] FILE\n"
    "  salus verify-binary [options] BINARY\n"
    "  salus seal [options] FILE\n"
    "  salus unseal [options] FILE\n"
    "  salus coverage-matrix [options] FILE.salproj\n"
    "  salus evidence [options] FILE.salproj\n"
    "  salus units [options]\n"
    "\n"
    "Details:\n"
    "  check  parse and verify FILE without running it\n"
    "         --library allows a module without a main function\n"
    "         --max-errors N reports up to N independent diagnostics (default 1)\n"
    "         --stdin NAME reads the source from standard input and labels diagnostics with NAME; when NAME has\n"
    "         a directory, local imports are read from that directory (a bare NAME cannot import local modules)\n"
    "         --project FILE.salproj reads local imports from the project entry's directory, as test and verify do\n"
    "  inspect  emit editor symbols, types and references as JSON; --stdin reads the current buffer\n"
    "           FILE or --stdin NAME reads local imports as check does; anonymous --stdin uses only the buffer\n"
    "  project  print resolved entry, checks and requirements paths as JSON\n"
    "  verify   check the project entry, trace requirements, then compare AST, MIR and native tests\n"
    "           --report DIR [--report-format json|markdown|html|both|all] [--binary BIN] [--verify-reproducible] emits verification-report\n"
    "           check, run, build, debug and emit-llvm also accept a .salproj as FILE; test and trace use its checks\n"
    "  modules  import a.b; reads a/b.sal from the directory of the entry source (the project entry for a .salproj,\n"
    "           the given directory for test and trace) and calls its export fn as b::name(...)\n"
    "  fmt    print formatted source. --check returns 1 when formatting would change it\n"
    "         default indent is 4 spaces; --indent-width accepts 1 to 16\n"
    "  repl   open a checked interactive session; type :help to list commands\n"
    "         --engine native compiles a scalar module graph on macOS/Linux; :reload replaces function bodies between calls\n"
    "  test   run #[test] functions (default mir); both compares AST, MIR and native outcomes\n"
    "         list or filter tests by name and verification ID; default path is the current directory\n"
    "         --project FILE.salproj runs only the given entry or checks source/directory with the project's module root\n"
    "  trace  check static implementation and test links, optionally against a requirements list\n"
    "         --impact compares committed Salus functions and lists linked IDs and tests to rerun\n"
    "  run    verify FILE, then execute its main function\n"
    "         mir (default) executes checked MIR (the same engine used by debug and replay); ast selects the AST\n"
    "         interpreter; native builds and runs a temporary executable via LLVM\n"
    "         --schedule receiver-first (default), sender-first, deadline-first, store-first or load-first\n"
    "         --explore-schedules searches task choices and prints a JSON report (exit 3 on a bound)\n"
    "         --max-schedules N (default 256) and --schedule-depth N (default 8) bound this search\n"
    "         --schedule-path TOKEN reproduces a reported order in run, debug, build or emit-llvm\n"
    "         --fingerprint adds an identity for the source and input to an exploration report\n"
    "         with local modules the report has \"linked\":{\"debugger\":false,\"sources\":[...]} for editors that reproduce\n"
    "         it without a debugger; --debug-sources 1 asks for a client that understands linked source table 1 and\n"
    "         reports \"debugger\":true: salus debug with --schedule-path and --expect-replay pins that path and identity\n"
    "         (an AST or MIR exploration gives the same tokens, identity and report)\n"
    "         --expect-replay ID checks those bytes when reproducing a --schedule-path\n"
    "         --input FILE supplies program input to run/debug; exploration and path replay default to empty input\n"
    "         --record saves an encrypted actual run; --embed-input includes the consumed fixture bytes\n"
    "         a program that imports local modules is saved as a version 2 recording of every linked file\n"
    "         deadline-first keeps the parent running at spawn and expires deadlines on ties\n"
    "         store-first queues children in order, load-first queues the newest child first\n"
    "         --trace-tasks writes scheduler events to standard error\n"
    "         --trace-result writes the return outcome of main to standard error\n"
    "  replay  checks the source and input, then reproduces the recorded dispatches, clock and outcome\n"
    "         --info prints the engine, input mode and event count as JSON without running the program\n"
    "         a recording saved by a built executable reports \"engine\":\"native\" and replays with MIR by default\n"
    "         (a version 2 recording keeps \"debugger\":false there for editors that replay it without a debugger)\n"
    "         --info --debug-sources 1 asks for a client that understands linked source table 1: it reports\n"
    "         \"debugger\":true for a version 2 recording that replay --debug can open; version 1 output is unchanged\n"
    "         a debug session stopped before the program ended reports \"replayable\":false,\"interrupted\":true and\n"
    "         \"debugger\":false in both forms; this salus adds where it ended (\"end\") and replays it up to that point:\n"
    "         its stop, before the program started, or the input read it waited on. There replay writes one line to\n"
    "         standard error and exits 0; --debug stops there and refuses c, s, n and o (an earlier salus's recording\n"
    "         without \"end\" is refused before reading sources or input)\n"
    "         a debug session that reloaded function bodies is refused the same way and lists each revision in\n"
    "         \"reloads\"; a version 2 recording adds the FILE_ID of the stop (\"source\") and of the files that\n"
    "         revision edited (\"changed\")\n"
    "         --info --debug-sources 1 --summary prints the same object with the number of reload points\n"
    "         (\"reloadCount\") in place of the \"reloads\" list, so its size stays small\n"
    "         a recording from this salus also numbers each stop (\"sequence\") and ends with \"sourcesFrom\":true\n"
    "         when --sources-from DIR can replay it: DIR holds the bytes of every revision under their SHA-256\n"
    "         (debug --keep-sources writes it); a file whose path still has the recorded bytes is read there\n"
    "         instead. Each revision is applied again at its recorded stop, with or without --debug [--editor]\n"
    "         --require-source-auth checks that the --sources-from store is authenticated. A recording bound to a\n"
    "         store always requires that store, with or without reloads. --info reports \"authenticatedSources\":true\n"
    "         --source FILE reads a moved entry (its directory is the module root); a .salproj selects its entry\n"
    "         --trace-mir writes MIR hits when the replay engine is MIR\n"
    "         --debug replays read-only under the MIR debugger, with every linked file of a version 2 recording;\n"
    "         after a matching run it exits 1 for a recorded Err or panic and 0 for other outcomes; it exits 2 when\n"
    "         the replay diverges; q or the end of debugger commands also exits 0 without checking the rest\n"
    "         --record NEW.salrec (with --debug, for an interrupted recording that records where it ended) saves the\n"
    "         session as a new recording once it resumes past that end: the replayed part and what ran after it, up\n"
    "         to a run to the end or a new interruption; a session that does not resume saves nothing\n"
    "         resume enables hot reload at debugger stops; also pass --keep-sources DIR with --record to\n"
    "         enable reloads and retain the sources of every revision for the new recording\n"
    "  sources  reports which files of a source store (debug --keep-sources DIR) the recordings named by --keep\n"
    "         need for replay --sources-from: every file of every revision, revision 1 included (a recording without\n"
    "         reloads needs its revision 1), as one JSON line with each recording's \"needed\" count and \"missing\"\n"
    "         hashes, the stored sources no kept recording needs (\"unneeded\") and the entries it leaves alone\n"
    "         (\"ignored\": a name that is not a SHA-256, a link, a directory, a special file or bytes that do not match\n"
    "         the name). It removes nothing unless --prune is given; then it removes exactly the \"unneeded\" sources\n"
    "         and lists them in \"removed\". A recording it cannot read stops it before the store is opened\n"
    "         (exit 2). Do not prune a store that a recording session is still writing\n"
    "  emit-llvm  write LLVM IR lowered from checked MIR to standard output; link it with libsalus_rt.a\n"
    "         --no-salus-runtime emits an entry that links without libsalus_rt.a for a program that calls none of it\n"
    "         (output, input, panics, tasks or traces need the runtime and are refused); that executable cannot record\n"
    "  build  compile the same MIR to a host executable using clang++ (SALUS_CLANGXX overrides it)\n"
    "         --sanitize-native marks LLVM functions for ASan and links the ASan/UBSan runtime (libsalus_rt_sanitized.a)\n"
    "         --release [--anti-attach] enables release hardening (RLIMIT_CORE=0 and fail-closed Phi::reveal audit by default; --anti-attach opts into ptrace(PT_DENY_ATTACH)/PR_SET_DUMPABLE=0)\n"
    "         a task executable accepts --schedule ORDER or --schedule-path TOKEN at launch, and --input FILE\n"
    "         an executable (or emit-llvm output linked with libsalus_rt.a) accepts --record SESSION.salrec\n"
    "         [--embed-input] [--input FILE] [--schedule ORDER]: it saves the same encrypted recording as run --record\n"
    "         of the files it was built from, with engine native, without the compiler or sources at run time\n"
    "         --trace-mir records executed MIR coverage points and their source locations; with local modules\n"
    "         each line is 'hit ' followed by a JSON object with point, file (0 is the entry), path, line and column\n"
    "         --report DIR [--report-format json|markdown|html|both|all] [--evidence FILE]... [--verify-reproducible] [--strict-report]\n"
    "         or .salproj report \"DIR\"; emits build-report.{json,md,html} and companion artifacts; --no-report suppresses it\n"
    "  debug  verify FILE, then run it in the MIR interpreter under a source debugger\n"
    "         reads debugger commands from standard input and writes the debugger to standard error\n"
    "         (type help); reload checks saved bodies for subsequent calls. Program output stays on standard output\n"
    "         watch NAME stops in the writer when a visible AtomicI32 changes in any task\n"
    "         with local modules it starts from the files the loader read (revision 1): sources lists their FILE_IDs\n"
    "         (0 is the entry), b FILE_ID:LINE breaks in a module and b LINE in the entry; reload reads the\n"
    "         saved entry and loaded modules again and applies their edited bodies as one revision (a changed\n"
    "         import graph, file order or declaration needs a restart). --schedule-path with --expect-replay pins\n"
    "         a reported order and, like replay --debug, keeps the files fixed\n"
    "         --record saves a recording of the loaded files (version 2 with local modules): a run to the end (a\n"
    "         return or the original panic) replays like run --record; q, the end of debugger commands or a closed\n"
    "         editor channel saves an interrupted recording of the observed prefix and where it ended, which\n"
    "         replays up to that point;\n"
    "         an applied reload adds its stop, its sequence number and the hashes of every file of the new\n"
    "         revision; such a recording replays only with replay --sources-from\n"
    "         --keep-sources DIR stores the bytes of every file of revision 1 and of each file a reload changed\n"
    "         as DIR/SHA256 for that replay. --authenticate-sources initializes an empty store or reuses a store\n"
    "         authenticated with the recording key. It binds the resulting recording to that store\n"
    "         --editor serves an editor instead: commands on descriptor 3, JSON events on descriptor 4\n"
    "         (an editor recording a linked program must accept linked source table 1 before anything is saved)\n";

int usage_error(std::string_view problem) {
    std::cerr << "salus: " << problem << '\n' << usage_text;
    return exit_usage;
}

bool is_valid_report_format(std::string_view fmt) {
    return fmt == "json" || fmt == "markdown" || fmt == "html" || fmt == "both" || fmt == "all";
}

// FILE:LINE:COLUMN: [CODE] message를 한 줄에 출력한다.
void report(const std::string& path, const salus::Diagnostic& diagnostic) {
    std::cerr << salus::cli::diagnostic_line(path, diagnostic);
}

int format_source(int argc, char** argv) {
    bool check_only = false, editor = false, write_in_place = false, indent_set = false;
    std::string indent(4, ' ');
    int i = 2;
    for (; i < argc - 1; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--check" && !check_only && !editor && !write_in_place) check_only = true;
        else if (flag == "--editor" && !editor && !check_only && !write_in_place) editor = true;
        else if (flag == "--write" && !write_in_place && !check_only && !editor) write_in_place = true;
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
    if (write_in_place && from_stdin) return usage_error("fmt --write cannot be combined with --stdin");
    const auto source = from_stdin ? salus::read_bytes(std::cin) : salus::cli::read_file(path);
    if (!source) return usage_error("cannot read source to format");
    try {
        const auto result = salus::formatting::format(*source, indent);
        if (check_only) return *source == result ? exit_ok : exit_diagnosed;
        if (write_in_place) {
            if (!salus::cli::write_file_atomic(path, result)) {
                return usage_error("cannot write formatted source");
            }
            return exit_ok;
        }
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

int new_project(int argc, char** argv) {
    std::string tmpl = "basic";
    std::string backend;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view arg = argv[i];
        if (arg == "--template" && i + 2 < argc) {
            tmpl = argv[i + 1];
            i += 2;
        } else if (arg.starts_with("--template=")) {
            tmpl = std::string(arg.substr(11));
            ++i;
        } else if (arg == "--backend" && i + 2 < argc) {
            backend = argv[i + 1];
            i += 2;
        } else if (arg.starts_with("--backend=")) {
            backend = std::string(arg.substr(10));
            ++i;
        } else {
            break;
        }
    }
    if (i != argc - 1) return usage_error("new requires [--template basic|minimal|service|gateway] [--backend standalone|kcenon] DIR");
    if (tmpl == "minimal") tmpl = "basic";
    if (tmpl != "basic" && tmpl != "service" && tmpl != "gateway")
        return usage_error("--template expects basic, minimal, service or gateway");
    if (!backend.empty() && backend != "standalone" && backend != "kcenon")
        return usage_error("--backend expects standalone or kcenon");

    const std::filesystem::path target(argv[i]);
    const std::string raw_name = target.filename().string();
    if (raw_name.empty() || raw_name == "." || raw_name == "..")
        return usage_error("new requires a valid project directory name");
    std::string module_name;
    for (const char ch : raw_name) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9' && !module_name.empty()) || ch == '_') {
            module_name.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch);
        } else if (ch == '-') {
            module_name.push_back('_');
        }
    }
    if (module_name.empty()) return usage_error("project directory name must contain ASCII letters");
    std::error_code ec;
    if (std::filesystem::exists(target, ec)) return usage_error("target directory already exists: " + target.string());
    if (!std::filesystem::create_directories(target, ec) || ec)
        return usage_error("cannot create project directory: " + target.string());
    const auto salproj_path = target / (module_name + ".salproj");
    const auto main_path = target / "main.sal";
    const auto req_path = target / (module_name + ".requirements.txt");
    const bool has_checks_dir = tmpl == "service" || tmpl == "gateway";
    {
        std::ofstream proj(salproj_path, std::ios::binary);
        proj << "entry \"main.sal\";\n";
        if (has_checks_dir) proj << "checks \"checks\";\n";
        proj << "requirements \"" << module_name << ".requirements.txt\";\n";
        if (!backend.empty()) proj << "runtime_backend \"" << backend << "\";\n";
        if (!proj) return usage_error("cannot write " + salproj_path.string());
    }
    {
        std::ofstream req(req_path, std::ios::binary);
        req << "REQ-APP-01\n";
        if (!req) return usage_error("cannot write " + req_path.string());
    }
    if (has_checks_dir) {
        const auto checks_dir = target / "checks";
        if (!std::filesystem::create_directories(checks_dir, ec) || ec)
            return usage_error("cannot create checks directory: " + checks_dir.string());
        const auto core_path = checks_dir / "core.sal";
        const auto test_path = checks_dir / "core_test.sal";
        {
            std::ofstream core(core_path, std::ios::binary);
            core << "module checks.core;\n\n"
                 << "#[req(\"REQ-APP-01\")]\n"
                 << "export fn health_status() -> i32 {\n"
                 << "    0\n"
                 << "}\n";
            if (!core) return usage_error("cannot write " + core_path.string());
        }
        {
            std::ofstream test(test_path, std::ios::binary);
            test << "module checks.core_test;\n\n"
                 << "import checks.core;\n\n"
                 << "#[test]\n"
                 << "#[verifies(\"REQ-APP-01\")]\n"
                 << "fn test_health_status() {\n"
                 << "    assert(core::health_status() == 0);\n"
                 << "}\n";
            if (!test) return usage_error("cannot write " + test_path.string());
        }
    }
    {
        std::ofstream src(main_path, std::ios::binary);
        if (tmpl == "service") {
            src << "module " << module_name << ";\n\n"
                << "import salus.pool;\n"
                << "import salus.framing;\n"
                << "import salus.db;\n\n"
                << "#[req(\"REQ-APP-01\")]\n"
                << "export fn main() -> i32 {\n"
                << "    let t0: i64 = time::monotonic_ms();\n"
                << "    io::println(pool::backend_name());\n"
                << "    io::println(framing::backend_name());\n"
                << "    io::println(db::backend_name());\n"
                << "    let elapsed: i64 = time::monotonic_ms() - t0;\n"
                << "    if elapsed < 0 { return 1; }\n"
                << "    return 0;\n"
                << "}\n";
        } else if (tmpl == "gateway") {
            src << "module " << module_name << ";\n\n"
                << "import salus.pool;\n"
                << "import salus.framing;\n"
                << "import salus.db;\n"
                << "import salus.dicom;\n\n"
                << "#[req(\"REQ-APP-01\")]\n"
                << "export fn main() -> i32 {\n"
                << "    let t0: i64 = time::monotonic_ms();\n"
                << "    let ds: i32 = dicom::new_dataset();\n"
                << "    if ds < 1 { return 1; }\n"
                << "    let hl7: str = \"MSH|^~\\\\&|HIS|HOSP|PACS|HOSP|20261211||ORM^O01|MSG1|P|2.5\\rPID|1||P100||Kim^Minho||19850101|M\\rOBR|1|ORD1|ACC100|CT^Chest||||||||||||||||||||CT\";\n"
                << "    if dicom::bridge_hl7_orm_to_mwl(hl7, ds) != 0 { return 2; }\n"
                << "    if dicom::set_tag(ds, \"00280301\", \"CS\", \"NO\") != 0 { return 6; }\n"
                << "    if dicom::deidentify_ps315(ds) != 0 { return 3; }\n"
                << "    if dicom::free_dataset(ds) != 0 { return 4; }\n"
                << "    io::println(pool::backend_name());\n"
                << "    io::println(dicom::backend_name());\n"
                << "    let elapsed: i64 = time::monotonic_ms() - t0;\n"
                << "    if elapsed < 0 { return 5; }\n"
                << "    return 0;\n"
                << "}\n";
        } else {
            src << "module " << module_name << ";\n\n"
                << "#[req(\"REQ-APP-01\")]\n"
                << "fn greeting(name: str) -> String {\n"
                << "    f\"Hello, {name}!\"\n"
                << "}\n\n"
                << "#[test]\n"
                << "#[verifies(\"REQ-APP-01\")]\n"
                << "fn test_greeting() {\n"
                << "    assert(greeting(\"Salus\") == \"Hello, Salus!\");\n"
                << "}\n\n"
                << "#[req(\"REQ-APP-01\")]\n"
                << "export fn main() {\n"
                << "    io::println(greeting(\"Salus\"));\n"
                << "}\n";
        }
        if (!src) return usage_error("cannot write " + main_path.string());
    }
    std::cout << "created Salus project in " << target.string() << '\n';
    return exit_ok;
}

enum class Action { Check, CheckLibrary, RunAst, RunMir, RunNative, EmitLlvm, Build, Debug };

struct Command {
    Action action = Action::Check;
    unsigned max_errors = 1;
    salus::RunOptions options;
    bool hits = false;
    bool sanitize_native = false;
    bool release_build = false;
    bool anti_attach = false;
    // emit-llvm --no-salus-runtime: Salus 런타임 아카이브 없이 링크되는 진입점이다. 그 실행 파일은 기록하지 않는다.
    bool no_runtime = false;
    bool editor = false;
    std::string output;
    std::string target_triple;
    std::string sysroot;
    std::vector<std::string> link_flags;
    std::vector<std::string> program_args;
    salus::mir::BuildBackendOptions backend;
    bool backend_cli_set = false;
    bool kcenon_adapter_cli_set = false;
    bool explore = false;
    std::optional<unsigned> max_schedules, schedule_depth;
    std::optional<salus::coop::SchedulePath> schedule_path;
    std::optional<std::string> input_file;
    std::optional<std::string> record;
    // replay --debug --record의 미저장 알림 상태다(replay_command가 쥔다, cli_recording.hpp).
    salus::cli::ResumedRecordNotice* resumed_notice = nullptr;
    // debug --record --keep-sources DIR: 판별 원문 저장소다(recording.hpp의 SourceStore, 단일 소스와 연결한 프로그램).
    std::optional<std::string> keep_sources;
    bool authenticate_sources = false;
    bool embed_input = false;
    bool pseudonymize_phi = false;
    bool fingerprint = false;
    // run [--engine ast|mir] --explore-schedules --fingerprint --debug-sources 1: 소스 목록 판 1을 이해하는 클라이언트가 보낸 탐색이다.
    // 연결한 프로그램의 보고서에 "debugger":true를 쓰는 것만 다르다. 실행·출력·종료 코드는 협상하지 않은 탐색과 같다.
    bool debug_sources = false;
    std::optional<salus::replay::Fingerprint> expected;
    // check --project로 받은 모듈 뿌리다. 프로젝트의 checks 소스가 entry의 디렉터리에서 로컬 import를 찾게 한다.
    std::optional<std::string> module_root;
    std::optional<salus::modules::DocPrelude> doc_prelude;
    salus::DocModules doc_modules;
    bool doc_omissions = false;
    std::optional<char> safety_class;
    std::optional<std::string> report_dir;
    std::string report_format = "both";
    bool report_format_set = false;
    bool no_report = false;
    bool verify_reproducible = false;
    bool strict_report = false;
    std::vector<std::string> evidence_files;
    std::string raw_target_arg;
    std::optional<std::string> manifest_path;
    std::optional<salus::project::Manifest> manifest;
};

// 추측 실행은 사용자 터미널에 프로그램 출력이나 감사 텍스트를 반복하면 안 된다.
struct Discard : std::streambuf {
    int_type overflow(int_type c) override { return traits_type::not_eof(c); }
    std::streamsize xsputn(const char*, std::streamsize n) override { return n; }
};

// 같은 소스와 입력에서 스케줄 접두사만 바꿔 실행한다. 실패한 경로를 기록해 디버거에서 같은 선택을 재현할 수 있게 한다.
template<class Execute>
int explore_schedules(const std::vector<salus::modules::File>& files, const Command& command, std::istream& input,
                      const std::string& fingerprint, Execute execute) {
    const std::string& file = files.front().path;
    using namespace salus::coop;
    const unsigned limit = command.max_schedules.value_or(256), depth = command.schedule_depth.value_or(8);
    salus::RunOptions options = command.options;
    options.input = &input;
    Discard discard;
    std::ostream sink(&discard);
    struct Outcome { unsigned count = 0; std::string path; };
    std::map<salus::EntryOutcome, Outcome> outcomes;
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
        std::cout << "{\"result\":" << (result.kind == salus::EntryKind::Unit ? "null" : std::to_string(result.value));
        if (result.kind == salus::EntryKind::Checked) std::cout << ",\"resultKind\":\"Result<void>\"";
        std::cout << ",\"runs\":" << outcome.count
                  << ",\"schedulePath\":\"" << outcome.path << "\"}";
    }
    std::cout << ']';
    if (!fingerprint.empty()) std::cout << ",\"fingerprint\":\"" << fingerprint << '"';
    // 로컬 모듈을 연결한 프로그램임을 실패 위치와 상관없이 알린다. 같은 경로·지문은 salus run·build의
    // --schedule-path·--expect-replay로 재현하고, salus debug도 로더가 읽은 파일 묶음을 고정해 같은 경로를 디버깅한다.
    // 협상하지 않은 보고서는 디버거 없이 재현하는 이전 편집기를 위해 "debugger":false를 바이트 그대로 유지한다.
    // 소스 목록 판 1을 협상한 탐색(--debug-sources 1, 늘 --fingerprint와 함께)만 디버거로 열 수 있음을 true로 알린다.
    // 단일 소스 프로그램의 보고서에는 이 필드가 없다. UTF-8이 아닌 경로 바이트는 적중 줄과 같은 16진 표기다.
    const bool linked = files.size() > 1;
    if (linked) {
        std::vector<std::string_view> sources;
        for (const auto& source : files) sources.push_back(source.path);
        std::cout << ",\"linked\":" << salus::linked_report(sources, command.debug_sources);
    }
    if (failure) {
        std::cout << ",\"failure\":{\"code\":\"E_RUNTIME\",\"line\":" << failure->pos.line
                  << ",\"column\":" << failure->pos.column;
        // 연결한 프로그램의 실패는 시작 소스에서 났더라도 파일을 함께 적는다. 행 번호가 어느 파일의 것인지 분명하다.
        if (linked)
            std::cout << ',' << salus::json_file_field(salus::modules::path_of(files, *failure, file));
        std::cout << ",\"schedulePath\":\"" << format_schedule_path(*path) << "\"}";
    }
    std::cout << "}\n" << std::flush;
    if (failure) report(salus::modules::path_of(files, *failure, file), *failure);
    return failure ? exit_diagnosed : limited ? exit_limited : exit_ok;
}

// 시작 소스와 그 소스가 가져온 로컬 모듈을 파싱한 뒤 요청한 검사·실행·빌드 경로로 보낸다.
// 진단은 위치가 속한 파일의 경로로 보고한다. 표준 입력의 소스(편집기의 저장하지 않은 버퍼)는 NAME이 디렉터리를
// 포함할 때만 그 디렉터리에서 모듈을 찾는다. 시작 소스 자체는 디스크에서 다시 읽지 않는다. 디렉터리가 없는 이름은
// 모듈 디렉터리가 없다는 뜻이며, 현재 작업 디렉터리를 대신 쓰지 않고 로컬 import를 거부한다.
// sources_from은 순번을 담은 여러 판 기록의 재생(replay --sources-from DIR)이다. 판 1의 가져온 모듈도 일반 경로의 바이트가
// 기록의 해시와 다르면(세션 뒤 디스크는 보통 마지막 판이다) 저장소에서 읽는다(cli::revision_source).
int compile(const std::string& path, const std::string& source, const Command& command, const char* driver,
            salus::replay::Recording* playback = nullptr, bool from_stdin = false,
            const salus::replay::SourceReader* sources_from = nullptr) {
    std::vector<salus::modules::File> files{{path, source, {}}};
    try {
        // 기록한 시작 소스와 다르면 파싱하거나 모듈을 읽기 전에 거부한다.
        if (playback && playback->entry_digest() != salus::replay::source_digest(source))
            throw salus::replay::RecordError("replay source has changed");
        // 단일 소스의 해시가 다르면 소스가 바뀐 것이다. 연결한 프로그램은 가져온 모듈까지 읽은 뒤 다시 비교한다.
        const bool entry_changed = command.expected && command.expected->source != salus::replay::source_digest(source);
        std::vector<salus::Diagnostic> diagnostics;
        salus::Program program;
        try {
            const auto* doc_modules = command.doc_modules.empty() ? nullptr : &command.doc_modules;
            program = command.max_errors > 1 || command.doc_omissions
                ? salus::parse_for_check(source, diagnostics, command.max_errors, command.doc_omissions, doc_modules)
                : salus::parse(source, 0, false, doc_modules);
            if (command.manifest) program.pinned_data_contents = command.manifest->pinned_data_contents;
            if (diagnostics.empty()) {
                std::optional<std::filesystem::path> root;
                const std::filesystem::path named(path);
                if (command.module_root) root = *command.module_root;
                else if (!from_stdin || named.has_parent_path()) root = named.parent_path();
                if (sources_from && playback) {
                    // 로더가 다음에 붙일 파일 번호의 기록한 해시로 고른다. 기록한 소스 표보다 많은 파일을 요구하면 판 1을
                    // 다시 만들 수 없음이 이미 정해졌으므로, 그 경로를 읽지 않고(FIFO에서 기다리지 않는다) 판 2 이후와 같은
                    // 파일 묶음 불일치로 끝낸다(종료 코드 2).
                    const salus::modules::Reader read = [&](const std::string& module) -> std::optional<std::string> {
                        const auto index = files.size();
                        if (index >= playback->sources.size())
                            throw salus::replay::RecordError(salus::mir::rebuild_failure(1, "files"));
                        return salus::cli::revision_source(*sources_from, 1, index, playback->sources[index].digest, module);
                    };
                    const salus::modules::Prober probe = [&](const std::string& name, const std::string& module, bool declarations)
                            -> salus::modules::Probe {
                        const auto& sources = playback->sources;
                        const auto found = std::ranges::find(sources, name, &salus::replay::Recording::Source::module);
                        if (found == sources.end()) return {};
                        if (!declarations) return {true};
                        return {true, salus::cli::revision_source(*sources_from, 1, found - sources.begin(), found->digest, module)};
                    };
                    salus::modules::link(program, root, files, read, probe);
                } else if (command.doc_prelude || doc_modules) {
                    salus::modules::link_doc(program, root, files, command.doc_prelude,
                                            command.doc_modules, command.doc_omissions);
                } else salus::modules::link(program, root, files);
            }
        } catch (const salus::Diagnostic& diagnostic) {
            // 재생할 시작 소스는 위에서 확인했다. 가져온 모듈이 없어졌거나 새로 잘못된 것도 바뀐 소스다.
            if (!entry_changed && !playback) throw;
            // 여러 판 기록의 재생은 판 1의 파일을 기록한 해시로 골랐으므로(기록한 소스 표 밖의 파일은 읽지 않는다), 그 원문을
            // 파싱·연결하지 못한 것은 판 1을 다시 만들지 못한 것이다(판 2 이후와 같은 문구).
            if (sources_from && playback) {
                std::cerr << "salus: " << salus::mir::rebuild_failure(1, "compile", diagnostic.code) << '\n';
                return exit_usage;
            }
            std::cerr << "salus: replay source has changed\n";
            return exit_usage;
        }
        // 일반 salus debug, 기록하는 디버그 세션(debug --record)과 v2 기록의 디버거 재생(replay --debug)은 로더가 읽은
        // 파일 묶음 그대로를 판 1로 디버깅한다(재생은 읽기 전용 고정 스냅숏이다). 기록은 연결한 모든 파일을 v2로
        // 식별하고, 기록하는 세션이 적용한 리로드는 판마다 교체 지점으로 남긴다(recording.hpp).
        // 프로그램 입력·태스크와 효과보다 먼저, 로더가 읽은 파일 전체를 기록과 대조한다.
        if (playback) salus::cli::check_replay_sources(*playback, files);
        std::string source_hash;
        if (command.fingerprint || command.expected) source_hash = salus::modules::digest(files);
        if (command.expected && command.expected->source != source_hash) {
            std::cerr << "salus: replay source has changed\n";
            return exit_usage;
        }
        auto options = command.options;
        if (command.record || playback) {
            std::optional<std::filesystem::path> keep;
            if (command.keep_sources) keep = *command.keep_sources;
            return salus::cli::recorded_run(program, files, command.record, playback, command.input_file,
                                     command.embed_input, command.action != Action::RunAst, command.action == Action::Debug,
                                     command.editor, command.hits ? &std::cerr : nullptr, options, keep, sources_from,
                                     command.resumed_notice, command.authenticate_sources, command.safety_class,
                                     command.pseudonymize_phi);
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
            const bool allow_precise_io = debug && options.precise && !command.record;
            auto module = salus::cli::lower_linked(program, files, debug, command.safety_class, allow_precise_io);
            if (module.live_io && debug && !allow_precise_io)
                throw salus::Diagnostic{module.functions.at(module.entry).pos, "E_RUNTIME",
                    "binary I/O is unavailable in debugging (salus debug runs pure Salus under MIR replay; "
                    "use runMode: \"native\" with noDebug: true, `salus run --engine native`, or `salus build` "
                    "for live I/O and C FFI)"};
            if (module.live_io && (command.explore || choices))
                throw salus::Diagnostic{module.functions.at(module.entry).pos, "E_RUNTIME",
                    "binary I/O is unavailable in schedule exploration"};
            if (options.task_trace || choices) module.tasks = true;
            return module;
        };
        // 빌드한 실행 파일이 --record로 스스로 실행을 기록하게 하는 틀이다. build와 emit-llvm은 같은 진입점을 내므로
        // emit-llvm 출력을 libsalus_rt.a와 직접 링크한 실행 파일도 기록한다. emit-llvm --no-salus-runtime만 틀 없이
        // Salus 런타임을 부르지 않는 진입점을 낸다(런타임이 필요한 프로그램은 거부한다).
        auto recording = [&](const salus::mir::Module& module) {
            return salus::mir::NativeRecording{
                module.live_io ? std::string{} : salus::cli::native_template(files, options, module.entry_kind()),
                command.no_runtime};
        };
        if (command.explore) {
            if (command.action == Action::RunAst) {
                const auto analysis = salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
                salus::detail::check_ast_program_supported(analysis);
                if (analysis.live_io)
                    throw salus::Diagnostic{analysis.main->pos, "E_RUNTIME", "binary I/O is unavailable in schedule exploration"};
                return explore_schedules(files, command, input, fingerprint, [&](const auto& opts, auto& sink) {
                    return salus::detail::execute_checked(analysis, sink, sink, opts);
                });
            }
            (void)salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
            const auto module = lower(false);
            return explore_schedules(files, command, input, fingerprint, [&](const auto& opts, auto& sink) {
                return salus::mir::run(module, sink, sink, command.hits ? &std::cerr : nullptr, opts);
            });
        }
        salus::EntryOutcome outcome;
        switch (command.action) {
        case Action::Check:
        case Action::CheckLibrary: {
            if (diagnostics.empty()) {
                // 가져온 모듈의 #[test]는 시작 소스가 main을 생략할 근거가 되지 않는다.
                const bool require_main = command.action == Action::Check &&
                    std::ranges::none_of(program.functions, [](const salus::Function& fn) {
                        return fn.is_test && fn.pos.file == 0;
                    });
                std::optional<salus::detail::Analysis> checked_analysis;
                if (command.max_errors == 1 && !command.doc_omissions) {
                    checked_analysis = salus::detail::analyze(program, require_main, nullptr, nullptr, nullptr,
                                                              command.safety_class);
                } else {
                    salus::detail::collect_diagnostics(program, require_main, command.max_errors,
                                                       diagnostics, command.doc_omissions, command.safety_class);
                    if (diagnostics.empty() && !command.doc_omissions) {
                        checked_analysis = salus::detail::analyze(program, require_main, nullptr, nullptr, nullptr,
                                                                  command.safety_class);
                    }
                }
                if (diagnostics.empty() && !checked_analysis) {
                    salus::detail::enforce_safety_class(program, nullptr, nullptr, command.safety_class);
                }
            }
            for (const auto& diagnostic : diagnostics) report(salus::modules::path_of(files, diagnostic, path), diagnostic);
            return diagnostics.empty() ? exit_ok : exit_diagnosed;
        }
        case Action::RunAst: {
            const auto analysis = salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
            outcome = salus::detail::execute_checked(analysis, std::cout, std::cerr, options);
            break;
        }
        case Action::RunMir: {
            (void)salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
            outcome = salus::mir::run(lower(false), std::cout, std::cerr,
                                      command.hits ? &std::cerr : nullptr, options);
            break;
        }
        case Action::RunNative: {
            (void)salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
            const auto module = lower(false);
            try {
                return salus::mir::run_native_exec(module, path, driver, command.hits, options,
                                                   command.program_args, command.input_file, command.backend);
            } catch (const std::exception& e) {
                std::cerr << "salus: " << e.what() << '\n';
                return exit_usage;
            }
        }
        case Action::Debug: {
            (void)salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
            // 로더가 읽고 검사한 파일 묶음 그대로 디버깅한다. 시작 소스만 다시 파싱하지 않는다.
            salus::mir::debug(lower(true), program, files, command.editor, std::cout, std::cerr,
                              command.hits ? &std::cerr : nullptr, options, &outcome);
            break;
        }
        case Action::EmitLlvm: {
            if (command.release_build &&
                (command.hits || command.sanitize_native || options.result_trace != nullptr || options.task_trace != nullptr)) {
                std::cerr << "salus: --release cannot be combined with --trace-mir, --trace-result, --trace-tasks, or --sanitize-native\n";
                return exit_usage;
            }
            (void)salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
            const auto module = lower(false);
            const auto recordable = recording(module);
            try {
                salus::mir::emit_llvm(module, path, std::cout, command.release_build ? false : command.hits, options,
                                      command.sanitize_native, &recordable,
                                      command.target_triple, command.release_build, command.anti_attach);
            } catch (const salus::mir::NoSalusRuntime& refused) {
                std::cerr << "salus: " << refused.what() << '\n';
                return exit_usage;
            }
            break;
        }
        case Action::Build: {
            const auto analysis = salus::detail::analyze(program, true, nullptr, nullptr, nullptr, command.safety_class);
            const auto module = lower(false);
            const auto recordable = recording(module);
            try {
                salus::mir::build_native(module, path, command.output, driver, command.hits, options,
                                         command.sanitize_native, &recordable, command.release_build,
                                         command.target_triple, command.sysroot, command.link_flags,
                                         command.backend, {}, command.anti_attach);
            } catch (const std::exception& e) {
                std::cerr << "salus: " << e.what() << '\n';
                return exit_usage;
            }
            if (!command.no_report && command.report_dir) {
                salus::cli::BuildReportRequest req{
                    *command.report_dir,
                    command.report_format,
                    command.raw_target_arg.empty() ? path : command.raw_target_arg,
                    command.manifest_path,
                    command.manifest,
                    path,
                    command.output,
                    files,
                    program,
                    analysis,
                    module,
                    command.backend,
                    command.backend_cli_set,
                    command.release_build,
                    command.target_triple,
                    command.safety_class,
                    command.evidence_files,
                    command.verify_reproducible,
                    driver,
                };
                salus::cli::BuildReportOutcome rep_out;
                std::string rep_err;
                if (!salus::cli::emit_build_report(req, rep_out, rep_err)) {
                    std::cerr << "salus: " << rep_err << '\n';
                    return exit_usage;
                }
                if (command.strict_report) {
                    if (rep_out.trace_status != 0) {
                        std::cerr << "salus: build report traceability check failed under --strict-report\n";
                        return exit_diagnosed;
                    }
                    if (command.verify_reproducible && !rep_out.reproducible) {
                        std::cerr << "salus: build reproducibility verification failed under --strict-report\n";
                        return exit_diagnosed;
                    }
                }
            }
            break;
        }
        }
        std::cout.flush();
        return outcome.status();
    } catch (const salus::replay::RecordError& error) {
        std::cerr << "salus: " << error.what() << '\n';
        return exit_usage;
    } catch (const salus::coop::ScheduleMismatch& mismatch) {
        std::cerr << "salus: " << mismatch.what() << '\n';
        return exit_usage;
    } catch (const salus::project::LoadError& error) {
        std::cout.flush();
        report(error.file, error.diagnostic);
        return error.status;
    } catch (const salus::Diagnostic& diagnostic) {
        std::cout.flush(); // 런타임 오류 전에 출력된 내용은 오류보다 앞에 남는다.
        report(salus::modules::path_of(files, diagnostic, path), diagnostic);
    } catch (const salus::mir::VerificationFailure& failure) {
        std::cout.flush();
        const auto& resolved = (failure.error.pos.file < files.size()) ? files[failure.error.pos.file].path : path;
        std::cerr << salus::mir::format_verification_failure(failure, resolved) << '\n';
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
    if (!salus::project::is_manifest(path)) return path;
    const auto manifest = salus::project::load(path);
    const auto lock_path = std::filesystem::path(path).parent_path() / "salus.lock";
    std::error_code ec;
    if (std::filesystem::exists(lock_path, ec) && !ec) {
        salus::project::verify_lockfile(lock_path.string());
    }
    return manifest.entry;
}

int inspect_source(int argc, char** argv) {
    constexpr std::string_view expected = "expected inspect [--project FILE.salproj] (FILE | --stdin [NAME])";
    int i = 2;
    const char* manifest = nullptr;
    if (i < argc && std::string_view(argv[i]) == "--project") {
        if (i + 2 >= argc) return usage_error(expected);
        manifest = argv[i + 1];
        i += 2;
    }
    if (i == argc) return usage_error(expected);
    const bool from_stdin = std::string_view(argv[i]) == "--stdin";
    if (from_stdin) ++i;
    if (i + 1 < argc || (i < argc && std::string_view(argv[i]).starts_with("--")))
        return usage_error(expected);
    std::optional<std::filesystem::path> root;
    if (manifest) {
        if (!salus::project::is_manifest(manifest)) return usage_error("--project expects a .salproj file");
        root = salus::project::module_root(salus::project::load(manifest));
    }
    const std::string path = i == argc ? "" : from_stdin ? argv[i] : entry_file(argv[i]);
    const std::filesystem::path named(path);
    if (!root && (!from_stdin || named.has_parent_path())) root = named.parent_path();
    const auto source = from_stdin ? salus::read_bytes(std::cin) : salus::cli::read_file(path);
    if (!source) return usage_error("cannot read document to inspect");
    salus::navigation::inspect(*source, std::cout, root);
    return std::cout ? exit_ok : exit_usage;
}

// 프로젝트 검증은 시작 소스 검사, 지정된 요구사항 목록 대조, 테스트 순으로 진행한다. 앞 단계 실패 시 그 종료 코드를 그대로 돌려준다.
int project_command(const std::string& path, const char* driver, bool verify,
                    const std::optional<std::string>& requirements_override = std::nullopt,
                    const std::vector<std::string>& evidence_files = {},
                    const std::optional<std::string>& cli_report_dir = std::nullopt,
                    const std::optional<std::string>& cli_report_format = std::nullopt,
                    bool no_report = false,
                    const std::optional<std::string>& binary_path = std::nullopt,
                    bool verify_reproducible = false) {
    if (!salus::project::is_manifest(path)) return usage_error("expected a .salproj file");
    const auto project = salus::project::load(path);
    if (!verify) {
        using salus::editor::json_quoted;
        std::cout << "{\"salusProject\":1,\"entry\":" << json_quoted(project.entry)
                  << ",\"checks\":" << json_quoted(project.checks) << ",\"requirements\":"
                  << (project.requirements ? json_quoted(*project.requirements) : "null");
        if (project.runtime_backend) std::cout << ",\"runtimeBackend\":" << json_quoted(*project.runtime_backend);
        if (project.kcenon_adapters) std::cout << ",\"kcenonAdapters\":" << json_quoted(*project.kcenon_adapters);
        if (project.report) std::cout << ",\"report\":" << json_quoted(*project.report);
        if (project.report_format) std::cout << ",\"reportFormat\":" << json_quoted(*project.report_format);
        std::cout << "}\n";
        return std::cout ? exit_ok : exit_usage;
    }

    const std::optional<std::string> effective_report =
        no_report ? std::nullopt : (cli_report_dir ? cli_report_dir : project.report);
    const std::string effective_format =
        cli_report_format ? *cli_report_format : project.report_format.value_or("both");
    if (binary_path && !effective_report)
        return usage_error("--binary requires --report DIR or a .salproj with report");
    if (verify_reproducible && (!effective_report || !binary_path))
        return usage_error("--verify-reproducible requires --report DIR and --binary BIN");

    const auto reqs = requirements_override ? requirements_override : project.requirements;
    if (!effective_report) {
        const int checked = compile_file(project.entry, Command{}, driver);
        if (checked != exit_ok) return checked;
        if (reqs || !evidence_files.empty()) {
            const int traced =
                salus::cli::trace_sources(project.checks, reqs, false, salus::project::module_root(project), evidence_files);
            if (traced != exit_ok) return traced;
        }
        return salus::cli::project_tests(project.checks, driver, salus::project::module_root(project));
    }

    const auto entry_source = salus::cli::read_file(project.entry);
    if (!entry_source) {
        std::cerr << "salus: cannot read '" << project.entry << "'\n";
        return exit_usage;
    }
    std::vector<salus::modules::File> entry_files{{project.entry, *entry_source, {}}};
    salus::Program entry_program;
    salus::detail::Analysis entry_analysis;
    try {
        entry_program = salus::parse(*entry_source);
        const std::filesystem::path named(project.entry);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(entry_program, root, entry_files);
        const bool require_main = std::ranges::none_of(entry_program.functions, [](const salus::Function& fn) {
            return fn.is_test && fn.pos.file == 0;
        });
        entry_analysis = salus::detail::analyze(entry_program, require_main, nullptr, nullptr, nullptr, std::nullopt);
    } catch (const salus::Diagnostic& diagnostic) {
        report(salus::modules::path_of(entry_files, diagnostic, project.entry), diagnostic);
        return exit_diagnosed;
    }

    std::optional<salus::mir::Module> entry_mir;
    try {
        auto mod = salus::mir::lower(entry_program, entry_analysis, false, false, std::nullopt);
        if (entry_files.size() > 1) {
            for (const auto& file : entry_files) mod.sources.push_back(file.path);
        }
        entry_mir = std::move(mod);
    } catch (const salus::Diagnostic& diagnostic) {
        report(salus::modules::path_of(entry_files, diagnostic, project.entry), diagnostic);
        return exit_diagnosed;
    } catch (salus::mir::VerificationFailure& failure) {
        if (failure.sources.empty()) {
            for (const auto& file : entry_files) failure.sources.push_back(file.path);
            if (failure.sources.empty()) failure.sources.push_back(project.entry);
        }
        throw;
    } catch (const std::exception& error) {
        std::cerr << "salus: " << error.what() << '\n';
        return exit_usage;
    }

    std::error_code norm_ec;
    auto canon_manifest = std::filesystem::weakly_canonical(std::filesystem::path(path), norm_ec);
    if (norm_ec || canon_manifest.empty()) {
        canon_manifest = std::filesystem::absolute(std::filesystem::path(path), norm_ec);
    }
    const salus::cli::ReportPathNormalizer report_norm(canon_manifest.parent_path(), driver);
    const auto format_report_path = [&](const std::string& raw) { return report_norm.normalize(raw); };

    const bool trace_configured = reqs.has_value() || !evidence_files.empty();
    const salus::cli::TraceReport trace_rep = salus::cli::collect_trace_report(
        project.checks, reqs, salus::project::module_root(project), evidence_files, trace_configured, trace_configured,
        format_report_path);
    const salus::cli::ProjectTestReport test_rep =
        salus::cli::run_project_tests_report(project.checks, driver, salus::project::module_root(project), true,
                                             format_report_path);

    salus::cli::VerifyReportRequest vreq{
        *effective_report,
        effective_format,
        path,
        project,
        reqs,
        evidence_files,
        binary_path,
        verify_reproducible,
        exit_ok,
        entry_files,
        entry_program,
        entry_analysis,
        entry_mir,
        trace_rep,
        test_rep,
        project.runtime_backend.value_or("standalone"),
        driver,
    };
    salus::cli::VerifyReportOutcome vout;
    std::string verr;
    if (!salus::cli::emit_verify_report(vreq, vout, verr)) {
        std::cerr << "salus: " << verr << '\n';
        return exit_usage;
    }
    if (trace_rep.status != exit_ok) return trace_rep.status;
    if (test_rep.exit_code != exit_ok) return test_rep.exit_code;
    if (verify_reproducible && binary_path && !vout.reproducible) {
        std::cerr << "salus: binary does not match a fresh host --release build\n";
        return exit_diagnosed;
    }
    return exit_ok;
}

int replay_body(int argc, char** argv, salus::cli::ResumedRecordNotice& notice) {
    if (argc < 3) return usage_error("replay requires a recording");
    Command settings;
    std::optional<std::string> source_file, engine, sources_from;
    std::optional<std::string_view> protocol;
    bool debug = false, info = false, summary = false, require_auth = false;
    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--info" && !info) info = true;
        else if (arg == "--summary" && !summary) summary = true;
        else if (arg == "--debug-sources" && !protocol && i + 1 < argc) protocol = argv[++i];
        else if (arg == "--source" && !source_file && i + 1 < argc) source_file = argv[++i];
        else if (arg == "--sources-from" && !sources_from && i + 1 < argc) sources_from = argv[++i];
        else if (arg == "--input" && !settings.input_file && i + 1 < argc) settings.input_file = argv[++i];
        else if (arg == "--engine" && !engine && i + 1 < argc) engine = argv[++i];
        else if (arg == "--debug" && !debug) debug = true;
        else if (arg == "--precise" && !settings.options.precise) settings.options.precise = true;
        else if (arg == "--editor" && !settings.editor) settings.editor = true;
        else if (arg == "--trace-result" && !settings.options.result_trace) settings.options.result_trace = &std::cerr;
        else if (arg == "--trace-tasks" && !settings.options.task_trace) settings.options.task_trace = &std::cerr;
        else if (arg == "--trace-mir" && !settings.hits) settings.hits = true;
        else if (arg == "--record" && !settings.record && i + 1 < argc) settings.record = argv[++i];
        else if (arg == "--keep-sources" && !settings.keep_sources && i + 1 < argc) settings.keep_sources = argv[++i];
        else if (arg == "--authenticate-sources" && !settings.authenticate_sources) settings.authenticate_sources = true;
        else if (arg == "--require-source-auth" && !require_auth) require_auth = true;
        else return usage_error("invalid or repeated replay option");
    }
    // --info는 단독으로(이전 판과 같은 출력), 또는 --debug-sources N 하나와만 쓴다. 다른 옵션과 섞으면 이전 판과 같이 거부한다.
    // --summary는 협상 질의(--info --debug-sources 1)에만 붙인다. 그 질의를 이해하는 클라이언트가 묻는 크기가 유계인 판별
    // 요약이다. 이 옵션을 모르는 이전 CLI는 옵션 문법만으로 invalid or repeated replay option(종료 코드 2)을 낸다.
    if (protocol && !info) return usage_error("--debug-sources requires --info");
    if (summary && !protocol) return usage_error("--summary requires --info --debug-sources 1");
    if (info && argc != 4 + (protocol ? 2 : 0) + (summary ? 1 : 0)) return usage_error("invalid or repeated replay option");
    if (protocol && *protocol != "1") return usage_error("unsupported --debug-sources protocol (this salus supports 1)");
    if (engine && (*engine != "ast" && *engine != "mir")) return usage_error("expected --engine ast or mir");
    if (settings.hits && engine == "ast") return usage_error("--trace-mir requires a MIR backend");
    if (settings.options.precise && engine == "ast") return usage_error("--precise requires the MIR execution engine");
    if (debug && engine) return usage_error("--debug selects the MIR debugger");
    // 끝난 자리에서 이어 간 세션을 새 기록으로 남긴다. 디버거 재생에서만 이어 갈 수 있으므로 --debug가 필요하고, 기록의 종류는
    // 읽은 뒤에 본다(아래). 어느 쪽이든 소스·입력을 읽기 전에 거부한다.
    static constexpr const char* record_resumed =
        "replay --record requires --debug and an interrupted recording that records where it ended";
    if (settings.record && !debug) return usage_error(record_resumed);
    if (settings.keep_sources && !settings.record) return usage_error("--keep-sources requires --record");
    if (settings.authenticate_sources && !settings.keep_sources)
        return usage_error("--authenticate-sources requires --keep-sources");
    if (require_auth && !sources_from) return usage_error("--require-source-auth requires --sources-from");
    if (settings.editor && (!debug || !salus::mir::editor_channels_open()))
        return usage_error("--editor requires --debug and editor descriptors 3 and 4");
    try {
        auto r = salus::replay::load_recording(argv[2]);
        if (info) {
            // 경로·모듈 이름·해시와 입력 원문은 내보내지 않는다. 소스나 입력 파일이 없어도 같은 결과다.
            const char* input = r.embedded_input ? "embedded" : r.input_size ? "external" : "empty";
            // 빌드한 실행 파일이 남긴 기록의 엔진은 native다. 네이티브 기록을 도입하기 전의 CLI는 그 기록을 읽지 않는다.
            std::cout << "{\"version\":" << r.version() << ",\"engine\":\"" << (r.native ? "native" : r.mir ? "mir" : "ast")
                      << "\",\"input\":\"" << input << "\",\"events\":" << r.events.size();
            // v2는 연결한 파일 수와 디버거 재생 여부를 알린다. v1의 필드는 이전 판과 같다.
            // 협상하지 않은 --info는 이전 클라이언트를 위해 debugger:false를 바이트 그대로 유지한다. 그 클라이언트는 v2를
            // 디버거 없이 재생하며, true를 보면 기록을 열지 않는다. 소스 목록 판 1을 이해한다고 밝힌 클라이언트
            // (--debug-sources 1)에만 replay --debug로 열 수 있음을 true로 알린다. 끝나기 전에 멈춘 디버그 세션이나 함수
            // 본문을 바꾼 디버그 세션의 기록은 어느 질의에서도 false이고, 아래의 replayable:false·interrupted·reloads가 붙는다.
            if (r.version() == 2)
                std::cout << ",\"sources\":" << r.sources.size() << ",\"debugger\":"
                          << (protocol && r.replayable() ? "true" : "false");
            if (!r.replayable() && summary) {
                // 요약은 교체 지점 목록 대신 그 수만 쓴다. 나머지는 협상 질의와 바이트가 같으므로, 재생할 수 있는 기록의
                // 요약은 --info --debug-sources 1과 같다. 판독기가 교체 지점을 모두 검사한 뒤이므로 수만으로 판별한다.
                std::cout << ",\"replayable\":false,\"interrupted\":" << (r.interrupted ? "true" : "false")
                          << ",\"reloadCount\":" << r.reloads.size();
            } else if (!r.replayable()) {
                std::cout << ",\"replayable\":false,\"interrupted\":" << (r.interrupted ? "true" : "false")
                          << ",\"reloads\":[";
                for (std::size_t i = 0; i < r.reloads.size(); ++i) {
                    const auto& m = r.reloads[i];
                    if (i) std::cout << ',';
                    std::cout << "{\"task\":\"" << m.task << "\",\"revision\":" << m.revision;
                    // v2(여러 판 기록)는 정지 지점의 파일 번호와, 이 리로드가 바로 앞 판에서 바이트를 바꾼 파일 번호를 더한다.
                    // 파일 번호만 내보내며 경로·모듈 이름·해시는 내보내지 않는다. v1 교체 지점의 필드는 이전 판과 같다.
                    if (r.version() == 2) std::cout << ",\"source\":" << m.position.file;
                    std::cout << ",\"line\":" << m.position.line << ",\"column\":" << m.position.column;
                    if (r.version() == 2) {
                        std::cout << ",\"changed\":[";
                        bool first = true;
                        for (std::size_t file = 0; file < m.digests.size(); ++file) {
                            const auto& before = i ? r.reloads[i - 1].digests[file] : r.sources[file].digest;
                            if (m.digests[file] == before) continue;
                            std::cout << (first ? "" : ",") << file;
                            first = false;
                        }
                        std::cout << ']';
                    }
                    // 순번을 담은 기록(이 판 이후)은 그 정지의 실행 순번을 더한다. 태스크와 같이 u64이므로 10진 문자열이다.
                    if (r.sequenced) std::cout << ",\"sequence\":\"" << m.sequence << '"';
                    std::cout << '}';
                }
                std::cout << ']';
            }
            // 순번을 담은 여러 판 기록은 세 질의 모두 끝에 replay --sources-from으로 재생할 수 있는지를 더한다(중단 기록은
            // false). replayable:false는 "추가 원문 없이 재생할 수 있음"의 뜻 그대로다. 순번 없는 기록의 출력은 이전 판과 같다.
            if (r.sequenced) std::cout << ",\"sourcesFrom\":" << (r.revision_replayable() ? "true" : "false");
            // 끝난 자리를 담은 중단 기록(이 판 이후)은 세 질의 모두 끝에 그 자리를 더한다. 그 자리까지 재생할 수 있다는 뜻이다.
            // 종류, 태스크·순번(u64이므로 10진 문자열), 프레임 리비전과 파일 번호·행·열이다. 첫 go 전이면 나머지가 0이다.
            if (r.end) {
                static constexpr const char* kinds[] = {"start", "site", "panic", "data", "input"};
                const auto& e = *r.end;
                std::cout << ",\"end\":{\"kind\":\"" << kinds[static_cast<unsigned>(e.kind)] << "\",\"task\":\"" << e.task
                          << "\",\"revision\":" << e.revision << ",\"source\":" << e.position.file
                          << ",\"line\":" << e.position.line << ",\"column\":" << e.position.column
                          << ",\"sequence\":\"" << e.sequence << "\"}";
            }
            if (!r.input_boundaries.empty()) std::cout << ",\"inputBoundaries\":" << r.input_boundaries.size();
            if (r.source_store_id) std::cout << ",\"authenticatedSources\":true";
            if (r.main_result) std::cout << ",\"mainResult\":\"" << (*r.main_result ? "ok" : "err") << '"';
            std::cout << "}\n";
            return exit_ok;
        }
        // 끝난 자리를 담지 않은 중단 기록(이전 판이 썼다. v1은 이 판부터 담는다)은 이 판으로 다시 기록하면 재생할 수 있다고 알린다.
        if (r.interrupted && !r.end)
            throw salus::replay::RecordError(
                "this interrupted recording was saved by an earlier salus and does not record where its session ended; "
                "record the session again with this salus to replay it up to that point");
        // 순번 없는 단일 소스(v1)의 여러 판 기록(이전 판이 썼다)도 다시 기록하라고 알린다. --sources-from과 상관없이 같은 문구이며
        // 연결한 프로그램의 순번 없는 기록에 --sources-from을 준 경우와 같다. 연결한 프로그램의 문구는 이전 판 그대로다.
        if (r.version() == 1 && !r.reloads.empty() && !r.sequenced)
            throw salus::replay::RecordError(
                "this recording does not number the stops of its reloads; record the session again with "
                "this salus to replay it with --sources-from");
        // 여러 판 기록은 판별 원문 저장소(--sources-from)로만 재생한다. 순번 없는(이전 판이 쓴) 여러 판 기록·v1의 중단 기록과
        // 교체 지점 기록은 --sources-from이 없으면 이전 판과 같은 문구로, 있으면 그 이유를 말하며 소스·입력을 읽기 전에 거부한다.
        // 끝난 자리를 담은 중단 기록은 그 자리까지 재생한다(교체 지점이 있으면 --sources-from과 함께).
        const bool ending = r.ended_replayable();
        if (settings.record && !ending) return usage_error(record_resumed);
        // 기록 종류와 옵션 조합을 승인했다. 이 뒤의 실패(소스·모듈·매니페스트·저장소·입력·키의 효과 전 확인, 끝난 자리 전의
        // 불일치)와 이어 가지 않은 끝은 새 기록을 남기지 않았다는 한 줄로 끝난다(replay_command).
        if (settings.record) {
            notice.armed = true;
            settings.resumed_notice = &notice;
        }
        if (r.source_store_id && !sources_from)
            throw salus::replay::RecordError("this recording requires its authenticated source store; use --sources-from DIR");
        if (!r.replayable() && !sources_from && !(ending && r.reloads.empty())) {
            throw salus::replay::RecordError(r.revision_replayable()
                ? "this session reloaded function bodies; replay it with --sources-from DIR holding the sources of "
                  "every revision (salus debug --keep-sources DIR saves them)"
                : "session was reloaded or interrupted; deterministic replay unavailable (use --info)");
        }
        std::optional<salus::replay::SourceReader> store;
        if (sources_from) {
            std::error_code error;
            const bool directory = std::filesystem::is_directory(*sources_from, error);
            const auto unsupported = [&] {
                throw salus::replay::RecordError(
                    r.interrupted && !ending ? "an interrupted recording cannot be replayed, even with --sources-from"
                    : !r.reloads.empty()
                        ? "this recording does not number the stops of its reloads; record the session again with "
                          "this salus to replay it with --sources-from"
                        : "--sources-from requires a recording of a linked debug session that reloaded function bodies");
            };
            if (!r.revision_replayable() &&
                (!r.reloads.empty() || (r.interrupted && !ending) || (!directory && !require_auth && !r.source_store_id)))
                unsupported();
            // 편집기 재생(--debug --editor)도 같은 효과 전 확인을 거친 뒤에야 ready를 쓴다. 기록한 판은 협상한
            // 클라이언트에게 판별 소스 표로 알린다(mir_debug.cpp).
            // 끝난 자리를 담은 여러 판 중단 기록은 중단 기록의 문구로 거부한다(아래의 --sources-from 없는 경우와 같다).
            if (engine == "ast" && !r.reloads.empty())
                throw salus::replay::RecordError(ending ? "an interrupted recording replays only with the MIR engine"
                                                        : "a reloaded recording replays only with the MIR engine");
            if (!directory)
                throw salus::replay::RecordError("--sources-from must name a directory");
            store.emplace(*sources_from, require_auth, r.source_store_id);
            if (!r.revision_replayable() && !store->authenticated()) unsupported();
        }
        // 중단 기록은 끝난 자리를 MIR 디버그 세션의 순번으로 담으므로 MIR로만 재생한다.
        if (ending && engine == "ast") throw salus::replay::RecordError("an interrupted recording replays only with the MIR engine");
        if (!r.input_boundaries.empty() && engine == "ast")
            throw salus::replay::RecordError("a recording with input boundaries replays only with the MIR engine");
        // 네이티브 기록은 같은 MIR을 해석하는 MIR 인터프리터로 기본 재생한다. --engine ast와 --debug도 받는다.
        const bool mir = engine ? *engine == "mir" : r.mir || r.native;
        if (settings.hits && !mir && !debug) return usage_error("--trace-mir requires a MIR backend; add --engine mir");
        settings.action = debug ? Action::Debug : mir ? Action::RunMir : Action::RunAst;
        // --source에 .salproj를 주면 그 프로젝트의 entry가 시작 소스이고 그 디렉터리가 모듈 뿌리다.
        const auto path = source_file ? entry_file(*source_file) : r.source_path;
        if (store) {
            const auto entry = salus::cli::revision_source(*store, 1, 0, r.entry_digest(), path);
            return compile(path, entry, settings, argv[0], &r, false, &*store);
        }
        const auto source = salus::cli::read_file(path);
        if (!source) throw salus::replay::RecordError("cannot read recorded source; use --source FILE");
        return compile(path, *source, settings, argv[0], &r);
    } catch (const salus::replay::RecordError& error) {
        std::cerr << "salus: " << error.what() << '\n';
        return exit_usage;
    }
}

// salus sources DIR --keep SESSION.salrec [--keep ...] [--prune]: 원문 저장소의 정리다. 남길 기록(--keep, 하나 이상)을 모두
// 읽고 그 기록들이 replay --sources-from으로 읽을 수 있는 해시(replay::needed_sources)를 모은 뒤, 저장소의 항목을 판정해
// 한 줄의 JSON으로 보고한다. 기본은 지우지 않는다. --prune이면 어느 기록에도 필요하지 않은 원문(보고의 "unneeded")만
// 지운다. 기록 하나라도 읽을 수 없거나 필요한 항목을 정할 수 없으면 저장소를 열기 전에 종료 코드 2로 끝난다(아무것도 지우지
// 않는다). 이 저장소가 만든 원문이 아닌 항목은 지우지 않고 "ignored"에 이유와 함께 적는다. 경로는 내보내지 않는다.
int sources_command(int argc, char** argv) {
    static constexpr const char* need =
        "sources requires a source store directory and at least one --keep SESSION.salrec";
    if (argc < 3 || std::string_view(argv[2]).starts_with("--")) return usage_error(need);
    std::vector<std::string> keep;
    bool prune = false, require_auth = false;
    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--keep" && i + 1 < argc) keep.emplace_back(argv[++i]);
        else if (arg == "--prune" && !prune) prune = true;
        else if (arg == "--require-source-auth" && !require_auth) require_auth = true;
        else return usage_error("invalid or repeated sources option");
    }
    if (keep.empty()) return usage_error(need);
    std::vector<std::vector<std::string>> needed;
    std::vector<salus::replay::RecordingFiles> protected_files;
    std::optional<std::string> expected_store;
    for (std::size_t i = 0; i < keep.size(); ++i) {
        const auto failed = [&](std::string_view why) {
            std::cerr << "salus: cannot determine the sources --keep recording " << i + 1 << " needs: " << why
                      << "; nothing was removed\n";
            return exit_usage;
        };
        try {
            salus::replay::RecordingFiles files{};
            const auto recording = salus::replay::load_recording(keep[i], &files);
            if (recording.source_store_id) {
                if (expected_store && expected_store != recording.source_store_id)
                    return failed("it belongs to a different authenticated source store");
                expected_store = recording.source_store_id;
            }
            auto hashes = salus::replay::needed_sources(recording);
            if (!hashes) return failed("it does not record the hashes of its reloaded revisions");
            needed.push_back(std::move(*hashes));
            protected_files.push_back(files);
        } catch (const std::exception& error) {
            return failed(error.what());
        }
    }
    try {
        const salus::replay::StoreDirectory store(argv[2], std::move(protected_files), prune, require_auth, expected_store);
        const auto entries = store.entries();
        std::set<std::string> stored, wanted, unavailable;
        for (const auto& entry : entries)
            if (entry.kind == salus::replay::StoreEntry::Kind::Source) stored.insert(entry.name);
        std::string out = "{\"recordings\":[";
        const auto list = [&](const auto& names) {
            out += '[';
            bool first = true;
            for (const auto& name : names) {
                if (!first) out += ',';
                salus::editor::json_string(out, name);
                first = false;
            }
            out += ']';
        };
        for (std::size_t i = 0; i < needed.size(); ++i) {
            std::vector<std::string> missing;
            for (const auto& hash : needed[i]) {
                if (wanted.insert(hash).second && !store.has_source(hash)) unavailable.insert(hash);
                if (unavailable.contains(hash)) missing.push_back(hash);
            }
            out += (i ? ",{\"needed\":" : "{\"needed\":") + std::to_string(needed[i].size()) + ",\"missing\":";
            list(missing);
            out += '}';
        }
        std::vector<std::string> unneeded;
        for (const auto& name : stored)
            if (!wanted.contains(name)) unneeded.push_back(name);
        out += "],\"stored\":" + std::to_string(stored.size()) + ",\"unneeded\":";
        list(unneeded);
        out += ",\"ignored\":[";
        static constexpr const char* reasons[] = {"source", "name", "link", "directory", "special", "content", "unreadable",
                                                  "kept-recording", "recording-key", "authentication-marker", "authentication"};
        bool first = true;
        for (const auto& entry : entries) {
            if (entry.kind == salus::replay::StoreEntry::Kind::Source) continue;
            // 이름이 출력할 수 있는 ASCII가 아니면 바이트를 16진으로 적는다(JSON 문자열이 원래 이름을 바꾸지 않게).
            const bool plain = std::ranges::all_of(entry.name, [](char c) { return c >= 0x20 && c < 0x7F; });
            out += first ? "{" : ",{";
            out += plain ? "\"name\":" : "\"nameHex\":";
            std::string hex;
            if (!plain)
                for (const char c : entry.name) {
                    hex += "0123456789abcdef"[static_cast<unsigned char>(c) >> 4];
                    hex += "0123456789abcdef"[static_cast<unsigned char>(c) & 15];
                }
            salus::editor::json_string(out, plain ? entry.name : hex);
            out += ",\"reason\":\"";
            out += reasons[static_cast<unsigned>(entry.kind)];
            out += "\"}";
            first = false;
        }
        out += ']';
        if (store.authenticated()) out += ",\"authenticated\":true";
        if (!prune) {
            std::cout << out << "}\n";
            return std::cout ? exit_ok : exit_usage;
        }
        // 지울 후보만 보고한 순서로 격리해 검증하고 지운다. 실패하면 그때까지 지운 것("removed")과 멈춘 항목("failed"),
        // 정리하지 못한 임시 이름이 있으면 그 이름("isolated")을 보고한 뒤 종료 코드 2다.
        std::vector<std::string> removed;
        std::optional<std::string> failed;
        std::string isolated;
        using Removal = salus::replay::StoreDirectory::Removal;
        auto removal = Removal::Removed;
        for (const auto& name : unneeded) {
            removal = store.remove(name, isolated);
            if (removal != Removal::Removed) {
                failed = name;
                break;
            }
            removed.push_back(name);
        }
        out += ",\"removed\":";
        list(removed);
        if (failed) {
            out += ",\"failed\":";
            salus::editor::json_string(out, *failed);
            if (!isolated.empty()) {
                out += ",\"isolated\":";
                salus::editor::json_string(out, isolated);
            }
        }
        std::cout << out << "}\n" << std::flush;
        if (failed) {
            std::cerr << "salus: cannot remove a source from the store";
            if (removal == Removal::Unsupported) std::cerr << ": exclusive rename is not supported";
            std::cerr << "; \"removed\" lists the sources removed before it\n";
            return exit_usage;
        }
        return std::cout ? exit_ok : exit_usage;
    } catch (const salus::replay::RecordError& error) {
        std::cerr << "salus: " << error.what() << '\n';
        return exit_usage;
    }
}

// replay 명령이다. replay --debug --record가 새 기록을 남기지 않고 끝나면 그 사실을 표준 오류의 마지막 줄로 알린다
// (cli_recording.hpp의 ResumedRecordNotice). 그 전에 나가는 예외(매니페스트 등)는 main의 바깥 처리와 같은 문구·종료 코드로
// 여기서 쓴 뒤 한 줄을 더한다. 알림을 켜지 않은 명령의 바이트와 종료 코드는 이전과 같다.
int replay_command(int argc, char** argv) {
    salus::cli::ResumedRecordNotice notice;
    int status = exit_usage;
    try {
        status = replay_body(argc, argv, notice);
    } catch (const salus::project::LoadError& error) {
        if (!notice.armed) throw;
        report(error.file, error.diagnostic);
        status = error.status;
    } catch (const std::exception& error) {
        if (!notice.armed) throw;
        std::cerr << "salus: " << error.what() << '\n';
        status = exit_usage;
    }
    if (notice.armed && !notice.settled)
        std::cerr << "salus: no recording was saved: the replay did not resume past the end of the interrupted "
                     "recording\n";
    return status;
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
    return out;
}

int audit_command(int argc, char** argv) {
    bool as_json = false;
    bool library = false;
    std::optional<char> safety_class;
    std::string cli_backend;
    int index = 2;
    while (index + 1 < argc) {
        const std::string_view flag = argv[index];
        if (flag == "--json" && !as_json) { as_json = true; ++index; }
        else if (flag == "--library" && !library) { library = true; ++index; }
        else if (flag == "--backend" && cli_backend.empty() && index + 2 < argc) {
            cli_backend = argv[index + 1];
            index += 2;
        } else if (flag.starts_with("--backend=") && cli_backend.empty()) {
            cli_backend = std::string(flag.substr(10));
            ++index;
        } else if (flag == "--safety-class" && !safety_class && index + 2 < argc) {
            const std::string_view cls = argv[index + 1];
            if (cls != "A" && cls != "B" && cls != "C")
                return usage_error("--safety-class expects A, B or C");
            safety_class = cls[0];
            index += 2;
        } else break;
    }
    if (index != argc - 1)
        return usage_error("expected audit [--json] [--library] [--backend standalone|kcenon] [--safety-class A|B|C] FILE");
    if (!cli_backend.empty() && cli_backend != "standalone" && cli_backend != "kcenon")
        return usage_error("--backend expects standalone or kcenon");

    const std::string raw_arg = argv[index];
    std::string runtime_backend = cli_backend.empty() ? "standalone" : cli_backend;
    if (cli_backend.empty() && salus::project::is_manifest(raw_arg)) {
        const auto manifest = salus::project::load(raw_arg);
        runtime_backend = manifest.runtime_backend.value_or("standalone");
    }
    if (runtime_backend != "standalone" && runtime_backend != "kcenon")
        return usage_error("unknown runtime backend '" + runtime_backend + "'");

    const std::string target = entry_file(raw_arg);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);
        const auto analysis = salus::detail::analyze(program, !library, nullptr, nullptr, nullptr, safety_class);
        const auto audit = salus::cli_sub::collect_audit(program, analysis, files, target, runtime_backend);

        if (as_json) {
            std::cout << salus::cli_sub::format_audit_json(audit);
        } else {
            std::cout << "runtime_backend: " << audit.runtime_backend << '\n';
            std::cout << "plaintext_allows: " << audit.allows.size() << '\n';
            for (const auto& a : audit.allows) {
                std::cout << "  " << a.file << ':' << a.line << ':' << a.column
                          << " fn=" << a.function << " risk=" << a.risk << " phi=" << a.phi;
                if (!a.reason.empty()) std::cout << " reason=" << json_escape(a.reason);
                std::cout << '\n';
            }
            std::cout << "unsafe_blocks: " << audit.unsafes.size() << '\n';
            for (const auto& u : audit.unsafes) {
                std::cout << "  " << u.file << ':' << u.line << ':' << u.column
                          << " fn=" << u.function << " safety=" << json_escape(u.rationale) << '\n';
            }
            std::cout << "extern_functions: " << audit.externs.size() << '\n';
            for (const auto& ex : audit.externs) {
                std::cout << "  " << ex.file << ':' << ex.line << ':' << ex.column
                          << " abi=" << ex.abi << " fn=" << ex.name << '\n';
            }
            std::cout << "live_io_capabilities: " << audit.live_ios.size() << '\n';
            for (const auto& l : audit.live_ios) {
                std::cout << "  " << l.file << ':' << l.line << ':' << l.column
                          << " fn=" << l.function << " call=" << l.call
                          << " op=" << l.op << " category=" << l.category
                          << " may_block=" << (l.may_block ? "true" : "false") << '\n';
            }
        }
        return exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

int lint_command(int argc, char** argv) {
    bool as_json = false;
    bool library = false;
    bool deny_warnings = false;
    bool include_stdlib = false;
    int index = 2;
    while (index + 1 < argc) {
        const std::string_view flag = argv[index];
        if (flag == "--json" && !as_json) { as_json = true; ++index; }
        else if (flag == "--library" && !library) { library = true; ++index; }
        else if (flag == "--deny-warnings" && !deny_warnings) { deny_warnings = true; ++index; }
        else if (flag == "--include-stdlib" && !include_stdlib) { include_stdlib = true; ++index; }
        else break;
    }
    if (index != argc - 1) return usage_error("expected lint [--json] [--library] [--deny-warnings] [--include-stdlib] FILE");
    const std::string target = entry_file(argv[index]);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);
        const auto analysis = salus::detail::analyze(program, !library);
        const std::filesystem::path base_dir =
            named.has_parent_path() ? named.parent_path() : std::filesystem::current_path();
        const salus::cli::ReportPathNormalizer path_norm(base_dir, argv[0]);
        auto is_imported_stdlib = [&](const salus::Position& pos) -> bool {
            if (include_stdlib || pos.file == 0 || pos.file >= files.size()) return false;
            const std::string& mod = files[pos.file].module;
            if (mod == "salus" || mod.rfind("salus.", 0) == 0) {
                return path_norm.is_stdlib(files[pos.file].path);
            }
            return false;
        };

        struct LintFinding {
            std::string file;
            int line;
            int column;
            std::string function;
            std::string code;
            std::string message;
            std::string fix;
        };
        std::vector<LintFinding> findings;
        auto file_of = [&](const salus::Position& pos) -> std::string {
            return pos.file < files.size() ? files[pos.file].path : target;
        };

        salus::cli_sub::AstWalkCallbacks lint_cb;
        lint_cb.on_expr = [&](const salus::Expr& e, const std::string& fn_name, bool, bool) {
            if (is_imported_stdlib(e.pos)) return;
            if (e.is_unsafe) {
                findings.push_back({file_of(e.pos), e.pos.line, e.pos.column, fn_name,
                                    "W_MED_UNSAFE_BLOCK",
                                    "unsafe block requires clinical safety review before release",
                                    "record review sign-off in release audit manifest"});
            }
            if (e.kind == salus::Expr::Kind::Binary && (e.text == "==" || e.text == "!=") && e.args.size() == 2) {
                const auto it0 = analysis.exprs.find(&e.args[0]);
                const auto it1 = analysis.exprs.find(&e.args[1]);
                const bool is_float =
                    (it0 != analysis.exprs.end() &&
                     (it0->second.type.kind == salus::detail::Kind::Number ||
                      it0->second.type.kind == salus::detail::Kind::Float32)) ||
                    (it1 != analysis.exprs.end() &&
                     (it1->second.type.kind == salus::detail::Kind::Number ||
                      it1->second.type.kind == salus::detail::Kind::Float32));
                if (is_float) {
                    findings.push_back({file_of(e.pos), e.pos.line, e.pos.column, fn_name,
                                        "W_MED_FLOAT_EQ",
                                        "direct floating-point equality comparison in clinical logic",
                                        "compare absolute difference against an explicit tolerance"});
                }
            }
            if (e.kind == salus::Expr::Kind::Call && (e.text == "io::println" || e.text == "log::info")) {
                for (const auto& arg : e.args) {
                    if (salus::cli_sub::expr_contains_method(arg, "reveal")) {
                        findings.push_back({file_of(e.pos), e.pos.line, e.pos.column, fn_name,
                                            "W_MED_PHI_REVEAL_TO_OUTPUT",
                                            "revealed PHI passed directly to console or operational log output",
                                            "pass Phi<T> with a display policy instead of logging revealed plaintext"});
                        break;
                    }
                }
            }
        };
        lint_cb.on_stmt = [&](const salus::Statement& st, const std::string& fn_name) {
            if (st.plaintext_allow) {
                const auto& a = *st.plaintext_allow;
                if (is_imported_stdlib(a.pos)) return;
                if (!a.has_reason || a.reason.find_first_not_of(" \t\r\n") == std::string::npos) {
                    findings.push_back({file_of(a.pos), a.pos.line, a.pos.column, fn_name,
                                        "W_MED_PLAINTEXT_NO_REASON",
                                        "#[allow(plaintext)] is missing a non-empty reason = \"...\" explanation",
                                        "add reason = \"...\" documenting network isolation and device constraint"});
                }
            }
        };
        salus::cli_sub::walk_program_ast(program, lint_cb);
        if (program.modules.size() > 1) {
            std::set<char> classes;
            for (const auto& mod : program.modules) {
                if (mod.document_fixture || mod.name == salus::standard_geometry_module) continue;
                classes.insert(mod.safety_class.value_or('A'));
            }
            if (classes.size() >= 2) {
                std::string list;
                for (const char cls : classes) {
                    if (!list.empty()) list += ", ";
                    list += "Class ";
                    list.push_back(cls);
                }
                const int line = program.safety_class_pos.line > 0 ? program.safety_class_pos.line : 1;
                const int col = program.safety_class_pos.column > 0 ? program.safety_class_pos.column : 1;
                findings.push_back({
                    file_of({line, col, 0}), line, col, "<module>",
                    "W_MED_MIXED_SAFETY_CLASS",
                    "program links modules of mixed IEC 62304 safety classes (" + list +
                        ") in a single process without runtime segregation [CL-13]",
                    "segregate safety classes across OS/process boundaries or align #![safety_class(...)] declarations"
                });
            }
        }

        if (as_json) {
            std::cout << "{\"warnings\":[";
            for (std::size_t i = 0; i < findings.size(); ++i) {
                const auto& w = findings[i];
                if (i) std::cout << ',';
                std::cout << "{\"file\":" << json_escape(w.file)
                          << ",\"line\":" << w.line
                          << ",\"column\":" << w.column
                          << ",\"function\":" << json_escape(w.function)
                          << ",\"code\":" << json_escape(w.code)
                          << ",\"message\":" << json_escape(w.message)
                          << ",\"fix\":" << json_escape(w.fix) << '}';
            }
            std::cout << "]}\n";
        } else {
            for (const auto& w : findings) {
                std::cout << w.file << ':' << w.line << ':' << w.column << ": [" << w.code << "] "
                          << w.message << " (fix: " << w.fix << ")\n";
            }
        }
        return (deny_warnings && !findings.empty()) ? exit_diagnosed : exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}


} // namespace

int main(int argc, char** argv) try {
    if (argc >= 1 && argv[0] && *argv[0]) salus::modules::set_compiler_path(argv[0]);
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
    if (argc >= 2 && std::string_view(argv[1]) == "project") {
        if (argc != 3) return usage_error("expected project or verify followed by a .salproj file");
        return project_command(argv[2], argv[0], false);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "verify") {
        std::optional<std::string> reqs, path, report_dir, report_format, binary_path;
        std::vector<std::string> evidence;
        bool has_flags = false;
        bool no_report = false;
        bool verify_reproducible = false;
        constexpr std::string_view verify_usage =
            "expected verify [--requirements IDS.txt] [--evidence FILE]... [--report DIR] "
            "[--report-format json|markdown|html|both|all] [--no-report] [--binary BIN] [--verify-reproducible] FILE.salproj";
        for (int i = 2; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--requirements") {
                has_flags = true;
                if (reqs || i + 1 >= argc || !argv[i + 1][0] || argv[i + 1][0] == '-')
                    return usage_error(verify_usage);
                reqs = argv[++i];
            } else if (arg == "--evidence") {
                has_flags = true;
                if (i + 1 >= argc || !argv[i + 1][0] || argv[i + 1][0] == '-')
                    return usage_error(verify_usage);
                evidence.emplace_back(argv[++i]);
            } else if (arg == "--report") {
                has_flags = true;
                if (report_dir || i + 1 >= argc || !argv[i + 1][0])
                    return usage_error(verify_usage);
                report_dir = argv[++i];
            } else if (arg.starts_with("--report=")) {
                has_flags = true;
                const std::string_view val = arg.substr(9);
                if (report_dir || val.empty()) return usage_error(verify_usage);
                report_dir = std::string(val);
            } else if (arg == "--report-format") {
                has_flags = true;
                if (report_format || i + 1 >= argc) return usage_error(verify_usage);
                const std::string_view fmt = argv[++i];
                if (!is_valid_report_format(fmt))
                    return usage_error("--report-format expects json, markdown, html, both or all");
                report_format = std::string(fmt);
            } else if (arg.starts_with("--report-format=")) {
                has_flags = true;
                const std::string_view fmt = arg.substr(16);
                if (report_format) return usage_error(verify_usage);
                if (!is_valid_report_format(fmt))
                    return usage_error("--report-format expects json, markdown, html, both or all");
                report_format = std::string(fmt);
            } else if (arg == "--no-report") {
                has_flags = true;
                if (no_report) return usage_error(verify_usage);
                no_report = true;
            } else if (arg == "--binary") {
                has_flags = true;
                if (binary_path || i + 1 >= argc || !argv[i + 1][0])
                    return usage_error(verify_usage);
                binary_path = argv[++i];
            } else if (arg.starts_with("--binary=")) {
                has_flags = true;
                const std::string_view val = arg.substr(9);
                if (binary_path || val.empty()) return usage_error(verify_usage);
                binary_path = std::string(val);
            } else if (arg == "--verify-reproducible") {
                has_flags = true;
                if (verify_reproducible) return usage_error(verify_usage);
                verify_reproducible = true;
            } else if (!arg.empty() && !arg.starts_with('-') && !path) {
                path = std::string(arg);
            } else {
                return usage_error(has_flags
                    ? verify_usage
                    : "expected project or verify followed by a .salproj file");
            }
        }
        if (no_report && report_dir)
            return usage_error("--no-report cannot be combined with --report");
        if (!path) {
            return usage_error(has_flags
                ? verify_usage
                : "expected project or verify followed by a .salproj file");
        }
        return project_command(*path, argv[0], true, reqs, evidence, report_dir, report_format, no_report, binary_path,
                               verify_reproducible);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "test") return salus::cli::test_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "trace") return salus::cli::trace_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "audit") return audit_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "lint") return lint_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "pkg") return salus::cli_sub::pkg_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "lsp") {
        if (argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--stdio")) {
            return salus::cli::run_lsp(std::cin, std::cout);
        }
        return usage_error("usage: salus lsp [--stdio]");
    }
    if (argc >= 2 && std::string_view(argv[1]) == "dap") return salus::cli::dap_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "bindgen") return salus::cli_sub::bindgen_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "sbom") return salus::cli_sub::sbom_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "provenance") return salus::cli_sub::provenance_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "verify-binary") return salus::cli_sub::verify_binary_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "seal") return salus::cli_sub::seal_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "unseal") return salus::cli_sub::unseal_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "coverage-matrix") return salus::cli_sub::coverage_matrix_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "evidence") return salus::cli_sub::evidence_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "units") return salus::cli_sub::units_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "doc") return salus::cli_sub::doc_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "replay") return replay_command(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "sources") return sources_command(argc, argv);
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
        if (arg == "-v" || arg == "--version") {
            std::cout << "salus " << kSalusVersion << '\n';
            return exit_ok;
        }
    }
    if (argc >= 2 && std::string_view(argv[1]) == "fmt") return format_source(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "new") return new_project(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "inspect") return inspect_source(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "check") {
        Command settings;
        int index = 2;
        bool limit_set = false;
        std::set<std::string> public_doc_modules;
        while (index + 1 < argc) {
            const std::string_view flag = argv[index];
            if (flag == "--library" && settings.action != Action::CheckLibrary) {
                settings.action = Action::CheckLibrary;
                ++index;
            } else if (flag == "--doc-omissions" && !settings.doc_omissions) {
                settings.doc_omissions = true;
                ++index;
            } else if (flag == "--project" && !settings.module_root && index + 2 < argc) {
                const std::string manifest = argv[index + 1];
                if (!salus::project::is_manifest(manifest)) return usage_error("--project expects a .salproj file");
                settings.module_root = salus::project::module_root(salus::project::load(manifest));
                index += 2;
            } else if (flag == "--doc-prelude" && !settings.doc_prelude && index + 2 < argc) {
                const std::string_view spec = argv[index + 1];
                const auto separator = spec.find('=');
                if (spec.substr(0, separator) == salus::standard_geometry_module)
                    return usage_error("--doc-prelude cannot replace the med.geometry standard module");
                if (separator == std::string_view::npos || !salus::is_library_import(spec.substr(0, separator)) ||
                    !spec.substr(separator + 1).ends_with(".sal"))
                    return usage_error("--doc-prelude expects a library module and source file as MODULE=FILE.sal");
                settings.doc_prelude = salus::modules::DocPrelude{std::string(spec.substr(0, separator)),
                                                                 std::string(spec.substr(separator + 1))};
                index += 2;
            } else if (flag == "--doc-module" && index + 2 < argc) {
                const std::string_view spec = argv[index + 1];
                const auto separator = spec.find('=');
                const auto module = spec.substr(0, separator);
                if (module == salus::standard_geometry_module)
                    return usage_error("--doc-module cannot replace the med.geometry standard module");
                if (separator == spec.npos || !valid_doc_module_name(module) ||
                    !spec.substr(separator + 1).ends_with(".sal"))
                    return usage_error("--doc-module expects a library module and source file as MODULE=FILE.sal");
                if (!settings.doc_modules.try_emplace(std::string(module), salus::DocModule{std::string(spec.substr(separator + 1))}).second)
                    return usage_error("duplicate --doc-module for `" + std::string(module) + "`");
                index += 2;
            } else if (flag == "--doc-public" && index + 2 < argc) {
                if (!public_doc_modules.emplace(argv[index + 1]).second)
                    return usage_error("duplicate --doc-public for `" + std::string(argv[index + 1]) + "`");
                index += 2;
            } else if (flag == "--max-errors" && !limit_set && index + 2 < argc) {
                const std::string_view number = argv[index + 1];
                const auto end = number.data() + number.size();
                const auto [last, error] = std::from_chars(number.data(), end, settings.max_errors);
                if (error != std::errc{} || last != end || settings.max_errors == 0)
                    return usage_error("--max-errors expects a positive unsigned integer");
                limit_set = true;
                index += 2;
            } else if (flag == "--safety-class" && !settings.safety_class && index + 2 < argc) {
                const std::string_view cls = argv[index + 1];
                if (cls != "A" && cls != "B" && cls != "C")
                    return usage_error("--safety-class expects A, B or C");
                settings.safety_class = cls[0];
                index += 2;
            } else {
                break;
            }
        }
        // 단독 위치 경로의 이름이 문자 그대로 "--stdin"일 수 있다.
        const bool from_stdin = index + 1 < argc && std::string_view(argv[index]) == "--stdin";
        if (from_stdin) ++index;
        if (index != argc - 1)
            return usage_error("expected check [--library] [--max-errors N] [--project FILE.salproj] FILE or --stdin NAME");
        if (settings.doc_prelude && settings.action != Action::CheckLibrary)
            return usage_error("--doc-prelude requires check --library");
        if ((!settings.doc_modules.empty() || !public_doc_modules.empty()) &&
            (settings.action != Action::CheckLibrary || !from_stdin))
            return usage_error("--doc-module and --doc-public require check --library --stdin");
        if (settings.doc_prelude && settings.doc_modules.contains(settings.doc_prelude->module))
            return usage_error("duplicate documentation module `" + settings.doc_prelude->module + "`");
        for (const auto& module : public_doc_modules) {
            const auto child = settings.doc_modules.find(module);
            const auto parent = module.rfind('.');
            if (child == settings.doc_modules.end() || parent == module.npos ||
                !settings.doc_modules.contains(std::string_view(module).substr(0, parent)))
                return usage_error("--doc-public requires --doc-module for `" + module + "` and its immediate parent");
            child->second.public_child = true;
        }
        if (settings.doc_omissions && (settings.action != Action::CheckLibrary || !from_stdin))
            return usage_error("--doc-omissions requires check --library --stdin");
        if (!from_stdin) {
            if (salus::project::is_manifest(argv[index])) settings.manifest = salus::project::load(argv[index]);
            return compile_file(entry_file(argv[index]), settings, argv[0]);
        }
        const auto source = salus::read_bytes(std::cin);
        if (!source) {
            std::cerr << "salus: cannot read standard input\n";
            return exit_usage;
        }
        return compile(argv[index], *source, settings, argv[0], nullptr, true);
    }
    if (argc < 3) return usage_error("expected a command and a source file");
    const std::string_view command = argv[1];
    Command settings;
    auto& options = settings.options;
    int option_end = argc;
    if (command == "run" || command == "emit-llvm" || command == "build" || command == "debug") {
        if (command == "run") {
            for (int j = 2; j < argc; ++j) {
                if (std::string_view(argv[j]) == "--") {
                    option_end = j;
                    if (option_end < 3) return usage_error("expected a source file before '--'");
                    std::vector<std::string> program_args;
                    for (int k = j + 1; k < argc; ++k) program_args.emplace_back(argv[k]);
                    settings.program_args = program_args;
                    salus::live_io::set_program_args(std::move(program_args));
                    break;
                }
            }
        }
        settings.action = command == "run"     ? Action::RunMir
                          : command == "build" ? Action::Build
                          : command == "debug" ? Action::Debug
                                               : Action::EmitLlvm;
        const bool native = command == "emit-llvm" || command == "build";
        bool schedule_set = false, engine_set = false;
        std::optional<std::string_view> protocol;
        for (int i = 2; i < option_end - 1; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--engine" && command == "run" && !engine_set && i + 1 < option_end - 1) {
                const std::string_view engine = argv[++i];
                if (engine != "ast" && engine != "mir" && engine != "native")
                    return usage_error("expected --engine ast, mir or native");
                settings.action = engine == "mir"      ? Action::RunMir
                                  : engine == "native" ? Action::RunNative
                                                       : Action::RunAst;
                engine_set = true;
            } else if (arg == "-o" && command == "build" && settings.output.empty() && i + 1 < option_end - 1) {
                settings.output = argv[++i];
            } else if (arg == "--sanitize-native" && native && !settings.sanitize_native) {
                settings.sanitize_native = true;
            } else if (arg == "--release" && native && !settings.release_build) {
                settings.release_build = true;
            } else if (arg == "--anti-attach" && native && !settings.anti_attach) {
                settings.anti_attach = true;
            } else if (arg == "--report" && command == "build" && !settings.report_dir && i + 1 < option_end - 1 && argv[i + 1][0]) {
                settings.report_dir = argv[++i];
            } else if (arg.starts_with("--report=") && command == "build" && !settings.report_dir && arg.size() > 9) {
                settings.report_dir = std::string(arg.substr(9));
            } else if (arg == "--report-format" && command == "build" && !settings.report_format_set && i + 1 < option_end - 1) {
                const std::string_view fmt = argv[++i];
                if (!is_valid_report_format(fmt))
                    return usage_error("--report-format expects json, markdown, html, both or all");
                settings.report_format = std::string(fmt);
                settings.report_format_set = true;
            } else if (arg.starts_with("--report-format=") && command == "build" && !settings.report_format_set) {
                const std::string_view fmt = arg.substr(16);
                if (!is_valid_report_format(fmt))
                    return usage_error("--report-format expects json, markdown, html, both or all");
                settings.report_format = std::string(fmt);
                settings.report_format_set = true;
            } else if (arg == "--no-report" && command == "build" && !settings.no_report) {
                settings.no_report = true;
            } else if (arg == "--evidence" && command == "build" && i + 1 < option_end - 1 && argv[i + 1][0]) {
                settings.evidence_files.emplace_back(argv[++i]);
            } else if (arg.starts_with("--evidence=") && command == "build" && arg.size() > 11) {
                settings.evidence_files.emplace_back(arg.substr(11));
            } else if (arg == "--verify-reproducible" && command == "build" && !settings.verify_reproducible) {
                settings.verify_reproducible = true;
            } else if (arg == "--strict-report" && command == "build" && !settings.strict_report) {
                settings.strict_report = true;
            } else if (arg == "--target" && native && settings.target_triple.empty() && i + 1 < option_end - 1) {
                settings.target_triple = argv[++i];
            } else if (arg == "--sysroot" && command == "build" && settings.sysroot.empty() && i + 1 < option_end - 1) {
                settings.sysroot = argv[++i];
            } else if (arg == "--link-lib" && command == "build" && i + 1 < option_end - 1) {
                settings.link_flags.push_back("-l" + std::string(argv[++i]));
            } else if (arg == "--link-arg" && command == "build" && i + 1 < option_end - 1) {
                settings.link_flags.emplace_back(argv[++i]);
            } else if (arg == "--backend" && command == "build" && !settings.backend_cli_set && i + 1 < option_end - 1) {
                const std::string_view b = argv[++i];
                if (b != "standalone" && b != "kcenon")
                    return usage_error("--backend expects standalone or kcenon");
                settings.backend.backend = std::string(b);
                settings.backend_cli_set = true;
            } else if (arg.starts_with("--backend=") && command == "build" && !settings.backend_cli_set) {
                const std::string_view b = arg.substr(10);
                if (b != "standalone" && b != "kcenon")
                    return usage_error("--backend expects standalone or kcenon");
                settings.backend.backend = std::string(b);
                settings.backend_cli_set = true;
            } else if (arg == "--kcenon-adapter" && command == "build" && i + 1 < option_end - 1) {
                const std::string_view adapter = argv[++i];
                if (adapter.find_first_not_of(", \t\r\n") == std::string_view::npos)
                    return usage_error("--kcenon-adapter expects at least one adapter name");
                settings.backend.kcenon_adapters.emplace_back(adapter);
                settings.kcenon_adapter_cli_set = true;
            } else if (arg.starts_with("--kcenon-adapter=") && command == "build") {
                const std::string_view adapter = arg.substr(17);
                if (adapter.find_first_not_of(", \t\r\n") == std::string_view::npos)
                    return usage_error("--kcenon-adapter expects at least one adapter name");
                settings.backend.kcenon_adapters.emplace_back(adapter);
                settings.kcenon_adapter_cli_set = true;
            } else if (arg == "--kcenon-prefix" && command == "build" && settings.backend.kcenon_prefix.empty() && i + 1 < option_end - 1) {
                const std::string_view dir = argv[++i];
                if (dir.empty()) return usage_error("--kcenon-prefix expects a directory path");
                settings.backend.kcenon_prefix = std::string(dir);
            } else if (arg.starts_with("--kcenon-prefix=") && command == "build" && settings.backend.kcenon_prefix.empty()) {
                const std::string_view dir = arg.substr(16);
                if (dir.empty()) return usage_error("--kcenon-prefix expects a directory path");
                settings.backend.kcenon_prefix = std::string(dir);
            } else if ((arg == "--kcenon-ref" || arg.starts_with("--kcenon-ref=") || arg == "--kcenon-release") && command == "build") {
                return usage_error("--kcenon-ref/--kcenon-release are no longer accepted by salus build; pre-build adapters with CMake and pass --kcenon-prefix DIR (or SALUS_KCENON_PREFIX)");
            } else if (arg == "--safety-class" && (command == "build" || command == "run" || command == "emit-llvm") && !settings.safety_class && i + 1 < option_end - 1) {
                const std::string_view cls = argv[++i];
                if (cls != "A" && cls != "B" && cls != "C")
                    return usage_error("--safety-class expects A, B or C");
                settings.safety_class = cls[0];
            } else if (arg == "--no-salus-runtime" && command == "emit-llvm" && !settings.no_runtime) {
                settings.no_runtime = true;
            } else if (arg == "--editor" && command == "debug" && !settings.editor) {
                settings.editor = true;
            } else if (arg == "--precise" && (command == "run" || command == "debug") && !options.precise) {
                options.precise = true;
            } else if (arg == "--show-strings" && command == "debug" && !options.debug_show_strings) {
                options.debug_show_strings = true;
            } else if ((arg == "--show-strings-reason" || arg.starts_with("--show-strings-reason=")) &&
                       command == "debug" && options.debug_show_strings_reason.empty()) {
                std::string_view raw_reason;
                if (arg == "--show-strings-reason") {
                    if (i + 1 >= option_end - 1) return usage_error("--show-strings-reason requires a non-empty reason");
                    raw_reason = argv[++i];
                } else {
                    raw_reason = arg.substr(22);
                }
                while (!raw_reason.empty() && (raw_reason.front() == ' ' || raw_reason.front() == '\t')) raw_reason.remove_prefix(1);
                while (!raw_reason.empty() && (raw_reason.back() == ' ' || raw_reason.back() == '\t')) raw_reason.remove_suffix(1);
                if (raw_reason.empty() || raw_reason.find_first_of("\r\n") != std::string_view::npos)
                    return usage_error("--show-strings-reason requires a non-empty single-line reason");
                options.debug_show_strings_reason = std::string(raw_reason);
            } else if (arg == "--record" && (command == "debug" || command == "run") && !settings.record && i + 1 < option_end - 1) {
                settings.record = argv[++i];
            } else if (arg == "--keep-sources" && command == "debug" && !settings.keep_sources && i + 1 < option_end - 1) {
                settings.keep_sources = argv[++i];
            } else if (arg == "--authenticate-sources" && command == "debug" && !settings.authenticate_sources) {
                settings.authenticate_sources = true;
            } else if (arg == "--embed-input" && (command == "debug" || command == "run") && !settings.embed_input) {
                settings.embed_input = true;
            } else if (arg == "--pseudonymize-phi" && (command == "debug" || command == "run") && !settings.pseudonymize_phi) {
                settings.pseudonymize_phi = true;
            } else if (arg == "--explore-schedules" && command == "run" && !settings.explore) {
                settings.explore = true;
            } else if (arg == "--fingerprint" && command == "run" && !settings.fingerprint) {
                settings.fingerprint = true;
            } else if (arg == "--debug-sources" && command == "run" && !protocol && i + 1 < option_end - 1) {
                protocol = argv[++i];
            } else if (arg == "--expect-replay" && !settings.expected && i + 1 < option_end - 1) {
                settings.expected = salus::replay::Fingerprint::parse(argv[++i]);
                if (!settings.expected) return usage_error("invalid replay fingerprint");
            } else if ((arg == "--max-schedules" || arg == "--schedule-depth") && command == "run" && i + 1 < option_end - 1) {
                auto& field = arg == "--max-schedules" ? settings.max_schedules : settings.schedule_depth;
                const std::string_view number = argv[++i];
                unsigned value = 0;
                const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
                if (field || error != std::errc{} || end != number.data() + number.size() ||
                    (arg == "--max-schedules" && !value)) return usage_error("invalid or repeated exploration bound");
                field = value;
            } else if (arg == "--schedule-path" && !settings.schedule_path && i + 1 < option_end - 1) {
                settings.schedule_path = salus::coop::parse_schedule_path(argv[++i]);
                if (!settings.schedule_path) return usage_error("invalid schedule path (expected v1 or v1.TASK/WIDTH...)");
            } else if (arg == "--input" && !native && !settings.input_file && i + 1 < option_end - 1) {
                settings.input_file = argv[++i];
            } else if (arg == "--trace-mir" && !settings.hits) {
                settings.hits = true;
            } else if (arg == "--trace-tasks" && !options.task_trace) {
                options.task_trace = &std::cerr;
            } else if (arg == "--trace-result" && !options.result_trace) {
                options.result_trace = &std::cerr;
            } else if (arg == "--schedule" && !schedule_set && i + 1 < option_end - 1) {
                const std::string_view order = argv[++i];
                if (!salus::select_schedule(order, options))
                    return usage_error("unknown scheduling order '" + std::string(order) + "'");
                schedule_set = true;
            } else {
                return usage_error("unknown, incomplete or repeated option '" + std::string(arg) + "'");
            }
        }
        if (settings.anti_attach && !settings.release_build)
            return usage_error("--anti-attach requires --release");
        if (settings.anti_attach && settings.no_runtime)
            return usage_error("--anti-attach cannot be combined with --no-salus-runtime");
        if (settings.record && (settings.explore || settings.schedule_path))
            return usage_error("--record requires an ordinary run with an optional named schedule");
        if (options.debug_show_strings && settings.record)
            return usage_error("--show-strings cannot be combined with --record");
        if (!options.debug_show_strings_reason.empty() && !options.debug_show_strings)
            return usage_error("--show-strings-reason requires --show-strings");
        if (settings.embed_input && !settings.record) return usage_error("--embed-input requires --record");
        if (settings.pseudonymize_phi && !settings.record) return usage_error("--pseudonymize-phi requires --record");
        if (settings.keep_sources && !settings.record) return usage_error("--keep-sources requires --record");
        if (settings.authenticate_sources && !settings.keep_sources)
            return usage_error("--authenticate-sources requires --keep-sources");
        if ((settings.explore && (schedule_set || settings.schedule_path)) || (schedule_set && settings.schedule_path))
            return usage_error("select one of --schedule, --schedule-path and --explore-schedules");
        if (!settings.explore && (settings.max_schedules || settings.schedule_depth))
            return usage_error("exploration bounds require --explore-schedules");
        if (settings.fingerprint && !settings.explore) return usage_error("--fingerprint requires --explore-schedules");
        // 탐색 보고서의 협상은 replay --info의 --debug-sources와 같은 판 번호를 쓰지만 문법은 따로다. 디버거로 열 수 있다는
        // 약속은 디버거가 고정할 지문과 함께여야 한다. AST·MIR 탐색은 같은 경로 토큰·결합 지문·보고서 형식을 쓰므로
        // 어느 엔진으로 탐색했든 MIR 디버거(salus debug --schedule-path ... --expect-replay ...)가 같은 경로를 재생한다.
        if (protocol && !settings.explore) return usage_error("--debug-sources requires --explore-schedules");
        if (protocol && !settings.fingerprint) return usage_error("--debug-sources requires --fingerprint");
        if (protocol && *protocol != "1") return usage_error("unsupported --debug-sources protocol (this salus supports 1)");
        settings.debug_sources = protocol.has_value();
        if (settings.expected && !settings.schedule_path) return usage_error("--expect-replay requires --schedule-path");
        if (settings.action == Action::RunAst && settings.hits) return usage_error("--trace-mir requires a MIR backend");
        if (options.precise && (settings.action == Action::RunAst || settings.action == Action::RunNative))
            return usage_error("--precise requires the MIR execution engine");
        if (settings.action == Action::RunNative && settings.explore)
            return usage_error("--explore-schedules requires ast or mir engine");
        if (settings.action == Action::RunNative && settings.record)
            return usage_error("--record requires ast or mir engine");
        if (settings.no_report && settings.report_dir)
            return usage_error("--no-report cannot be combined with --report");
        if (settings.editor && !salus::mir::editor_channels_open())
            return usage_error("debug --editor requires a readable descriptor 3 and a writable descriptor 4");
    } else {
        return usage_error("unknown command '" + std::string(command) + "'");
    }

    const std::string target_arg = argv[option_end - 1];
    settings.raw_target_arg = target_arg;
    if (salus::project::is_manifest(target_arg)) {
        const auto manifest = salus::project::load(target_arg);
        settings.manifest_path = target_arg;
        settings.manifest = manifest;
        if (command == "build" || settings.action == Action::RunNative) {
            if (!settings.backend_cli_set && manifest.runtime_backend)
                settings.backend.backend = *manifest.runtime_backend;
            if (settings.backend.kcenon_adapters.empty() && manifest.kcenon_adapters)
                settings.backend.kcenon_adapters.push_back(*manifest.kcenon_adapters);
            if (command == "build" && !settings.no_report) {
                if (!settings.report_dir && manifest.report)
                    settings.report_dir = *manifest.report;
                if (!settings.report_format_set && manifest.report_format)
                    settings.report_format = *manifest.report_format;
            }
        }
    }
    if (command == "build") {
        if (settings.kcenon_adapter_cli_set && settings.backend.backend != "kcenon")
            return usage_error("--kcenon-adapter cannot be combined with standalone backend (pass --backend kcenon or set runtime_backend \"kcenon\" in .salproj)");
        if (settings.verify_reproducible && (settings.no_report || !settings.report_dir))
            return usage_error("--verify-reproducible requires --report DIR or a .salproj with report");
        if (settings.strict_report && (settings.no_report || !settings.report_dir))
            return usage_error("--strict-report requires --report DIR or a .salproj with report");
        if (!settings.evidence_files.empty() && (settings.no_report || !settings.report_dir))
            return usage_error("--evidence on salus build requires --report DIR or a .salproj with report");
        std::error_code ec;
        if (!settings.output.empty()) {
            if (std::filesystem::is_directory(settings.output, ec) && !ec) {
                return usage_error("build output path '" + settings.output +
                                   "' is an existing directory; specify a file path with -o OUTPUT");
            }
        } else {
            std::string stem = std::filesystem::path(target_arg).stem().string();
            if (stem.empty() || stem == "." || stem == "..") stem = "a.out";
            const std::filesystem::path entry = entry_file(target_arg);
            const std::filesystem::path cand(stem);
            if (std::filesystem::is_directory(cand, ec) && !ec) {
                return usage_error("default build output path '" + stem +
                                   "' is an existing directory; specify -o OUTPUT");
            }
            if (cand == entry || (std::filesystem::exists(cand, ec) && std::filesystem::exists(entry, ec) &&
                                  std::filesystem::equivalent(cand, entry, ec))) {
                stem += ".out";
            }
            if (std::filesystem::is_directory(stem, ec) && !ec) {
                return usage_error("default build output path '" + stem +
                                   "' is an existing directory; specify -o OUTPUT");
            }
            settings.output = std::move(stem);
        }
    }
    return compile_file(entry_file(target_arg), settings, argv[0]);
} catch (const salus::project::LoadError& error) {
    report(error.file, error.diagnostic);
    return error.status;
} catch (const salus::mir::VerificationFailure& failure) {
    std::cout.flush();
    std::cerr << salus::mir::format_verification_failure(failure) << '\n';
    return exit_diagnosed;
} catch (const std::exception& error) {
    std::cerr << "salus: " << error.what() << '\n';
    return exit_usage;
}
