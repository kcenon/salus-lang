#include "cli_trace.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "git_history.hpp"
#include "modules.hpp"
#include "reload_interface.hpp"
#include "trace_site.hpp"

#include <iostream>

namespace salus::cli {
namespace {
using editor::json_quoted;

struct Unit {
    Program program;
    detail::Callers callers;
    std::map<std::string, const Function*> functions;

    explicit Unit(const std::string& source) : program(parse(source)) {
        modules::link_standard(program);
        detail::analyze(program, false, &callers);
        for (const auto& fn : program.functions) functions.emplace(fn.name, &fn);
        for (const auto& s : program.structures)
            if (s.destructor) functions.emplace(s.destructor->name, &*s.destructor);
    }
};
using Units = std::map<std::string, std::shared_ptr<const Unit>>;

struct IdLinks {
    bool requirement = false;
    std::set<std::string> hazards;
    std::vector<Site> tests;
};
using Catalog = std::map<std::string, IdLinks>;
using TestKey = std::pair<std::string, std::string>;
struct Change {
    std::string kind;
    std::optional<Site> before, after;
    std::set<std::string> ids;
    std::set<TestKey> tests;
};
struct Issue { std::string revision, file; Diagnostic diagnostic; };
struct Report {
    std::string base, head;
    std::vector<Change> changes;
    std::set<std::string> ids;
    Catalog old_ids, new_ids;
    std::map<TestKey, Site> retest;
    std::vector<Issue> errors;
};

struct Blob {
    std::shared_ptr<const Unit> unit;
    std::optional<Diagnostic> error;
};
Units load(const history::Comparison& repo, const history::Paths& paths, const std::string& revision,
           std::map<std::string, Blob>& cache, Catalog& ids, Report& report) {
    Units units;
    for (const auto& [file, oid] : paths) {
        auto [it, fresh] = cache.try_emplace(oid);
        auto& blob = it->second;
        if (fresh) {
            try { blob.unit = std::make_shared<Unit>(history::read_blob(repo.root, oid)); }
            catch (const Diagnostic& d) { blob.error = d; }
        }
        if (blob.error) { report.errors.push_back({revision, file, *blob.error}); continue; }
        units.emplace(file, blob.unit);
        for (const auto& [name, fn] : blob.unit->functions) {
            for (const auto& id : fn->trace.requirements) ids[id].requirement = true;
            for (const auto& [id, hazard] : fn->trace.controls) ids[id].hazards.insert(hazard);
            for (const auto& id : fn->trace.verifies)
                ids[id].tests.push_back({file, name, fn->pos, fn->trace.test_id});
        }
    }
    return units;
}

struct File {
    std::string path;
    const Unit* unit;

    const Function* find(const std::string& name) const {
        if (!unit) return nullptr;
        const auto it = unit->functions.find(name);
        return it == unit->functions.end() ? nullptr : it->second;
    }
    std::optional<Site> site(const Function* fn) const {
        if (!fn) return {};
        return Site{path, fn->name, fn->pos, fn->trace.test_id};
    }
};

void select_test(const Site& site, Change& change, Report& report) {
    TestKey key{site.file, site.name};
    change.tests.insert(key);
    report.retest.try_emplace(std::move(key), site);
}

// 변경한 함수에서 호출자를 거슬러 올라가 요구사항과 테스트를 찾는다. 이전 판의 호출자도 살피되 재실행 목록에는 대상 판에 남은 테스트를 넣는다.
void collect_affected(const File& side, const Function* changed, const File& target, Change& change, Report& report) {
    if (!changed) return;
    for (const Function* fn : detail::reaching_callers(side.unit->callers, {changed})) {
        change.ids.insert(fn->trace.requirements.begin(), fn->trace.requirements.end());
        for (const auto& [id, hazard] : fn->trace.controls) change.ids.insert(id);
        change.ids.insert(fn->trace.verifies.begin(), fn->trace.verifies.end());
        if (fn->is_test) {
            const auto* surviving = target.find(fn->name);
            if (surviving && surviving->is_test) select_test(*target.site(surviving), change, report);
        }
    }
}

// 함수가 추가되거나 사라진 경우까지 양쪽 판에서 비교한다. 한 파일의 위치 정보는 해당 판에 속한 구문 트리에서 얻는다.
void compare_file(const File& before, const File& after, Report& report) {
    if (before.unit == after.unit && before.path == after.path) return;
    const bool context = before.unit && after.unit && !mir::same_module_layout(before.unit->program, after.unit->program);
    std::set<std::string> names;
    for (const auto& side : {before, after})
        if (side.unit) for (const auto& [name, fn] : side.unit->functions) names.insert(name);
    for (const auto& name : names) {
        const Function* old = before.find(name);
        const Function* now = after.find(name);
        std::string kind;
        if (!old) kind = "added";
        else if (!now) kind = "removed";
        else if (!mir::same_function_definition(*old, *now)) kind = "modified";
        else if (before.path != after.path) kind = "moved";
        else if (context) kind = "module";
        else continue;
        Change change{std::move(kind), before.site(old), after.site(now), {}, {}};
        collect_affected(before, old, after, change, report);
        collect_affected(after, now, after, change, report);
        // 다른 파일의 변경되지 않은 테스트가 영향받은 ID를 검증할 수 있다.
        for (const auto& id : change.ids) {
            report.ids.insert(id);
            const auto it = report.new_ids.find(id);
            if (it != report.new_ids.end())
                for (const auto& site : it->second.tests) select_test(site, change, report);
        }
        report.changes.push_back(std::move(change));
    }
}

void impact(const history::Comparison& repo, Report& report) {
    if (repo.before == repo.after) return;
    std::map<std::string, Blob> cache;
    const auto old = load(repo, repo.before, repo.base, cache, report.old_ids, report);
    const auto now = load(repo, repo.after, repo.head, cache, report.new_ids, report);
    if (!report.errors.empty()) return;
    std::set<std::string> paired;
    for (const auto& [path, unit] : old) {
        const auto rename = repo.renames.find(path);
        const auto& next = rename == repo.renames.end() ? path : rename->second;
        const auto it = now.find(next);
        const Unit* dest = it == now.end() ? nullptr : it->second.get();
        if (dest) paired.insert(next);
        compare_file({path, unit.get()}, {next, dest}, report);
    }
    for (const auto& [path, unit] : now) {
        if (!paired.contains(path)) compare_file({{}, nullptr}, {path, unit.get()}, report);
    }
}

std::string json_site(const std::optional<Site>& site) {
    return site ? '{' + site_fields(*site) + '}' : "null";
}
std::string json_links(const Catalog& catalog, const std::string& id) {
    const auto it = catalog.find(id);
    if (it == catalog.end()) return "null";
    const auto& links = it->second;
    return std::string("{\"requirement\":") + (links.requirement ? "true" : "false") +
        ",\"hazards\":" + editor::json_ids(links.hazards) + ",\"hasTests\":" + (links.tests.empty() ? "false}" : "true}");
}

void print_json(const Report& r) {
    std::cout << "{\"salusImpact\":1,\"base\":" << (r.base.empty() ? "null" : json_quoted(r.base))
              << ",\"head\":" << (r.head.empty() ? "null" : json_quoted(r.head))
              << ",\"complete\":" << (r.errors.empty() ? "true" : "false") << ",\"changes\":[";
    bool first = true;
    for (const auto& change : r.changes) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"kind\":" << json_quoted(change.kind) << ",\"before\":" << json_site(change.before)
                  << ",\"after\":" << json_site(change.after) << ",\"ids\":" << editor::json_ids(change.ids) << ",\"retest\":[";
        bool first_test = true;
        for (const auto& key : change.tests) {
            if (!first_test) std::cout << ',';
            first_test = false;
            std::cout << '{' << site_fields(r.retest.at(key)) << '}';
        }
        std::cout << "]}";
    }
    std::cout << "],\"ids\":[";
    first = true;
    for (const auto& id : r.ids) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"id\":" << json_quoted(id) << ",\"before\":" << json_links(r.old_ids, id)
                  << ",\"after\":" << json_links(r.new_ids, id) << '}';
    }
    std::cout << "],\"retest\":[";
    first = true;
    for (const auto& [key, site] : r.retest) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << '{' << site_fields(site) << '}';
    }
    std::cout << "],\"errors\":[";
    first = true;
    for (const auto& e : r.errors) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"revision\":" << json_quoted(e.revision) << ',' << site_fields({e.file, {}, e.diagnostic.pos})
                  << ",\"code\":" << json_quoted(e.diagnostic.code) << ",\"message\":" << json_quoted(e.diagnostic.message) << '}';
    }
    std::cout << "]}\n";
}

