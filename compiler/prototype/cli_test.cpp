#include "cli_test.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "editor_text.hpp"
#include "mir.hpp"
#include "modules.hpp"
#include "project.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iomanip>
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
    std::optional<std::string> root; // 프로젝트의 모듈 뿌리다. 없으면 범위로 받은 디렉터리나 파일의 디렉터리를 쓴다.
    std::optional<std::string> project; // --project로 받은 .salproj다. 범위는 넓히지 않고 모듈 뿌리만 정한다.
    std::optional<std::string> junit;
    bool list = false, json = false;
};

bool glob_match(std::string_view pattern, std::string_view text) {
    if (pattern.find('*') == std::string_view::npos && pattern.find('?') == std::string_view::npos) {
        return pattern == text;
    }
    std::size_t p = 0, t = 0, star = std::string_view::npos, match = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            match = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++match;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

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
        } else if (arg == "--project" && !opts.project && i + 1 < argc) {
            opts.project = argv[++i];
            if (!project::is_manifest(*opts.project)) throw std::runtime_error("--project expects a .salproj file");
        } else if ((arg.starts_with("--junit=") || (arg == "--junit" && i + 1 < argc)) && !opts.junit) {
            opts.junit = arg == "--junit" ? argv[++i] : arg.substr(8);
            if (opts.junit->empty()) throw std::runtime_error("--junit needs an output file path");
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
    std::string failure_file; // 실패 위치가 가져온 모듈에 있을 때 그 파일이며, 그 밖에는 비어 있다.
    double duration_sec = 0.0;
};

struct Report {
    std::vector<Case> cases;
    std::vector<std::pair<std::string, Diagnostic>> errors;
    int exit_code = 0;
};

mir::NativeTestOutput interpret(const detail::Analysis& analysis, const mir::Module* module,
                                const std::vector<modules::File>& files, const std::string& input,
                                std::optional<Diagnostic>& panic) {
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
        // 네이티브 런타임과 같은 파일 경로를 써야 세 엔진의 오류 출력을 바이트 단위로 비교할 수 있다.
        err << diagnostic_line(modules::path_of(files, d, files.front().path), d);
    }
    return {panic ? 1 : 0, std::move(out).str(), std::move(err).str()};
}

