#include "modules.hpp"

#include "cli_file.hpp"
#include "project.hpp"
#include "recording.hpp"
#include "replay_fingerprint.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <utility>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace salus::modules {
namespace {

namespace fs = std::filesystem;

fs::path& compiler_binary_dir() {
    static fs::path dir;
    return dir;
}

fs::path& compiler_invoked_dir() {
    static fs::path dir;
    return dir;
}

constexpr std::size_t kMaxModules = max_files;
constexpr std::uint32_t pending_geometry = std::numeric_limits<std::uint32_t>::max();
constexpr std::uint32_t pending_unlinked = pending_geometry - 1;
constexpr std::string_view geometry_source = "module med.geometry;\nexport struct Lps;\nexport struct Ras;\n";

[[noreturn]] void fail(Position pos, const char* code, std::string message) {
    throw Diagnostic{pos, code, std::move(message)};
}

bool declares_type(const Program& program, std::string_view name) {
    return std::ranges::any_of(program.structures, [&](const Structure& s) { return s.name == name; });
}

std::string import_text(const Import& imported) {
    return "`import " + imported.name + (imported.alias.empty() ? "" : " as " + imported.alias) + ";`";
}

// 점으로 구분한 모듈 이름을 뿌리 아래의 상대 경로로 바꾼다. 각 성분은 파서가 검사한 식별자이므로
// '..'이나 경로 구분자가 들어올 수 없다.
fs::path relative_file(const std::string& name) {
    fs::path relative;
    std::size_t start = 0;
    for (;;) {
        const auto dot = name.find('.', start);
        relative /= name.substr(start, dot - start);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    relative += ".sal";
    return relative;
}

std::string parent_of(const std::string& name) {
    const auto dot = name.rfind('.');
    return dot == name.npos ? std::string() : name.substr(0, dot);
}

Probe probe_file(const std::string&, const std::string& path, bool declarations) {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    if (status.type() == fs::file_type::not_found || error == std::errc::no_such_file_or_directory ||
        error == std::errc::not_a_directory) return {};
    if (!declarations || error) return {true};
    const auto real = fs::canonical(path, error);
    return {true, error ? std::nullopt : replay::regular_file(real)};
}

struct MemberDeclarations {
    const Function* function;
    const Structure* type;
    const Constant* constant;
    const ConceptDecl* concept_decl;

    bool exists() const { return function || type || constant; }
    bool public_function() const { return function && function->exported; }
    bool public_type() const { return type && type->exported; }
    bool public_constant() const { return constant && constant->exported; }
    unsigned public_count() const { return public_function() + public_type() + public_constant(); }
};

bool has_symlink_in_rel(const fs::path& base, const fs::path& rel) {
    std::error_code ec;
    fs::path cur = base;
    for (const auto& part : rel) {
        if (part.empty() || part == ".") continue;
        if (part == ".." || part == ".git") return true;
        cur /= part;
        if (fs::is_symlink(cur, ec) || ec) return true;
    }
    return false;
}

template <class Visitor>
void for_each_stdlib_root(const std::optional<fs::path>& root, Visitor&& visit) {
    std::error_code ec;
    auto trim_trailing_seps = [](const char* raw_cstr) {
        std::string raw(raw_cstr);
        while (raw.size() > 1 && (raw.back() == '/' || raw.back() == '\\')) raw.pop_back();
        return fs::path(raw).lexically_normal();
    };
    if (const char* env_dir = std::getenv("SALUS_STDLIB_DIR"); env_dir && *env_dir) {
        const fs::path base = trim_trailing_seps(env_dir);
        if (visit(base, fs::path{}, true)) return;
        if (visit(base, fs::path("stdlib"), true)) return;
        if (visit(base, fs::path("share") / "salus" / "stdlib", true)) return;
        if (base.filename() == "salus" && base.has_parent_path()) {
            if (visit(base.parent_path(), fs::path{}, true)) return;
        }
    }
    if (const char* home_dir = std::getenv("SALUS_HOME"); home_dir && *home_dir) {
        const fs::path base = trim_trailing_seps(home_dir);
        if (visit(base, fs::path("share") / "salus" / "stdlib", true)) return;
        if (visit(base, fs::path("stdlib"), true)) return;
        if (visit(base, fs::path{}, true)) return;
    }
    std::vector<std::pair<fs::path, bool>> starts;
    const auto add_start = [&](const fs::path& dir, bool allow_root_symlink) {
        if (dir.empty()) return;
        for (const auto& [existing, _] : starts) {
            if (existing == dir) return;
        }
        starts.emplace_back(dir, allow_root_symlink);
    };
    add_start(compiler_binary_dir(), true);
    add_start(compiler_invoked_dir(), true);
    if (root) add_start(*root, false);
    add_start(fs::current_path(ec), false);
    for (const auto& [start, allow_root_symlink] : starts) {
        fs::path cur = start;
        for (int depth = 0; depth < 8; ++depth) {
            if (visit(cur, fs::path("share") / "salus" / "stdlib", allow_root_symlink)) return;
            if (visit(cur, fs::path("stdlib"), allow_root_symlink)) return;
            if (!cur.has_parent_path() || cur.parent_path() == cur) break;
            cur = cur.parent_path();
        }
    }
#ifndef _WIN32
    if (const char* xdg_data = std::getenv("XDG_DATA_HOME"); xdg_data && *xdg_data) {
        if (visit(trim_trailing_seps(xdg_data) / "salus" / "stdlib", fs::path{}, true)) return;
    }
    if (const char* user_home = std::getenv("HOME"); user_home && *user_home) {
        if (visit(trim_trailing_seps(user_home) / ".local" / "share" / "salus" / "stdlib", fs::path{}, true)) return;
    }
    for (const char* sys_dir : {"/usr/local/share/salus/stdlib",
                                "/usr/local/lib/salus/share/salus/stdlib",
                                "/opt/homebrew/share/salus/stdlib",
                                "/usr/share/salus/stdlib"}) {
        if (visit(fs::path(sys_dir), fs::path{}, true)) return;
    }
#endif
}

MemberDeclarations member_declarations(const Program& source, const std::string& name) {
    const auto fn = std::ranges::find(source.functions, name, &Function::name);
    const auto type = std::ranges::find(source.structures, name, &Structure::name);
    const auto constant = std::ranges::find(source.constants, name, &Constant::name);
    const auto cdecl = std::ranges::find(source.concepts, name, &ConceptDecl::name);
    return {fn == source.functions.end() ? nullptr : &*fn, type == source.structures.end() ? nullptr : &*type,
            constant == source.constants.end() ? nullptr : &*constant,
            cdecl == source.concepts.end() ? nullptr : &*cdecl};
}

class Linker {
public:
    Linker(Program& entry, const std::optional<fs::path>& root, std::vector<File>& files, const Reader& read,
           const DocPrelude* prelude = nullptr, bool standard_only = false,
           const DocModules* doc_modules = nullptr, bool doc_omissions = false, const Prober& probe = {},
           std::set<std::string> probing_parents = {})
        : entry_(entry), root_(root), files_(files), read_(read), prelude_(prelude), standard_only_(standard_only),
          doc_modules_(doc_modules), doc_omissions_(doc_omissions), probe_(probe ? probe : Prober(probe_file)),
          probing_parents_(std::move(probing_parents)) {
        modules_.emplace_back();
        states_.push_back(State::New);
        // 시작 소스의 이름을 먼저 등록한다. 다른 모듈이 이 이름을 가져오면 항상 순환이다.
        by_name_.emplace(entry.module_name, 0);
    }

    void run() {
        if (entry_.module_name == standard_geometry_module)
            fail(entry_.module_pos, "E_MODULE_NAME", "`med.geometry` is reserved for the Salus standard library");
        visit(0);
        for (auto& library : libraries_) {
            std::ranges::move(library->functions, std::back_inserter(entry_.functions));
            std::ranges::move(library->structures, std::back_inserter(entry_.structures));
            std::ranges::move(library->constants, std::back_inserter(entry_.constants));
            std::ranges::move(library->extern_functions, std::back_inserter(entry_.extern_functions));
            std::ranges::move(library->concepts, std::back_inserter(entry_.concepts));
            std::ranges::move(library->impls, std::back_inserter(entry_.impls));
        }
        if (uses_geometry_) append_geometry();
        entry_.modules = std::move(modules_);
        entry_.standard_geometry_only = standard_only_;
    }

private:
    enum class State { New, Visiting, Done };

    const Program& program(std::uint32_t index) const {
        if (index == pending_geometry) {
            static const Program builtin = parse(geometry_source);
            return builtin;
        }
        return index == 0 ? entry_ : *libraries_.at(index - 1);
    }

    const LinkedModule& module(std::uint32_t index) const {
        if (index == pending_geometry) {
            static const LinkedModule builtin{std::string(standard_geometry_module), {}};
            return builtin;
        }
        return modules_.at(index);
    }

    void append_geometry() {
        const auto index = static_cast<std::uint32_t>(modules_.size());
        auto adjusted = [index](std::uint32_t& target) {
            if (target == pending_geometry) target = index;
        };
        for (auto& linked : modules_) {
            for (auto& [_, target] : linked.imports) adjusted(target);
            for (auto* exports : {&linked.selections, &linked.reexports}) {
                for (auto& [_, member] : *exports) {
                    adjusted(member.owner);
                    adjusted(member.via);
                }
            }
        }
        auto builtin = parse(geometry_source, index);
        std::ranges::move(builtin.structures, std::back_inserter(entry_.structures));
        modules_.push_back({std::move(builtin.module_name), {}});
        entry_.standard_geometry = index;
    }

    static std::optional<fs::path> resolve_stdlib_file(const std::string& name, const std::optional<fs::path>& root) {
        return find_stdlib_file(name, root);
    }

    static std::optional<fs::path> resolve_locked_package(const std::string& name, const fs::path& root) {
        std::error_code ec;
        std::vector<fs::path> queue{root / "salus.lock"};
        if (root.has_parent_path() && root.parent_path() != root) {
            queue.push_back(root.parent_path() / "salus.lock");
        }
        std::set<std::string> visited;
        for (std::size_t qidx = 0; qidx < queue.size(); ++qidx) {
            const fs::path lock_path = queue[qidx];
            if (!fs::is_regular_file(lock_path, ec) || ec) continue;
            const fs::path canon = fs::weakly_canonical(lock_path, ec);
            const std::string key = ec ? lock_path.string() : canon.string();
            if (!visited.insert(key).second) continue;

            const auto is_safe_pkg_path = [](const fs::path& base, const fs::path& raw_target) -> bool {
                std::error_code lec;
                if (fs::is_symlink(raw_target, lec) || lec) return false;
                for (const auto& part : raw_target) {
                    if (part == ".git") return false;
                }
                const fs::path rel = raw_target.lexically_relative(base);
                if (rel.empty() || rel.native().rfind("..", 0) == 0 || rel.is_absolute()) return false;
                return !has_symlink_in_rel(base, rel);
            };
            const fs::path lock_dir = fs::weakly_canonical(lock_path.parent_path(), ec);
            const auto packages = project::verify_lockfile(lock_path.string());
            for (const auto& pkg : packages) {
                if (pkg.name == "salus" || pkg.name.starts_with("salus.")) continue;
                const fs::path raw_pkg_path(pkg.resolved_path);
                const fs::path pkg_parent = raw_pkg_path.parent_path();
                const fs::path pkg_parent_canon = fs::weakly_canonical(pkg_parent, ec);
                if (ec || pkg_parent_canon.empty()) continue;
                // Check intermediate symlink safety relative to pkg_parent when sibling ../vendor is used,
                // or strictly relative to lock_dir when inside lock_dir.
                const fs::path rel_to_lock = raw_pkg_path.lexically_relative(lock_dir);
                const bool inside_lock_dir =
                    !rel_to_lock.empty() && rel_to_lock.native().rfind("..", 0) != 0 && !rel_to_lock.is_absolute();
                const fs::path check_base = inside_lock_dir ? lock_dir : pkg_parent_canon;
                const fs::path check_target = inside_lock_dir ? raw_pkg_path : (pkg_parent_canon / raw_pkg_path.filename());
                if (pkg.name == name) {
                    if (is_safe_pkg_path(check_base, check_target) && fs::is_regular_file(raw_pkg_path, ec) && !ec) {
                        return raw_pkg_path;
                    }
                }
                if (name.size() > pkg.name.size() && name.starts_with(pkg.name) && name[pkg.name.size()] == '.') {
                    const std::string sub = name.substr(pkg.name.size() + 1);
                    const fs::path base = pkg_parent_canon;
                    const fs::path rel_sub = relative_file(sub);
                    const fs::path raw_candidate = base / rel_sub;
                    const fs::path candidate = fs::weakly_canonical(raw_candidate, ec);
                    const auto rel = candidate.lexically_relative(base);
                    const bool confined = !ec && !rel.empty() && rel.native().rfind("..", 0) != 0 && !rel.is_absolute();
                    if (confined && is_safe_pkg_path(base, raw_candidate) &&
                        fs::is_regular_file(candidate, ec) && !ec) return candidate;
                }
                if (!pkg_parent_canon.empty()) {
                    const fs::path child_lock = pkg_parent_canon / "salus.lock";
                    if (fs::is_regular_file(child_lock, ec) && !ec &&
                        !fs::is_symlink(child_lock, ec)) {
                        queue.push_back(child_lock);
                    }
                }
            }
        }
        return std::nullopt;
    }

    void require_root(const Import& imported) const {
        if (!doc_omissions_ && (imported.name == "salus" || imported.name.starts_with("salus."))) return;
        if (!root_ && (doc_omissions_ || !resolve_stdlib_file(imported.name, root_)))
            fail(imported.pos, "E_MODULE_UNSUPPORTED",
                 "a source read from standard input under a name without a directory has no module "
                 "directory, so local module `" + imported.name + "` cannot be loaded; name the buffer by its saved "
                 "path (`--stdin DIR/FILE.sal`) or check the file");
    }

    void bind_member(const Program& source, LinkedModule& link, std::uint32_t target, const Reexport& item,
                     bool publish, bool explicit_selection = true) {
        const auto& binding = item.binding();
        const std::string action = publish ? "re-export" : "selected import";
        const bool skipped = target == pending_unlinked;
        if (!skipped && !publish && reserved_selection(binding.name) &&
            !is_document_listener_selection(target, item, explicit_selection))
            fail(binding.pos, "E_NAME", "selected import `" + binding.name + "` conflicts with a built-in name");
        const auto occupied = [&](const auto& bindings) {
            const auto found = bindings.find(binding.name);
            return found != bindings.end() && (!skipped || found->second.owner != pending_unlinked);
        };
        const auto qualifier = link.imports.find(binding.name);
        if ((!skipped && member_declarations(source, binding.name).exists()) ||
            occupied(link.reexports) || occupied(link.selections) ||
            (!publish && qualifier != link.imports.end() && (!skipped || qualifier->second != pending_unlinked)))
            fail(binding.pos, "E_NAME", action + " `" + binding.name + "` conflicts with another declaration in this module");
        auto& bindings = publish ? link.reexports : link.selections;
        const auto& name = item.member.name;
        if (skipped) {
            // 이름을 직접 지정한 바인딩은 대상 모듈을 읽지 않고도 알 수 있다.
            bindings.emplace(binding.name, LinkedExport{LinkedExport::Kind::Type, target, name, target, item.member, binding.pos});
            return;
        }
        const auto& linked_target = module(target);
        const std::string child_name = linked_target.name + "." + name;
        const auto* child = publish ? nullptr : doc_module(child_name);
        const auto prior = linked_target.reexports.find(name);
        if (prior != linked_target.reexports.end()) {
            if (child && child->public_child) child_conflict(item.member, linked_target.name);
            const auto& origin = prior->second;
            bindings.emplace(binding.name, LinkedExport{origin.kind, origin.owner, origin.member, target, item.member, binding.pos});
            return;
        }
        const auto declarations = member_declarations(program(target), name);
        const bool exported_fn = declarations.public_function();
        const bool exported_type = declarations.public_type();
        if (child && child->public_child) {
            if (declarations.public_count()) child_conflict(item.member, linked_target.name);
            const auto owner = resolve(child_name, item.member.pos);
            link.imports.emplace(binding.name, owner);
            bindings.emplace(binding.name, LinkedExport{LinkedExport::Kind::Module, owner, name, target, item.member, binding.pos});
            return;
        }
        if (exported_fn && exported_type)
            fail(item.member.pos, "E_NAME", "module `" + linked_target.name + "` exports both a function and a type named `" + name + "`");
        if (declarations.public_constant() && (exported_fn || exported_type))
            fail(item.member.pos, "E_NAME", "module `" + linked_target.name + "` exports conflicting declarations named `" + name + "`");
        if (!declarations.public_count()) {
            if (declarations.concept_decl)
                fail(item.member.pos, "E_TYPE", "concept `" + name + "` in module `" + linked_target.name +
                     "` cannot be selectively " + (publish ? "re-exported" : "imported") +
                     "; import the module and qualify as `" + linked_target.name + "::" + name + "`");
            if (child || declarations.exists())
                fail(item.member.pos, "E_MODULE_PRIVATE", "`" + name + "` is private to module `" + linked_target.name +
                     (publish ? "` and cannot be re-exported" : "` and cannot be imported"));
            fail(item.member.pos, "E_NAME", "module `" + linked_target.name + "` has no member `" + name +
                 (publish ? "` to re-export" : "` to import"));
        }
        const auto kind = exported_fn ? LinkedExport::Kind::Function :
            exported_type ? LinkedExport::Kind::Type : LinkedExport::Kind::Constant;
        bindings.emplace(binding.name, LinkedExport{kind, target, name, target, item.member, binding.pos});
    }

    [[noreturn]] static void child_conflict(const FieldName& member, const std::string& parent) {
        fail(member.pos, "E_NAME", "module `" + parent + "` exports both a member and a submodule named `" + member.name + "`");
    }

    static bool reserved_selection(std::string_view name) {
        if (is_builtin_namespace(name) || is_live_handle_name(name)) return true;
        for (const std::string_view reserved : {"void", "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "usize",
                                               "f64", "f32", "bool", "char", "str", "String", "PatientId", "assert"})
            if (name == reserved) return true;
        return false;
    }

    bool is_document_listener_selection(std::uint32_t target, const Reexport& item, bool explicit_selection) const {
        if (!explicit_selection || item.binding().name != "TcpListener" || item.member.name != "TcpListener") return false;
        const auto& owner = module(target);
        if (!owner.document_fixture || owner.name != "std.net") return false;
        const auto* type = member_declarations(program(target), "TcpListener").type;
        return type && type->exported && !type->variants && !type->type_parameter;
    }

    // 공개 재수출도 와일드카드가 보는 이름에 포함한다. 정렬된 이름을 공통 바인딩 경로에
    // 전달해 충돌 검사와 정의 모듈 식별을 이름을 직접 선택할 때와 같이 적용한다.
    void select_public(const Program& source, LinkedModule& link, std::uint32_t target, Position pos) {
        std::set<std::string> names;
        const Program& imported = program(target);
        for (const auto& fn : imported.functions)
            if (fn.exported && fn.associated_type.empty()) names.insert(fn.name);
        for (const auto& type : imported.structures)
            if (type.exported) names.insert(type.name);
        for (const auto& constant : imported.constants)
            if (constant.exported) names.insert(constant.name);
        for (const auto& [name, item] : module(target).reexports) names.insert(name);
        if (doc_modules_) {
            const std::string prefix = imported.module_name + ".";
            for (const auto& [name, child] : *doc_modules_) {
                if (!child.public_child || !name.starts_with(prefix)) continue;
                const auto leaf = std::string_view(name).substr(prefix.size());
                if (leaf.find('.') == leaf.npos) names.emplace(leaf);
            }
        }
        for (const auto& name : names)
            bind_member(source, link, target, Reexport{{pos, name}, {}}, false, false);
    }

    bool is_prelude(const std::string& name) const { return prelude_ && name == prelude_->module; }
    const DocModule* doc_module(std::string_view name) const {
        if (!doc_modules_) return nullptr;
        const auto found = doc_modules_->find(name);
        return found == doc_modules_->end() ? nullptr : &found->second;
    }
    bool is_provided(const std::string& name) const {
        return is_prelude(name) || doc_module(name) ||
               (!doc_omissions_ && resolve_stdlib_file(name, root_).has_value());
    }
    bool is_unavailable_library(const std::string& name) const {
        return is_library_import(name) && name != standard_geometry_module && !is_provided(name);
    }

    bool has_module(const std::string& name) const {
        if (name.empty()) return false;
        if (name == standard_geometry_module || is_provided(name) || by_name_.contains(name)) return true;
        return !is_library_import(name) && root_ && probe_(name, source_path(name), false).present;
    }

    bool has_public_item(const std::string& parent, const std::string& name) const {
        if (parent == standard_geometry_module)
            return member_declarations(program(pending_geometry), name).public_count() != 0;
        if (const auto known = by_name_.find(parent); known != by_name_.end())
            return module(known->second).reexports.contains(name) || member_declarations(program(known->second), name).public_count();
        auto parents = probing_parents_;
        if (parents.size() >= kMaxModules || !parents.insert(parent).second) return false;
        try {
            Program declarations;
            File candidate;
            candidate.path = source_path(parent);
            auto peeked = probe_(parent, candidate.path, true);
            if (!peeked.text) return false;
            candidate.text = std::move(*peeked.text);
            const bool provided = is_provided(parent) && doc_omissions_;
            declarations = parse(candidate.text, 0, provided, doc_modules_, provided);
            if (declarations.module_name != parent) return false;
            if (!member_declarations(declarations, name).public_count() &&
                std::ranges::none_of(declarations.imports, [&](const Import& imported) {
                    return std::ranges::any_of(imported.reexports, [&](const Reexport& item) { return item.binding().name == name; });
                })) return false;
            // 선택 후보의 import도 같은 규칙으로 연결한다. 파일 번호와 진단은 이 후보에만 속한다.
            std::vector<File> files{std::move(candidate)};
            Linker trial(declarations, root_, files, read_, prelude_, false, doc_modules_, doc_omissions_, probe_, std::move(parents));
            trial.visit(0);
            return trial.module(0).reexports.contains(name) || member_declarations(declarations, name).public_count();
        } catch (const Diagnostic&) {
            // 실제로 가져오지 않은 부모의 진단을 전체 모듈 import에 붙이지 않는다.
            return false;
        }
    }

    void check_child_ambiguity(const std::string& parent, FieldName member) {
        if (const auto known = by_name_.find(parent); known != by_name_.end() && states_[known->second] == State::Visiting) {
            // 부모의 이름을 모두 바인딩한 뒤 검사한다. 연결 중인 부모를 다시 열지 않는다.
            pending_ambiguities_[known->second].push_back(std::move(member));
        } else if (has_public_item(parent, member.name)) {
            child_conflict(member, parent);
        }
    }

    std::string source_path(const std::string& name) const {
        if (is_prelude(name)) return prelude_->path;
        if (const auto* fixture = doc_module(name)) return fixture->path;
        std::error_code ec;
        if (!doc_omissions_ && (name == "salus" || name.starts_with("salus."))) {
            if (const auto std_file = resolve_stdlib_file(name, root_)) return std_file->string();
        }
        if (root_) {
            const fs::path rel = relative_file(name);
            const fs::path local = *root_ / rel;
            if (!has_symlink_in_rel(*root_, rel) && fs::is_regular_file(local, ec)) return local.string();
            if (!doc_omissions_) {
                if (const auto locked = resolve_locked_package(name, *root_)) return locked->string();
            }
        }
        if (!doc_omissions_) {
            if (const auto std_file = resolve_stdlib_file(name, root_)) return std_file->string();
        }
        return root_ ? (*root_ / relative_file(name)).string() : relative_file(name).string();
    }

    static int safety_rank(std::optional<char> cls) {
        if (!cls) return 1; // Unannotated local modules default to Class A.
        if (*cls == 'C') return 3;
        if (*cls == 'B') return 2;
        return 1;
    }

    void check_safety_class_import(const Program& source, std::uint32_t target, Position pos) {
        if (!source.safety_class || target == pending_unlinked) return;
        const Program& dep = program(target);
        if (dep.module_name == standard_geometry_module) return;
        if (target != 0 && doc_omissions_ && doc_module(dep.module_name)) return;
        if (safety_rank(source.safety_class) > safety_rank(dep.safety_class)) {
            const char src_cls = *source.safety_class;
            const char tgt_cls = dep.safety_class.value_or('A');
            fail(pos, "E_PROFILE",
                 "IEC 62304 Class " + std::string(1, src_cls) + " module `" + source.module_name +
                     "` cannot import Class " + std::string(1, tgt_cls) + " module `" + dep.module_name +
                     "` [CL-13]");
        }
    }

    void visit(std::uint32_t index) {
        states_[index] = State::Visiting;
        stack_.push_back(index);
        LinkedModule link{program(index).module_name, {}};
        link.document_fixture = index != 0 && doc_omissions_ && doc_module(link.name);
        link.safety_class = program(index).safety_class;
        std::map<std::string, std::size_t> seen; // 한정자 → 이 파일의 import 순번
        const std::size_t count = program(index).imports.size();
        for (std::size_t i = 0; i < count; ++i) {
            // 재귀 중 libraries_가 늘어도 Program 객체 자체는 옮겨지지 않는다.
            const Program& source = program(index);
            const Import& imported = source.imports[i];
            const std::string& name = imported.name;
            const std::string parent = parent_of(name);
            const bool geometry_item = parent == standard_geometry_module && !imported.selective() && imported.reexports.empty();
            const bool skipped = standard_only_ && name != standard_geometry_module && !geometry_item;
            const bool library = is_unavailable_library(name);
            if (!imported.reexports.empty() || imported.selective()) {
                if (library) {
                    if (skipped) continue;
                    fail(imported.pos, "E_MODULE_UNSUPPORTED", "selected imports are only supported for local modules; no member list for `" + name + "` is available");
                }
                if (!skipped && !is_provided(name) && name != standard_geometry_module) require_root(imported);
                const auto target = skipped ? pending_unlinked : resolve(name, imported.pos);
                check_safety_class_import(source, target, imported.pos);
                for (const auto& item : imported.reexports) bind_member(source, link, target, item, true);
                for (const auto& item : imported.selections) bind_member(source, link, target, item, false);
                if (imported.wildcard && !skipped) select_public(source, link, target, imported.pos);
                continue;
            }
            const bool parent_exists = !skipped && has_module(parent);
            const std::string member(name.substr(parent.size() + (parent.empty() ? 0 : 1)));
            if (parent_exists && !has_module(name)) {
                const auto target = resolve(parent, imported.pos);
                check_safety_class_import(source, target, imported.pos);
                bind_member(source, link, target, {{imported.member_pos, member}, {imported.alias_pos, imported.alias}}, false);
                continue;
            }
            const Position qualifier_pos = imported.alias.empty() ? imported.pos : imported.alias_pos;
            const std::string qualifier(imported.qualifier());
            const auto selection = link.selections.find(qualifier);
            if (!library && selection != link.selections.end() && (!skipped || selection->second.owner != pending_unlinked))
                fail(qualifier_pos, "E_MODULE_QUALIFIER", "module qualifier `" + qualifier + "` conflicts with a selected import");
            // 내장 라이브러리 import끼리는 시제품이 해석하지 않으므로 기존처럼 겹쳐도 된다.
            const auto prior = seen.find(qualifier);
            if (prior != seen.end()) {
                const Import& earlier = source.imports[prior->second];
                if (!(skipped && earlier.name != standard_geometry_module) &&
                    !(library && is_unavailable_library(earlier.name)))
                    fail(qualifier_pos, "E_MODULE_QUALIFIER",
                         import_text(imported) + " reuses the qualifier `" + qualifier + "` of " +
                             import_text(earlier) + " on line " + std::to_string(earlier.pos.line) +
                             "; choose a distinct local import alias with `as`");
            }
            seen.emplace(qualifier, i);
            if (library) continue;
            if (skipped) {
                link.imports.emplace(qualifier, pending_unlinked);
                continue;
            }
            if (is_builtin_namespace(qualifier)) {
                fail(qualifier_pos, "E_MODULE_QUALIFIER",
                     "the qualifier `" + qualifier + "` of local module `" + name +
                         "` is a built-in namespace; choose another import alias with `as`");
            }
            if (declares_type(source, qualifier)) {
                fail(qualifier_pos, "E_MODULE_QUALIFIER",
                     "the qualifier `" + qualifier + "` of " + import_text(imported) +
                         " is also a struct or enum declared in this file; choose another import alias with `as`");
            }
            if (std::ranges::find(source.constants, qualifier, &Constant::name) != source.constants.end())
                fail(qualifier_pos, "E_MODULE_QUALIFIER",
                     "the module qualifier `" + qualifier + "` is also a constant declared in this file");
            if (!is_provided(name) && name != standard_geometry_module) require_root(imported);
            const auto target = resolve(name, imported.pos);
            check_safety_class_import(source, target, imported.pos);
            if (parent_exists) check_child_ambiguity(parent, {imported.member_pos, member});
            link.imports.emplace(qualifier, target);
        }
        if (standard_only_) {
            std::erase_if(link.imports, [](const auto& entry) { return entry.second == pending_unlinked; });
            const auto unlinked = [](const auto& entry) { return entry.second.owner == pending_unlinked; };
            std::erase_if(link.selections, unlinked);
            std::erase_if(link.reexports, unlinked);
        }
        if (auto checks = pending_ambiguities_.extract(index); checks) {
            for (const auto& member : checks.mapped()) {
                if (link.reexports.contains(member.name) || member_declarations(program(index), member.name).public_count())
                    child_conflict(member, link.name);
            }
        }
        modules_[index] = std::move(link);
        stack_.pop_back();
        states_[index] = State::Done;
    }

    std::uint32_t resolve(const std::string& name, Position at) {
        if (name == standard_geometry_module) {
            uses_geometry_ = true;
            return pending_geometry;
        }
        if (const auto known = by_name_.find(name); known != by_name_.end()) {
            if (states_[known->second] == State::Visiting) {
                std::string cycle;
                const auto start = std::ranges::find(stack_, known->second);
                for (auto it = start; it != stack_.end(); ++it) cycle += "`" + program(*it).module_name + "` -> ";
                fail(at, "E_MODULE_CYCLE",
                     "import cycle " + cycle + "`" + name + "`; move the shared functions into a module that both can import");
            }
            return known->second;
        }
        if (files_.size() >= kMaxModules) {
            fail(at, "E_MODULE_UNSUPPORTED",
                 "a program can link at most " + std::to_string(kMaxModules) + " source files");
        }
        const bool prelude = is_prelude(name);
        const auto* fixture = doc_module(name);
        const std::string path = source_path(name);
        auto text = probing_parents_.empty() ? read_(path) : probe_(name, path, true).text;
        if (!text) {
            const bool stdlib_import = !prelude && !fixture && (name == "salus" || name.starts_with("salus."));
            fail(at, "E_MODULE_NOT_FOUND",
                 "cannot read module `" + name + "` from `" + path +
                     (prelude ? "`; check the path passed to --doc-prelude"
                              : fixture ? "`; check the path passed to --doc-module"
                                        : stdlib_import
                                              ? "`; standard library modules (`salus.*`) are loaded from "
                                                "`SALUS_STDLIB_DIR`, `SALUS_HOME`, or `share/salus/stdlib` next to "
                                                "the `salus` binary (keep `bin/` and `share/salus/` together when "
                                                "installing a release archive, run `install.sh`, or set "
                                                "`SALUS_STDLIB_DIR`)"
                                              : "`; local modules are found relative to the directory of the entry source"));
        }
        const auto index = static_cast<std::uint32_t>(files_.size());
        files_.push_back({path, std::move(*text), name});
        const bool documentation = (prelude || fixture) && doc_omissions_;
        libraries_.push_back(std::make_unique<Program>(parse(files_.back().text, index,
                                                            documentation, doc_modules_, documentation)));
        modules_.emplace_back();
        states_.push_back(State::New);
        const Program& library = *libraries_.back();
        if (library.module_name != name) {
            fail(library.module_pos, "E_MODULE_NAME",
                 "this file is imported as `" + name + "` and must declare `module " + name + ";`, not `module " +
                     library.module_name + ";`");
        }
        by_name_.emplace(name, index);
        if (prelude) entry_.doc_prelude = index;
        visit(index);
        return index;
    }

    Program& entry_;
    const std::optional<fs::path>& root_;
    std::vector<File>& files_;
    const Reader& read_;
    const DocPrelude* prelude_;
    const bool standard_only_;
    const DocModules* doc_modules_;
    bool doc_omissions_;
    Prober probe_;
    std::set<std::string> probing_parents_;
    std::map<std::uint32_t, std::vector<FieldName>> pending_ambiguities_;
    std::vector<std::unique_ptr<Program>> libraries_; // 번호 1부터의 모듈이다.
    std::vector<LinkedModule> modules_;
    std::vector<State> states_;
    std::vector<std::uint32_t> stack_;
    std::map<std::string, std::uint32_t> by_name_;
    bool uses_geometry_ = false;
};

fs::path find_on_path(const fs::path& binary) {
    if (binary.empty() || binary.has_parent_path()) return {};
    const char* path_env = std::getenv("PATH");
    if (!path_env || !*path_env) return {};
    std::error_code ec;
    const std::string paths(path_env);
#ifdef _WIN32
    constexpr char sep = ';';
#else
    constexpr char sep = ':';
#endif
    for (std::size_t start = 0; start <= paths.size();) {
        const auto end = paths.find(sep, start);
        const fs::path cand = fs::path(paths.substr(start, end - start)) / binary;
#ifdef _WIN32
        const bool executable = fs::is_regular_file(cand, ec) && !ec;
#else
        const bool executable = fs::is_regular_file(cand, ec) && !ec && ::access(cand.c_str(), X_OK) == 0;
#endif
        if (executable) return cand;
        ec.clear();
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return {};
}

} // namespace

void link(Program& entry, const std::optional<fs::path>& root, std::vector<File>& files) {
    link(entry, root, files, [](const std::string& path) { return cli::read_file(path); });
}

void link(Program& entry, const std::optional<fs::path>& root, std::vector<File>& files, const Reader& read,
          const Prober& probe) {
    Linker(entry, root, files, read, nullptr, false, nullptr, false, probe).run();
}

void link_doc(Program& entry, const std::optional<fs::path>& root, std::vector<File>& files,
              const std::optional<DocPrelude>& prelude, const DocModules& doc_modules, bool doc_omissions) {
    const Reader read = [](const std::string& path) { return cli::read_file(path); };
    Linker(entry, root, files, read, prelude ? &*prelude : nullptr, false, &doc_modules, doc_omissions).run();
}

Program load(const std::string& path, std::string text, const std::optional<std::string>& root,
             std::vector<File>& files) {
    files.assign(1, File{path, std::move(text), {}});
    Program program = parse(files.front().text);
    link(program, root ? fs::path(*root) : fs::path(path).parent_path(), files);
    return program;
}

std::optional<Position> first_local_import(const Program& program) {
    for (const auto& imported : program.imports)
        if (!is_library_import(imported.name)) return imported.pos;
    return std::nullopt;
}

bool imports_standard_geometry(const Program& program) {
    return std::ranges::any_of(program.imports, [](const Import& item) {
        return item.name == standard_geometry_module || (!item.selective() && item.reexports.empty() &&
                                                         parent_of(item.name) == standard_geometry_module);
    });
}

// 편집 버퍼·콘솔·과거 Git 소스는 로컬 모듈의 파일 집합을 갖지 않을 수 있다.
// 내장 geometry만 연결하고 로컬 import의 일반 진단과 해석은 기존 경로에 맡긴다.
void link_standard(Program& program) {
    if (program.standard_geometry || !imports_standard_geometry(program)) return;
    std::vector<File> files(1);
    const Reader no_files = [](const std::string&) { return std::nullopt; };
    Linker(program, std::nullopt, files, no_files, nullptr, true).run();
}

const LinkedExport* selected_member(const std::vector<LinkedModule>& graph, std::uint32_t file,
                                    const std::string& name) {
    if (graph.empty()) return nullptr;
    const auto& selections = graph.at(file).selections;
    const auto found = selections.find(name);
    return found == selections.end() ? nullptr : &found->second;
}

std::pair<std::uint32_t, std::string> member_origin(const std::vector<LinkedModule>& graph, std::uint32_t module,
                                                   const std::string& name, LinkedExport::Kind kind) {
    const auto& exports = graph.at(module).reexports;
    if (const auto found = exports.find(name); found != exports.end() && found->second.kind == kind)
        return {found->second.owner, found->second.member};
    return {module, name};
}

std::string digest(const std::vector<File>& files) {
    if (files.size() == 1) return replay::source_digest(files.front().text);
    // 소스 경계를 길이로 표시해, 내용을 다른 파일로 옮긴 경우도 다른 프로그램으로 식별한다.
    std::string framed = "salus-linked-sources-v1\n";
    for (const File& file : files) framed += std::to_string(file.text.size()) + ':' + file.text;
    return replay::source_digest(framed);
}

const std::string& path_of(const std::vector<File>& files, const Diagnostic& d, const std::string& fallback) {
    return d.pos.file < files.size() ? files[d.pos.file].path : fallback;
}

std::filesystem::path resolve_invoked_executable(const std::filesystem::path& compiler_binary) {
    if (compiler_binary.empty()) return {};
    fs::path invoked = compiler_binary;
    if (!invoked.has_parent_path()) {
        invoked = find_on_path(compiler_binary);
        if (invoked.empty()) return {};
    }
    std::error_code ec;
    const fs::path abs = fs::absolute(invoked, ec);
    return (!ec && !abs.empty()) ? abs.lexically_normal() : invoked.lexically_normal();
}

std::filesystem::path resolve_self_executable(const std::filesystem::path& compiler_binary) {
    std::error_code ec;
    fs::path self_path;
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            self_path = fs::path(buf.c_str());
        }
    }
#elif defined(_WIN32)
    std::wstring buf(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len > 0 && len < buf.size()) {
        buf.resize(len);
        self_path = fs::path(buf);
    }
#else
    const fs::path proc_exe = fs::read_symlink("/proc/self/exe", ec);
    if (!ec && !proc_exe.empty()) self_path = proc_exe;
    ec.clear();
#endif
    if (self_path.empty()) {
        self_path = compiler_binary;
        if (!compiler_binary.has_parent_path()) {
            const fs::path cand = find_on_path(compiler_binary);
            if (!cand.empty()) self_path = cand;
        }
    }
    const fs::path resolved = fs::weakly_canonical(self_path, ec);
    return (!ec && !resolved.empty()) ? resolved : self_path;
}

