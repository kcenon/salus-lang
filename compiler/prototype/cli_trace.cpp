#include "cli_trace.hpp"
#include "cli_file.hpp"
#include "modules.hpp"
#include "project.hpp"
#include "trace_site.hpp"

#include <iostream>
#include <sstream>

namespace salus::cli {
namespace {
using editor::json_quoted;

struct Implementation {
    Site site;
    std::string kind, hazard;
};
struct Row {
    std::optional<Site> required; // 제공된 목록에서 처음 나타나는 항목이다.
    std::vector<Implementation> implementations;
    std::vector<Site> tests;

    std::string_view kind() const {
        if (required) return "requirement";
        if (implementations.empty()) return "unresolved";
        return implementations.front().kind;
    }
    std::string_view hazard() const {
        if (kind() == "risk_control") return implementations.front().hazard;
        return {};
    }
};
struct Issue {
    Site site;
    std::string code, message, id;
};

struct Index {
    std::map<std::string, Row> rows;
    std::vector<Issue> issues;
    bool all_inputs = true;
    int status = 0;

    void issue(Site site, std::string code, std::string message, std::string id = {}) {
        issues.push_back({std::move(site), std::move(code), std::move(message), std::move(id)});
        status = std::max(status, 1);
    }

    // 가져온 모듈까지 검사하지만 연결 표지는 이 소스의 함수에서만 모은다. 모듈이 검사 범위 안에 있으면
    // 그 파일을 읽을 때 따로 모이므로, 범위 밖의 모듈이 결과에 섞이거나 두 번 세어지지 않는다.
    void collect(const std::string& path, const std::optional<std::string>& root, std::vector<modules::File>& files) {
        auto source = read_file(path);
        if (!source) throw std::runtime_error("cannot read the Salus source file");
        const Program program = modules::load(path, std::move(*source), root, files);
        check(program, false);
        for (const auto& fn : program.functions) {
            if (fn.pos.file != 0) break; // 시작 소스의 함수가 먼저 온다.
            const Site site{path, fn.name, fn.pos};
            for (const auto& id : fn.trace.requirements)
                rows[id].implementations.push_back({site, "requirement", {}});
            for (const auto& [id, hazard] : fn.trace.controls)
                rows[id].implementations.push_back({site, "risk_control", hazard});
            for (const auto& id : fn.trace.verifies) rows[id].tests.push_back(site);
            if (fn.exported && !fn.is_test && fn.trace.requirements.empty())
                issue(site, "E_TRACE_PUBLIC", "exported function has no #[req]: " + fn.name);
        }
    }

    void inventory(const std::string& path) {
        auto data = read_file(path);
        if (!data) throw std::runtime_error("cannot read the requirements inventory");
        if (data->starts_with("\xEF\xBB\xBF")) data->erase(0, 3);
        std::istringstream in(std::move(*data));
        int line = 0;
        for (std::string id; std::getline(in, id);) {
            ++line;
            const auto first = id.find_first_not_of(" \t\r");
            if (first == id.npos) continue;
            id = id.substr(first, id.find_last_not_of(" \t\r") - first + 1);
            const Site origin{path, {}, {line, static_cast<int>(first + 1)}};
            if (!valid_trace_id(id)) {
                all_inputs = false;
                issue(origin, "E_TRACE_INVENTORY", "expected one trace ID per nonblank line");
                continue;
            }
            auto& required = rows[id].required;
            if (!required) required = origin;
        }
    }