// 런타임의 종료 레코드만이 네이티브 패닉을 식별할 수 있다. 프로그램 출력과
// 감사 바이트는 내부적으로 비교되며 테스트 보고서에 복사되지 않는다.
// 오류 줄은 연결한 소스 중 하나의 경로로 시작한다. 경로가 다른 경로의 접미사일 수 있으므로 줄 맨 앞에서만 맞춘다.
Diagnostic native_panic(const std::string& err, const std::vector<modules::File>& files, Position fallback) {
    Diagnostic d{fallback, "E_RUNTIME", "native test panicked"};
    std::size_t best = err.npos, length = 0;
    std::uint32_t file = 0;
    for (std::uint32_t i = 0; i < files.size(); ++i) {
        const std::string prefix = files[i].path + ':';
        for (auto at = err.rfind(prefix); at != err.npos; at = at ? err.rfind(prefix, at - 1) : err.npos) {
            if (at != 0 && err[at - 1] != '\n') continue;
            if (best == err.npos || at > best || (at == best && prefix.size() > length)) {
                best = at;
                length = prefix.size();
                file = i;
            }
            break;
        }
    }
    if (best == err.npos) return d;
    const char* start = err.data() + best + length;
    const char* end = err.data() + err.size();
    int row{}, col{};
    auto [p, rc] = std::from_chars(start, end, row);
    if (rc != std::errc{} || row < 1 || p == end || *p != ':') return d;
    auto [q, cc] = std::from_chars(p + 1, end, col);
    if (cc == std::errc{} && col > 0 && std::string_view(q, end - q).starts_with(": [E_RUNTIME] "))
        d.pos = {row, col, file};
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
              const std::string& driver, const std::string& input, const std::vector<modules::File>& files) {
    std::optional<Diagnostic> panic;
    const bool both = engines == "both";
    mir::NativeTestOutput observed{};
    if (engines == "ast" || both) observed = interpret(analysis, nullptr, files, input, panic);
    if (engines == "mir" || both) {
        std::optional<Diagnostic> vm_panic;
        auto vm = interpret(analysis, module, files, input, vm_panic);
        if (both) test.failure = compare(observed, vm, test.pos, "AST and MIR");
        observed = std::move(vm);
        panic = std::move(vm_panic);
    }
    if (engines == "native" || both) {
        RunOptions opts;
        opts.result_trace = &std::cerr; // 생성된 바이너리는 자신의 결과를 캡처된 stderr에 기록한다.
        auto native = mir::run_native_test(*module, test.file, driver, input, opts);
        if (both && !test.failure) test.failure = compare(observed, native, test.pos, "MIR and native");
        if (native.status == 1 && !panic) panic = native_panic(native.err, files, test.pos);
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
    if (test.failure && test.failure->pos.file != 0)
        test.failure_file = modules::path_of(files, *test.failure, test.file);
}

// 테스트 소스 하나를 시작 소스로 연결한다. 실행하는 #[test]는 이 소스의 함수뿐이며, 가져온 모듈의 테스트는
// 그 모듈을 직접 검사할 때 실행한다. files는 진단 위치를 경로로 바꾸도록 호출자에게 남긴다.
void run_file(const std::string& file, const Options& opts, const std::string& input, const std::string& driver,
              Report& report, std::set<std::string>& matched, std::vector<modules::File>& files) {
    auto source = read_file(file);
    if (!source) throw std::runtime_error("cannot read test source");
    const Program program = modules::load(file, std::move(*source), opts.root, files);
    auto analysis = detail::analyze(program, false);
    std::optional<mir::Module> module;
    for (std::size_t i = 0; i < program.functions.size(); ++i) {
        const auto& fn = program.functions[i];
        if (fn.pos.file != 0) break; // 시작 소스의 함수가 먼저 온다.
        if (!fn.is_test) continue;
        if (!opts.filters.empty()) {
            bool filter_hit = false;
            for (const auto& pat : opts.filters) {
                if (glob_match(pat, fn.name)) {
                    matched.insert(pat);
                    filter_hit = true;
                }
            }
            if (!filter_hit) continue;
        }
        if (opts.verifies && !fn.trace.verifies.contains(*opts.verifies)) continue;
        if (opts.filters.empty()) matched.insert(fn.name);
        Case test{file, fn.name, fn.pos, "listed", {}, fn.trace.verifies, {}, 0.0};
        if (!opts.list) {
            analysis.main = &fn;
            if (opts.engines != "ast") {
                if (!module) {
                    module = mir::lower(program, analysis);
                    if (files.size() > 1) for (const auto& f : files) module->sources.push_back(f.path);
                }
                module->entry = i; // 최상위 함수는 MIR에서 소스 순서를 유지한다.
            }
            const auto t0 = std::chrono::steady_clock::now();
            exercise(test, analysis, module ? &*module : nullptr, opts.engines, driver, input, files);
            const auto t1 = std::chrono::steady_clock::now();
            test.duration_sec = std::chrono::duration<double>(t1 - t0).count();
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

void write_junit(const Report& report, const Options& opts) {
    if (!opts.junit) return;
    std::ofstream out(*opts.junit, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot write JUnit report: " + *opts.junit);
    std::size_t failures = 0;
    double total_time = 0.0;
    for (const auto& t : report.cases) {
        if (t.failure) ++failures;
        total_time += t.duration_sec;
    }
    out << std::fixed << std::setprecision(6);
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<testsuites>\n"
        << "  <testsuite name=\"" << xml_escape(opts.target) << "\" tests=\"" << report.cases.size()
        << "\" failures=\"" << failures << "\" errors=\"" << report.errors.size()
        << "\" time=\"" << total_time << "\">\n";
    for (const auto& t : report.cases) {
        out << "    <testcase classname=\"" << xml_escape(t.file) << "\" name=\"" << xml_escape(t.name)
            << "\" time=\"" << t.duration_sec << "\"";
        if (t.failure) {
            out << ">\n      <failure type=\"" << xml_escape(t.failure->code)
                << "\" message=\"" << xml_escape(t.failure->message) << "\">"
                << xml_escape(diagnostic_line(t.failure_file.empty() ? t.file : t.failure_file, *t.failure))
                << "</failure>\n    </testcase>\n";
        } else {
            out << "/>\n";
        }
    }
    for (const auto& [file, d] : report.errors) {
        out << "    <testcase classname=\"" << xml_escape(file) << "\" name=\"&lt;load-error&gt;\" time=\"0.000000\">\n"
            << "      <error type=\"" << xml_escape(d.code) << "\" message=\"" << xml_escape(d.message) << "\">"
            << xml_escape(diagnostic_line(file, d)) << "</error>\n"
            << "    </testcase>\n";
    }
    out << "  </testsuite>\n</testsuites>\n";
}

void print(const Report& report, const Options& opts) {
    write_junit(report, opts);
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
            if (t.failure) {
                std::cout << ",\"failure\":{";
                if (t.failure_file.empty()) {
                    json_issue(*t.failure);
                } else {
                    // failure의 행·열은 사례의 file 안 위치다. 가져온 모듈에서 실패하면 행·열은 테스트 함수를
                    // 가리키고 실제 위치는 origin에 둔다. 이 필드를 모르는 클라이언트도 다른 파일의 행을 쓰지 않는다.
                    json_issue({t.pos, t.failure->code, t.failure->message});
                    std::cout << ",\"origin\":{\"file\":" << json_quoted(t.failure_file) << ',';
                    json_pos(t.failure->pos);
                    std::cout << '}';
                }
                std::cout << '}';
            }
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
            if (t.failure) std::cerr << diagnostic_line(t.failure_file.empty() ? t.file : t.failure_file, *t.failure);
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
    // 디렉터리를 검사 범위로 주면 그 디렉터리가 범위 안 모든 소스의 모듈 뿌리다. 파일 하나를 주면 그 파일의
    // 디렉터리이고, 프로젝트에서는 entry의 디렉터리다(opts.root).
    Options scoped = opts;
    std::error_code ec;
    if (!scoped.root && std::filesystem::is_directory(opts.target, ec)) scoped.root = opts.target;
    for (const auto& file : source_files(opts.target)) {
        std::vector<modules::File> files;
        try { run_file(file.string(), scoped, input, driver, report, matched, files); }
        catch (const Diagnostic& d) {
            report.errors.emplace_back(modules::path_of(files, d, file.string()), d);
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

int project_tests(const std::string& target, const char* driver, const std::string& root) {
    Options opts;
    opts.target = target;
    opts.engines = "both";
    opts.root = root;
    return run_tests(opts, driver);
}

// target이 프로젝트의 entry이거나 checks(파일 또는 그 디렉터리 아래)인지 본다. 편집기의 findProject와 같은
// 소속 규칙이다. 작업 디렉터리는 심볼릭 링크를 푼 경로이고(macOS의 /var → /private/var) 편집기는 링크 경로를
// 줄 수 있으므로, 세 경로 모두 있는 부분까지 링크를 풀어 비교한다.
bool belongs(const project::Manifest& manifest, const std::string& target) {
    std::error_code ec;
    const auto real = [&ec](const std::filesystem::path& p) { return std::filesystem::weakly_canonical(p, ec); };
    const auto file = real(target), entry = real(manifest.entry), checks = real(manifest.checks);
    if (ec) return false;
    if (file == entry || file == checks) return true;
    const auto relative = file.lexically_relative(checks);
    return !relative.empty() && relative != "." && *relative.begin() != ".." && relative.is_relative();
}

int test_command(int argc, char** argv) {
    Options opts;
    try {
        opts = options(argc, argv);
        if (opts.project) {
            // 선택 실행은 고른 파일·이름만 실행하고 모듈 뿌리만 프로젝트에서 가져온다. 서로 다른 두 프로젝트나
            // 프로젝트에 속하지 않는 소스를 함께 주면 어느 뿌리가 맞는지 알 수 없으므로 거부한다.
            if (project::is_manifest(opts.target))
                throw std::runtime_error("--project cannot be combined with a .salproj target");
            const auto manifest = project::load(*opts.project);
            if (!belongs(manifest, opts.target))
                throw std::runtime_error("test target is neither the project entry nor inside its checks");
            opts.root = project::module_root(manifest);
        } else if (project::is_manifest(opts.target)) {
            const auto manifest = project::load(opts.target);
            opts.target = manifest.checks;
            opts.root = project::module_root(manifest);
        }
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