void set_compiler_path(const std::filesystem::path& compiler_binary) {
    const fs::path resolved = resolve_self_executable(compiler_binary);
    if (resolved.has_parent_path()) {
        compiler_binary_dir() = resolved.parent_path();
    }
    const fs::path invoked = resolve_invoked_executable(compiler_binary);
    if (invoked.has_parent_path()) {
        compiler_invoked_dir() = invoked.parent_path();
    }
}

std::optional<std::filesystem::path> find_stdlib_file(
    const std::string& name, const std::optional<std::filesystem::path>& root) {
    if (!name.starts_with("salus.")) return std::nullopt;
    const fs::path mod_rel = relative_file(name);
    std::optional<fs::path> found;
    std::error_code ec;
    for_each_stdlib_root(root, [&](const fs::path& check_base, const fs::path& stdlib_rel, bool allow_root_symlink) {
        if (allow_root_symlink) {
            const fs::path stdlib_dir = stdlib_rel.empty() ? check_base : check_base / stdlib_rel;
            const fs::path canon_root = fs::canonical(stdlib_dir, ec);
            if (ec || !fs::is_directory(canon_root, ec) || ec) {
                ec.clear();
                return false;
            }
            const fs::path candidate = canon_root / mod_rel;
            if (!has_symlink_in_rel(canon_root, mod_rel) && fs::is_regular_file(candidate, ec) && !ec) {
                found = candidate;
                return true;
            }
            ec.clear();
            return false;
        }
        const fs::path full_rel = stdlib_rel.empty() ? mod_rel : stdlib_rel / mod_rel;
        const fs::path candidate = check_base / full_rel;
        if (!has_symlink_in_rel(check_base, full_rel) && fs::is_regular_file(candidate, ec) && !ec) {
            found = candidate;
            return true;
        }
        ec.clear();
        return false;
    });
    return found;
}

