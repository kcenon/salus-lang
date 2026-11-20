#include "cli_test.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "editor_text.hpp"
#include "mir.hpp"
#include "project.hpp"

#include <algorithm>
#include <charconv>
#include <iostream>
#include <set>
#include <sstream>

namespace salus::cli {
namespace {
using editor::json_quoted;

struct Options {
    std::string engines = "ast";
    std::string target = ".";
    std::set<std::string> filters;
    std::optional<std::string> input;
    std::optional<std::string> verifies;
    bool list = false, json = false;
};

Options options(int argc, char** argv) {
    Options opts;
    bool engine_set = false, target_set = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--list" && !opts.list) opts.list = true;
        else if (arg == "--json" && !opts.json) opts.json = true;
        else if (arg == "--filter" && i + 1 < argc) {
            const std::string name = argv[++i];
            if (name.empty() || name.starts_with('-')) throw std::runtime_error("--filter needs an exact test name");
            opts.filters.insert(name);
        } else if (arg == "--verifies" && !opts.verifies && i + 1 < argc) {
            opts.verifies = argv[++i];
            if (!valid_trace_id(*opts.verifies)) throw std::runtime_error("--verifies needs an exact trace ID");
        } else if (arg == "--input" && !opts.input && i + 1 < argc) {
            opts.input = argv[++i];
        } else if ((arg.starts_with("--engines=") || (arg == "--engines" && i + 1 < argc)) && !engine_set) {
            opts.engines = arg == "--engines" ? argv[++i] : arg.substr(10);
            if (opts.engines != "ast" && opts.engines != "mir" && opts.engines != "native" && opts.engines != "both")
                throw std::runtime_error("--engines expects ast, mir, native or both");
            engine_set = true;
        } else if (!arg.starts_with('-') && !target_set) {
            opts.target = arg;
            target_set = true;
        } else throw std::runtime_error("invalid test option or extra path; see salus --help");
    }
    return opts;
}

struct Case {
    std::string file, name;
    Position pos;
    std::string status;
    std::optional<Diagnostic> failure;
    std::set<std::string> verifies;
};

struct Report {
    std::vector<Case> cases;
    std::vector<std::pair<std::string, Diagnostic>> errors;
    int exit_code = 0;
};

mir::NativeTestOutput interpret(const detail::Analysis& analysis, const mir::Module* module,
                                const std::string& path, const std::string& input, std::optional<Diagnostic>& panic) {
    std::istringstream in(input);
    std::ostringstream out, err;
    RunOptions opts;
    opts.input = &in;
    opts.result_trace = &err;
    try {
        if (module) mir::run(*module, out, err, nullptr, opts);
        else detail::execute_checked(analysis, out, err, opts);
    } catch (const Diagnostic& d) {
        if (d.code != "E_RUNTIME") throw;
        panic = d;
        err << diagnostic_line(path, d);
    }
    return {panic ? 1 : 0, std::move(out).str(), std::move(err).str()};
}

// 런타임의 종료 레코드만이 네이티브 패닉을 식별할 수 있다. 프로그램 출력과
// 감사 바이트는 내부적으로 비교되며 테스트 보고서에 복사되지 않는다.
Diagnostic native_panic(const std::string& err, const std::string& path, Position fallback) {
    Diagnostic d{fallback, "E_RUNTIME", "native test panicked"};
    const std::string prefix = path + ':';
    const auto at = err.rfind(prefix);
    if (at == err.npos) return d;
    const char* start = err.data() + at + prefix.size();
    const char* end = err.data() + err.size();
    int row{}, col{};
    auto [p, rc] = std::from_chars(start, end, row);
    if (rc != std::errc{} || row < 1 || p == end || *p != ':') return d;
    auto [q, cc] = std::from_chars(p + 1, end, col);
    if (cc == std::errc{} && col > 0 && std::string_view(q, end - q).starts_with(": [E_RUNTIME] "))
        d.pos = {row, col};
    return d;
}

// 프로세스 종료 상태와 두 출력 스트림을 각각 대조한다. 단언의 성공 여부만 보면 감사 기록이나 반환값의 차이가 가려진다.
std::optional<Diagnostic> compare(const mir::NativeTestOutput& a, const mir::NativeTestOutput& b,
                                  Position pos, std::string engines) {
    const char* part;
    if (a.status != b.status) part = "termination status";
    else if (a.out != b.out) part = "standard output";
    else if (a.err != b.err) part = "audit, diagnostic or return value";
    else return std::nullopt;
    return Diagnostic{pos, "E_TEST_DIFF", std::move(engines) + " differ in " + part};
}

// 한 테스트에 같은 입력을 주고 AST→MIR→네이티브의 관측을 이웃한 두 엔진끼리 비교한다. 첫 차이를 보존해 실패 위치를 읽을 수 있게 한다.
void exercise(Case& test, detail::Analysis& analysis, const mir::Module* module, const std::string& engines,
              const std::string& driver, const std::string& input) {
    std::optional<Diagnostic> panic;
    const bool both = engines == "both";
    mir::NativeTestOutput observed{};
    if (engines == "ast" || both) observed = interpret(analysis, nullptr, test.file, input, panic);
    if (engines == "mir" || both) {
        std::optional<Diagnostic> vm_panic;
        auto vm = interpret(analysis, module, test.file, input, vm_panic);
        if (both) test.failure = compare(observed, vm, test.pos, "AST and MIR");
        observed = std::move(vm);
        panic = std::move(vm_panic);
    }
    if (engines == "native" || both) {
        RunOptions opts;
        opts.result_trace = &std::cerr; // 생성된 바이너리는 자신의 결과를 캡처된 stderr에 기록한다.
        auto native = mir::run_native_test(*module, test.file, driver, input, opts);
        if (both && !test.failure) test.failure = compare(observed, native, test.pos, "MIR and native");
        if (native.status == 1 && !panic) panic = native_panic(native.err, test.file, test.pos);
        observed = std::move(native);
    }
    if (!test.failure) {
        if (panic) test.failure = std::move(panic);
        else if (analysis.main->result.name == "i32") {
            const std::string_view prefix = "result i32:";
            const auto at = observed.err.rfind(prefix);
            int value{};
            if (at == std::string::npos || !observed.err.ends_with('\n'))
                throw std::runtime_error("test engine did not report an i32 result");
            const char* end = observed.err.data() + observed.err.size() - 1;
            const auto parsed = std::from_chars(observed.err.data() + at + prefix.size(), end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::runtime_error("invalid i32 test result");
            if (value != 0) test.failure = Diagnostic{test.pos, "E_TEST_RESULT", "test returned a nonzero i32"};
        } else if (!observed.err.ends_with("result unit\n")) {
            throw std::runtime_error("test engine did not report a void result");
        }
    }
    test.status = test.failure ? "failed" : "passed";
}

void run_file(const std::string& file, const Options& opts, const std::string& input, const std::string& driver,
              Report& report, std::set<std::string>& matched) {
    const auto source = read_file(file);
    if (!source) throw std::runtime_error("cannot read test source");
    const Program program = parse(*source);
    auto analysis = detail::analyze(program, false);
    std::optional<mir::Module> module;
    for (std::size_t i = 0; i < program.functions.size(); ++i) {
        const auto& fn = program.functions[i];
        if (!fn.is_test || (!opts.filters.empty() && !opts.filters.contains(fn.name))) continue;
        if (opts.verifies && !fn.trace.verifies.contains(*opts.verifies)) continue;
        matched.insert(fn.name);
        Case test{file, fn.name, fn.pos, "listed", {}, fn.trace.verifies};
        if (!opts.list) {
            analysis.main = &fn;
            if (opts.engines != "ast") {
                if (!module) module = mir::lower(program, analysis);
                module->entry = i; // 최상위 함수는 MIR에서 소스 순서를 유지한다.
            }
            exercise(test, analysis, module ? &*module : nullptr, opts.engines, driver, input);
            if (test.failure) report.exit_code = std::max(1, report.exit_code);
        }
        report.cases.push_back(std::move(test));
    }
}

void json_pos(Position p) {
    std::cout << "\"line\":" << p.line << ",\"column\":" << p.column;
}
void json_issue(const Diagnostic& d) {
    json_pos(d.pos);
    std::cout << ",\"code\":" << json_quoted(d.code) << ",\"message\":" << json_quoted(d.message);
}

void print(const Report& report, const Options& opts) {
    if (opts.json) {
        std::cout << "{\"salusTests\":1,\"engines\":" << json_quoted(opts.engines) << ",\"cases\":[";
        bool comma = false;
        for (const auto& t : report.cases) {
            if (comma) std::cout << ',';
            comma = true;
            std::cout << "{\"file\":" << json_quoted(t.file) << ",\"name\":" << json_quoted(t.name) << ',';
            json_pos(t.pos);
            std::cout << ",\"status\":" << json_quoted(t.status);
            if (!t.verifies.empty()) std::cout << ",\"verifies\":" << editor::json_ids(t.verifies);
            if (t.failure) { std::cout << ",\"failure\":{"; json_issue(*t.failure); std::cout << '}'; }
            std::cout << '}';
        }
        std::cout << "],\"errors\":[";
        comma = false;
        for (const auto& [file, d] : report.errors) {
            if (comma) std::cout << ',';
            comma = true;
            std::cout << "{\"file\":" << json_quoted(file) << ',';
            json_issue(d);
            std::cout << '}';
        }
        std::cout << "]}\n";
    } else {
        std::size_t passed = 0;
        for (const auto& t : report.cases) {
            std::cout << t.status << ' ' << t.name << " (" << t.file << ':' << t.pos.line << ")\n";
            if (t.failure) std::cerr << diagnostic_line(t.file, *t.failure);
            if (t.status == "passed") ++passed;
        }
        for (const auto& [file, d] : report.errors) std::cerr << diagnostic_line(file, d);
        if (!opts.list) std::cout << passed << " passed, " << report.cases.size() - passed << " failed, "
                                  << report.errors.size() << " errors\n";
    }
}
// 발견한 테스트와 실제 실행 결과를 같은 보고서에 모은다. 필터를 적용한 뒤 남은 테스트가 없는 경우도 진단 대상으로 남긴다.
int run_tests(const Options& opts, const char* driver) {
    Report report;
    std::string input;
    std::set<std::string> matched;
    if (opts.input) {
        const auto bytes = read_file(*opts.input);
        if (!bytes) {
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_INPUT", "cannot read the test input file"});
            report.exit_code = 2;
            print(report, opts);
            return report.exit_code;
        }
        input = *bytes;
    }
    for (const auto& file : source_files(opts.target)) {
        try { run_file(file.string(), opts, input, driver, report, matched); }
        catch (const Diagnostic& d) {
            report.errors.emplace_back(file.string(), d);
            report.exit_code = std::max(1, report.exit_code);
        } catch (const std::exception& e) {
            report.errors.emplace_back(file.string(), Diagnostic{{}, "E_TEST_TOOL", e.what()});
            report.exit_code = 2;
        }
    }
    if (report.errors.empty()) {
        for (const auto& name : opts.filters) if (!matched.contains(name))
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_NONE", "test not found: " + name});
        if (opts.verifies && opts.filters.empty() && matched.empty())
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_NONE", "no selected test verifies " + *opts.verifies});
        else if (opts.filters.empty() && !opts.list && matched.empty())
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_NONE", "no #[test] functions found"});
        if (!report.errors.empty()) report.exit_code = 1;
    }
    print(report, opts);
    return report.exit_code;
}
} // namespace

int project_tests(const std::string& target, const char* driver) {
    Options opts;
    opts.target = target;
    opts.engines = "both";
    return run_tests(opts, driver);
}

int test_command(int argc, char** argv) {
    Options opts;
    try {
        opts = options(argc, argv);
        if (project::is_manifest(opts.target)) opts.target = project::load(opts.target).checks;
        return run_tests(opts, argv[0]);
    } catch (const project::LoadError& e) {
        Report report;
        report.errors.emplace_back(e.file, e.diagnostic);
        report.exit_code = e.status;
        print(report, opts);
        return e.status;
    } catch (const std::exception& e) {
        std::cerr << "salus test: " << e.what() << '\n';
        return 2;
    }
}
} // namespace salus::cli