std::string location(const Site& s) {
    const bool escape = std::ranges::any_of(s.file, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
    auto path = escape ? json_quoted(s.file) : s.file;
    if (!valid_utf8(s.file)) path = "hex(" + hex_path(s.file) + ')';
    std::string out = path + ':' + std::to_string(s.pos.line) + ':' + std::to_string(s.pos.column) + ' ' + s.name;
    if (s.test_id) out += " [" + *s.test_id + ']';
    return out;
}
std::string describe(const Catalog& catalog, const std::string& id) {
    auto it = catalog.find(id);
    if (it == catalog.end()) return "absent";
    const auto& links = it->second;
    std::string result = links.requirement ? "requirement " : "";
    for (const auto& h : links.hazards) result += "risk_control(" + h + ") ";
    return result + (links.tests.empty() ? "no linked test" : "linked test");
}
void print_text(const Report& r) {
    for (const auto& e : r.errors) {
        if (!e.revision.empty()) std::cerr << e.revision << ' ';
        std::cerr << diagnostic_line(e.file, e.diagnostic);
    }
    if (!r.errors.empty()) return;
    std::cout << (r.base.empty() ? "(initial)" : r.base) << " -> " << r.head << '\n';
    for (const auto& c : r.changes) {
        std::cout << c.kind << ' ' << location(c.after ? *c.after : *c.before);
        if (c.before && c.after && c.before->file != c.after->file) std::cout << " (from " << location(*c.before) << ')';
        for (const auto& id : c.ids) std::cout << " [" << id << ']';
        std::cout << '\n';
    }
    for (const auto& id : r.ids)
        std::cout << "id " << id << " [" << describe(r.old_ids, id) << " -> " << describe(r.new_ids, id) << "]\n";
    for (const auto& [key, site] : r.retest) std::cout << "retest " << location(site) << '\n';
    std::cout << r.changes.size() << (r.changes.size() == 1 ? " changed function, " : " changed functions, ")
              << r.ids.size() << (r.ids.size() == 1 ? " ID, " : " IDs, ")
              << r.retest.size() << (r.retest.size() == 1 ? " test to rerun\n" : " tests to rerun\n");
}
} // namespace

int impact_command(const std::string& target, const std::string& range, bool json) {
    Report report;
    int status = 0;
    try {
        const auto repo = history::compare(target, range);
        report.base = repo.base;
        report.head = repo.head;
        impact(repo, report);
        if (!report.errors.empty()) status = 1;
    } catch (const std::exception& e) {
        report.errors.push_back({{}, target, {{}, "E_IMPACT_GIT", valid_utf8(e.what()) ? e.what() : "cannot access the selected Git path"}});
        status = 2;
    }
    if (json) print_json(report); else print_text(report);
    return status;
}
} // namespace salus::cli