std::vector<std::string> list_stdlib_modules(const std::optional<std::filesystem::path>& root) {
    std::vector<std::string> names;
    std::error_code ec;
    for_each_stdlib_root(root, [&](const fs::path& check_base, const fs::path& stdlib_rel, bool allow_root_symlink) {
        fs::path resolved_base = check_base;
        fs::path salus_rel = stdlib_rel.empty() ? fs::path("salus") : stdlib_rel / "salus";
        if (allow_root_symlink) {
            const fs::path stdlib_dir = stdlib_rel.empty() ? check_base : check_base / stdlib_rel;
            const fs::path canon_root = fs::canonical(stdlib_dir, ec);
            if (ec || !fs::is_directory(canon_root, ec) || ec) {
                ec.clear();
                return false;
            }
            resolved_base = canon_root;
            salus_rel = fs::path("salus");
        }
        const fs::path salus_dir = resolved_base / salus_rel;
        if (has_symlink_in_rel(resolved_base, salus_rel) || !fs::is_directory(salus_dir, ec) || ec) {
            ec.clear();
            return false;
        }
        std::vector<std::string> found;
        for (auto it = fs::directory_iterator(salus_dir, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code fec;
            const auto& p = it->path();
            if (it->is_symlink(fec) || fec) continue;
            if (!it->is_regular_file(fec) || fec) continue;
            if (p.extension() == ".sal") found.push_back(p.stem().string());
        }
        if (found.empty()) return false;
        std::ranges::sort(found);
        found.erase(std::unique(found.begin(), found.end()), found.end());
        names = std::move(found);
        return true;
    });
    return names;
}

} // namespace salus::modules