    // 프로젝트 전체에서의 부재는 모든 입력을 검사한 뒤에만 의미가 있다.
    void finish(const std::string& target) {
        if (all_inputs && rows.empty() && issues.empty())
            issue({target, {}, {}}, "E_TRACE_EMPTY", "no trace IDs found in the selected sources or inventory");
        for (const auto& [id, row] : rows) {
            for (const auto& impl : row.implementations) {
                if (impl.kind != row.kind())
                    issue(impl.site, "E_TRACE_CONFLICT", id + " expects " + std::string(row.kind()) + ", found " + impl.kind, id);
                else if (impl.hazard != row.hazard())
                    issue(impl.site, "E_TRACE_CONFLICT", id + " expects hazard " + std::string(row.hazard()) + ", found " + impl.hazard, id);
            }
            if (!all_inputs) continue;
            if (row.implementations.empty()) {
                const Site& origin = row.required ? *row.required : row.tests.front();
                issue(origin, "E_TRACE_IMPLEMENTATION", "no implementation for " + id, id);
            }
            if (row.tests.empty()) {
                const Site& origin = row.implementations.empty() ? *row.required : row.implementations.front().site;
                issue(origin, "E_TRACE_TEST", "no verification test for " + id, id);
            }
        }
    }
};

// 요구사항마다 구현 위치와 검증 테스트를 함께 내보낸다. 누락 진단도 별도 배열에 담아 편집기가 결과 행과 연결할 수 있게 한다.
void print_json(const Index& index) {
    std::cout << "{\"salusTrace\":1,\"allInputsChecked\":" << (index.all_inputs ? "true" : "false") << ",\"rows\":[";
    bool first = true;
    for (const auto& [id, row] : index.rows) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"id\":" << json_quoted(id) << ",\"kind\":" << json_quoted(row.kind());
        if (row.kind() == "risk_control") std::cout << ",\"hazard\":" << json_quoted(row.hazard());
        if (row.required) std::cout << ",\"inventory\":{" << site_fields(*row.required) << '}';
        std::cout << ",\"implementations\":[";
        for (std::size_t i = 0; i < row.implementations.size(); ++i) {
            if (i) std::cout << ',';
            const auto& impl = row.implementations[i];
            std::cout << '{' << site_fields(impl.site) << ",\"kind\":" << json_quoted(impl.kind);
            if (!impl.hazard.empty()) std::cout << ",\"hazard\":" << json_quoted(impl.hazard);
            std::cout << '}';
        }
        std::cout << "],\"tests\":[";
        for (std::size_t i = 0; i < row.tests.size(); ++i) {
            if (i) std::cout << ',';
            std::cout << '{' << site_fields(row.tests[i]) << '}';
        }
        std::cout << "]}";
    }
    std::cout << "],\"errors\":[";
    for (std::size_t i = 0; i < index.issues.size(); ++i) {
        if (i) std::cout << ',';
        const auto& issue = index.issues[i];
        std::cout << '{' << site_fields(issue.site) << ",\"code\":" << json_quoted(issue.code)
                  << ",\"message\":" << json_quoted(issue.message);
        if (!issue.id.empty()) std::cout << ",\"id\":" << json_quoted(issue.id);
        std::cout << '}';
    }
    std::cout << "]}\n";
}

void print_site(const char* role, const Site& site) {
    std::cout << "  " << role << ' ' << site.file << ':' << site.pos.line << ':' << site.pos.column
              << ' ' << site.name << '\n';
}

void print_text(const Index& index) {
    for (const auto& [id, row] : index.rows) {
        std::cout << id << " [" << row.kind();
        if (row.kind() == "risk_control") std::cout << ", hazard=" << row.hazard();
        std::cout << "]\n";
        for (const auto& impl : row.implementations) print_site("implementation", impl.site);
        for (const auto& test : row.tests) print_site("test", test);
    }
    for (const auto& i : index.issues)
        std::cerr << diagnostic_line(i.site.file, {i.site.pos, i.code, i.message});
    std::cout << index.rows.size() << " IDs, " << index.issues.size() << " issues (static links)\n";
}
} // namespace

int trace_command(int argc, char** argv) {
    std::optional<std::string> inventory, target, range;
    bool json = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json" && !json) json = true;
        else if (arg == "--impact" && !range && i + 1 < argc && argv[i + 1][0] && argv[i + 1][0] != '-') range = argv[++i];
        else if (arg == "--requirements" && !inventory && i + 1 < argc && argv[i + 1][0] != '-') inventory = argv[++i];
        else if (!arg.empty() && !arg.starts_with('-') && !target) target = arg;
        else { std::cerr << "salus trace: invalid option or extra path; see salus --help\n"; return 2; }
    }
    auto path = target.value_or(".");
    std::optional<std::string> root;
    if (project::is_manifest(path)) {
        try {
            const auto manifest = project::load(path);
            path = manifest.checks;
            root = project::module_root(manifest);
            if (!inventory && !range) inventory = manifest.requirements;
        } catch (const project::LoadError& e) {
            Index index;
            index.all_inputs = false;
            index.issue({e.file, {}, e.diagnostic.pos}, e.diagnostic.code, e.diagnostic.message);
            if (json) print_json(index); else print_text(index);
            return e.status;
        }
    }
    if (range) {
        if (inventory) { std::cerr << "salus trace: select either --impact or --requirements\n"; return 2; }
        return impact_command(path, *range, json);
    }
    return trace_sources(path, inventory, json, root);
}

// 지정한 검사 범위의 소스를 모두 읽고 목록과 대조한다. 일부 입력을 읽지 못했다면 전체 프로젝트에 구현이 없다고 단정할 수 없다.
int trace_sources(const std::string& path, const std::optional<std::string>& inventory, bool json,
                  const std::optional<std::string>& root) {
    Index index;
    const auto input_error = [&](const std::string& file, const std::exception& e) {
        index.all_inputs = false;
        index.issue({file, {}, {}}, "E_TRACE_IO", e.what());
        index.status = 2;
    };
    if (inventory) {
        try { index.inventory(*inventory); }
        catch (const std::exception& e) { input_error(*inventory, e); }
    }
    // test와 같이, 디렉터리를 범위로 주면 그 디렉터리가 범위 안 모든 소스의 모듈 뿌리다.
    std::optional<std::string> scope_root = root;
    std::error_code ec;
    if (!scope_root && std::filesystem::is_directory(path, ec)) scope_root = path;
    try {
        for (const auto& file : source_files(path)) {
            std::vector<modules::File> files;
            try { index.collect(file.string(), scope_root, files); }
            catch (const Diagnostic& d) {
                index.all_inputs = false;
                index.issue({modules::path_of(files, d, file.string()), {}, d.pos}, d.code, d.message);
            } catch (const std::exception& e) { input_error(file.string(), e); }
        }
    } catch (const std::filesystem::filesystem_error& e) { input_error(path, e); }
    index.finish(path);
    if (json) print_json(index); else print_text(index);
    return index.status;
}
} // namespace salus::cli
