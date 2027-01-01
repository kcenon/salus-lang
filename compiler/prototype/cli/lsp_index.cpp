#include "lsp_internal.hpp"
#include "cli_file.hpp"
#include "editor_text.hpp"
#include "format.hpp"
#include "navigation.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include "version.hpp"

#include <functional>

namespace salus::cli::lsp_detail {

const std::pair<const std::string, LspSession::CachedDoc>* find_canonical_open_doc(
    const LspSession& session, const std::string& target_key,
    const std::string* pinned_uri) {
    if (pinned_uri && canonical_uri_key(*pinned_uri) == target_key) {
        if (const auto it = session.docs.find(*pinned_uri); it != session.docs.end()) {
            return &*it;
        }
    }
    const std::pair<const std::string, LspSession::CachedDoc>* best = nullptr;
    for (const auto& entry : session.docs) {
        if (canonical_uri_key(entry.first) != target_key) continue;
        if (!best) {
            best = &entry;
            continue;
        }
        if (entry.second.rev != best->second.rev) {
            if (entry.second.rev > best->second.rev) best = &entry;
            continue;
        }
        if (entry.first < best->first) best = &entry;
    }
    return best;
}

bool is_same_or_under_key(std::string_view file_key, std::string_view dir_key) {
    if (dir_key.empty()) return false;
    if (file_key == dir_key) return true;
    if (file_key.size() > dir_key.size() && file_key.starts_with(dir_key)) {
        return dir_key.back() == '/' || file_key[dir_key.size()] == '/';
    }
    return false;
}

std::optional<LspSession::CachedManifest> resolve_project_for(
    LspSession& session, const std::filesystem::path& file_path) {
    std::error_code ec;
    std::filesystem::path dir =
        std::filesystem::is_directory(file_path, ec) ? file_path : file_path.parent_path();
    if (dir.empty()) return std::nullopt;
    const std::string file_key = normalize_path_key(file_path);
    const std::optional<std::string> ws_key =
        session.workspace_root ? std::optional<std::string>(normalize_path_key(*session.workspace_root))
                               : std::nullopt;

    for (int depth = 0; depth < 16 && !dir.empty(); ++depth) {
        std::vector<std::filesystem::path> manifests;
        for (auto it = std::filesystem::directory_iterator(dir, ec);
             !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file(ec) && it->path().extension() == ".salproj") {
                manifests.push_back(it->path());
            }
        }
        ec.clear();
        std::sort(manifests.begin(), manifests.end());
        for (const auto& mp : manifests) {
            const std::string mkey = normalize_path_key(mp);
            const auto mtime = std::filesystem::last_write_time(mp, ec);
            if (ec) {
                ec.clear();
                continue;
            }
            LspSession::CachedManifest* cached = nullptr;
            if (const auto cit = session.manifest_cache.find(mkey);
                cit != session.manifest_cache.end() && cit->second.mtime == mtime) {
                cached = &cit->second;
            } else {
                LspSession::CachedManifest entry;
                entry.mtime = mtime;
                entry.project_dir = mp.parent_path();
                entry.manifest_key = mkey;
                try {
                    const auto m = salus::project::load(mp.string());
                    if (!m.entry.empty()) {
                        std::filesystem::path ep(m.entry);
                        if (ep.is_relative()) ep = mp.parent_path() / ep;
                        entry.entry_file_key = normalize_path_key(ep);
                    }
                    const std::string root_str = salus::project::module_root(m);
                    entry.entry_dir = root_str.empty() ? mp.parent_path() : std::filesystem::path(root_str);
                    entry.entry_dir_key = normalize_path_key(entry.entry_dir);
                    if (!m.checks.empty()) {
                        entry.checks_path = std::filesystem::path(m.checks);
                        entry.checks_key = normalize_path_key(entry.checks_path);
                    }
                    if (m.requirements && !m.requirements->empty()) {
                        entry.requirements_path = std::filesystem::path(*m.requirements);
                    }
                    entry.valid = true;
                } catch (...) {
                    entry.valid = false;
                }
                cached = &session.manifest_cache.insert_or_assign(mkey, std::move(entry)).first->second;
            }
            if (!cached->valid) continue;
            if (file_key == cached->manifest_key || is_same_or_under_key(file_key, cached->entry_dir_key) ||
                (!cached->checks_key.empty() && is_same_or_under_key(file_key, cached->checks_key))) {
                return *cached;
            }
        }
        const std::string dir_key = normalize_path_key(dir);
        if (ws_key && dir_key == *ws_key) break;
        const auto parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return std::nullopt;
}

std::shared_ptr<const salus::Program> get_parsed_program(
    LspSession& session, const std::string& uri, const std::string& text) {
    const auto it = session.docs.find(uri);
    if (it != session.docs.end() && it->second.parsed_rev == it->second.rev && it->second.parsed_program) {
        return it->second.parsed_program;
    }
    try {
        auto prog = std::make_shared<salus::Program>(salus::parse(text));
        if (it != session.docs.end()) {
            it->second.parsed_program = prog;
            it->second.parsed_rev = it->second.rev;
        }
        return prog;
    } catch (...) {
        return nullptr;
    }
}

std::filesystem::path module_relative_file(std::string_view mod_name) {
    std::filesystem::path rel;
    std::size_t start = 0;
    while (start <= mod_name.size()) {
        const auto dot = mod_name.find('.', start);
        const std::size_t len = dot == std::string_view::npos ? (mod_name.size() - start) : (dot - start);
        if (len > 0) rel /= mod_name.substr(start, len);
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    rel += ".sal";
    return rel;
}

std::optional<std::filesystem::path> module_root_for(
    LspSession& session, std::string_view uri,
    const std::optional<std::filesystem::path>& fallback,
    const std::string* pinned_uri) {
    if (const auto p = uri_to_path(uri)) {
        if (const auto proj = resolve_project_for(session, *p)) {
            if (!proj->entry_dir.empty()) return proj->entry_dir;
        }
        const std::string target_key = normalize_path_key(*p);
        std::shared_ptr<const salus::Program> prog;
        std::optional<std::string> source_text;
        bool in_open_docs = false;
        if (const auto exact = session.docs.find(std::string(uri)); exact != session.docs.end()) {
            in_open_docs = true;
            source_text = exact->second.text;
            prog = get_parsed_program(session, exact->first, exact->second.text);
        } else if (const auto* best_doc = find_canonical_open_doc(session, target_key, pinned_uri)) {
            in_open_docs = true;
            source_text = best_doc->second.text;
            prog = get_parsed_program(session, best_doc->first, best_doc->second.text);
        }
        if (!in_open_docs) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(*p, ec) && !ec) {
                const auto mtime = std::filesystem::last_write_time(*p, ec);
                const auto cit = session.module_cache.find(target_key);
                if (cit != session.module_cache.end() && !ec && cit->second.mtime == mtime) {
                    prog = cit->second.program;
                    source_text = cit->second.text;
                } else if (const auto disk_text = salus::cli::read_file(p->string())) {
                    source_text = *disk_text;
                    try {
                        auto parsed = std::make_shared<salus::Program>(salus::parse(*disk_text));
                        if (!ec) {
                            session.module_cache[target_key] = LspSession::CachedModule{mtime, *disk_text, parsed};
                        }
                        prog = std::move(parsed);
                    } catch (...) {
                    }
                }
            }
        }
        std::string mod_name;
        if (prog && !prog->module_name.empty()) {
            mod_name = prog->module_name;
        } else if (source_text) {
            const std::string masked = salus::formatting::mask_non_code(*source_text);
            std::size_t k = 0;
            while (k < masked.size() && is_ascii_ws(masked[k])) ++k;
            if (std::string_view(masked).substr(k).starts_with("module")) {
                k += 6;
                if (k < masked.size() && is_ascii_ws(masked[k])) {
                    while (k < masked.size() && is_ascii_ws(masked[k])) ++k;
                    std::size_t end = k;
                    while (end < masked.size() && (is_ident_char(masked[end]) || masked[end] == '.')) ++end;
                    if (end > k && end < masked.size()) {
                        std::size_t after = end;
                        while (after < masked.size() && is_ascii_ws(masked[after])) ++after;
                        if (after < masked.size() && masked[after] == ';') {
                            mod_name = masked.substr(k, end - k);
                        }
                    }
                }
            }
        }
        if (mod_name.find('.') != std::string::npos) {
            const auto rel = module_relative_file(mod_name).lexically_normal();
            const auto norm_p = p->lexically_normal();
            std::vector<std::filesystem::path> r_parts;
            for (const auto& c : rel) r_parts.push_back(c);
            std::vector<std::filesystem::path> p_parts;
            for (const auto& c : norm_p) p_parts.push_back(c);
            if (!r_parts.empty() && r_parts.size() < p_parts.size() &&
                std::equal(r_parts.rbegin(), r_parts.rend(), p_parts.rbegin())) {
                std::filesystem::path stripped = norm_p;
                for (std::size_t i = 0; i < r_parts.size(); ++i) {
                    stripped = stripped.parent_path();
                }
                if (!stripped.empty()) return stripped;
            }
        }
        if (p->has_parent_path()) return p->parent_path();
    }
    return fallback ? fallback : session.workspace_root;
}

std::optional<std::filesystem::path> workspace_scan_root(LspSession& session, std::string_view uri) {
    if (session.workspace_root) return session.workspace_root;
    if (const auto p = uri_to_path(uri)) {
        if (const auto proj = resolve_project_for(session, *p)) {
            if (!proj->project_dir.empty()) return proj->project_dir;
        }
        if (p->has_parent_path()) return p->parent_path();
    }
    return std::nullopt;
}

salus::modules::Reader make_doc_reader(const LspSession& session) {
    std::unordered_map<std::string, std::string> open_by_path;
    open_by_path.reserve(session.docs.size() * 2);
    std::unordered_map<std::string, const std::pair<const std::string, LspSession::CachedDoc>*> best_by_key;
    for (const auto& entry : session.docs) {
        if (const auto p = uri_to_path(entry.first)) {
            const std::string key = normalize_path_key(*p);
            const auto [it, inserted] = best_by_key.emplace(key, &entry);
            if (!inserted) {
                if (entry.second.rev != it->second->second.rev) {
                    if (entry.second.rev > it->second->second.rev) it->second = &entry;
                } else if (entry.first < it->second->first) {
                    it->second = &entry;
                }
            }
        }
    }
    for (const auto& [key, entry] : best_by_key) {
        open_by_path.emplace(key, entry->second.text);
        if (const auto p = uri_to_path(entry->first)) {
            open_by_path.emplace(p->lexically_normal().generic_string(), entry->second.text);
        }
    }
    return [open_by_path = std::move(open_by_path)](const std::string& raw_path) -> std::optional<std::string> {
        const std::filesystem::path p(raw_path);
        if (const auto it = open_by_path.find(normalize_path_key(p)); it != open_by_path.end()) {
            return it->second;
        }
        if (const auto it = open_by_path.find(p.lexically_normal().generic_string()); it != open_by_path.end()) {
            return it->second;
        }
        return salus::cli::read_file(raw_path);
    };
}

bool same_document_uri(std::string_view a, std::string_view b) {
    if (a == b) return true;
    const auto pa = uri_to_path(a);
    const auto pb = uri_to_path(b);
    return pa && pb && normalize_path_key(*pa) == normalize_path_key(*pb);
}

std::string resolve_open_or_file_uri(const LspSession& session, const std::filesystem::path& p) {
    const std::string key = normalize_path_key(p);
    if (const auto* best = find_canonical_open_doc(session, key)) return best->first;
    return path_to_uri(p, false);
}

std::vector<std::filesystem::path> module_candidate_paths(
    const LspSession& session, const std::string& mod_name,
    const std::optional<std::filesystem::path>& root, bool allow_workspace_fallback = true) {
    std::vector<std::filesystem::path> candidates;
    if (mod_name.empty()) return candidates;
    if (mod_name.starts_with("salus.")) {
        if (const auto p = salus::modules::find_stdlib_file(mod_name, root ? root : session.workspace_root)) {
            candidates.push_back(*p);
        }
    } else if (!salus::is_library_import(mod_name)) {
        const std::filesystem::path rel = module_relative_file(mod_name);
        if (root) candidates.push_back(*root / rel);
        if (allow_workspace_fallback && session.workspace_root && session.workspace_root != root) {
            candidates.push_back(*session.workspace_root / rel);
        }
    }
    return candidates;
}

bool module_file_exists(
    const LspSession& session, const std::string& mod_name,
    const std::optional<std::filesystem::path>& root,
    bool allow_workspace_fallback = true, const std::string* pinned_uri = nullptr) {
    for (const auto& cand : module_candidate_paths(session, mod_name, root, allow_workspace_fallback)) {
        const std::string key = normalize_path_key(cand);
        if (find_canonical_open_doc(session, key, pinned_uri) != nullptr) return true;
        std::error_code ec;
        if (std::filesystem::is_regular_file(cand, ec) && !ec) return true;
    }
    return false;
}

std::optional<ResolvedModuleView> resolve_imported_module(
    LspSession& session, const std::string& mod_name, const std::optional<std::filesystem::path>& root,
    bool allow_workspace_fallback, const std::string* pinned_uri) {
    if (mod_name.empty()) return std::nullopt;
    const auto candidates = module_candidate_paths(session, mod_name, root, allow_workspace_fallback);

    for (const auto& cand : candidates) {
        const std::string key = normalize_path_key(cand);
        // Prefer canonical open buffer in session.docs (pinned requesting URI if same file, else highest rev).
        if (const auto* best = find_canonical_open_doc(session, key, pinned_uri)) {
            if (auto prog = get_parsed_program(session, best->first, best->second.text)) {
                return ResolvedModuleView{best->first, cand.string(), best->second.text, std::move(prog)};
            }
            return std::nullopt;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(cand, ec) || ec) continue;
        const auto mtime = std::filesystem::last_write_time(cand, ec);
        if (!ec) {
            if (const auto cit = session.module_cache.find(key);
                cit != session.module_cache.end() && cit->second.mtime == mtime && cit->second.program) {
                return ResolvedModuleView{path_to_uri(cand), cand.string(), cit->second.text, cit->second.program};
            }
        }
        const auto text = salus::cli::read_file(cand.string());
        if (!text) continue;
        try {
            auto prog = std::make_shared<salus::Program>(salus::parse(*text));
            LspSession::CachedModule entry{mtime, *text, prog};
            session.module_cache[key] = entry;
            return ResolvedModuleView{path_to_uri(cand), cand.string(), entry.text, std::move(prog)};
        } catch (...) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

ParsedImports parse_import_info(LspSession& session, const std::string& uri, const std::string& text,
                                const std::string* pinned_uri) {
    ParsedImports info;
    if (const auto prog = get_parsed_program(session, uri, text)) {
        const auto root = module_root_for(session, uri, session.workspace_root, pinned_uri);
        const std::string* active_pin = pinned_uri ? pinned_uri : &uri;
        for (const auto& imp : prog->imports) {
            if (!imp.selective() && imp.reexports.empty()) {
                const auto dot = imp.name.rfind('.');
                if (dot != std::string::npos) {
                    const std::string parent = imp.name.substr(0, dot);
                    const std::string member = imp.name.substr(dot + 1);
                    const bool local_mod = module_file_exists(session, imp.name, root, false, active_pin);
                    const bool local_parent =
                        !local_mod && module_file_exists(session, parent, root, false, active_pin);
                    if (local_parent ||
                        (!local_mod && !module_file_exists(session, imp.name, root, true, active_pin) &&
                         module_file_exists(session, parent, root, true, active_pin))) {
                        info.selections.push_back(
                            {parent, member, imp.alias.empty() ? member : imp.alias,
                             false, !imp.alias.empty(), imp.member_pos, imp.alias_pos});
                        continue;
                    }
                }
                info.aliases[std::string(imp.qualifier())] = imp.name;
            } else if (!imp.alias.empty()) {
                info.aliases[imp.alias] = imp.name;
            }
            for (const auto& sel : imp.selections) {
                info.selections.push_back(
                    {imp.name, sel.member.name, sel.binding().name, false,
                     !sel.alias.name.empty(), sel.member.pos, sel.alias.pos});
            }
            for (const auto& rx : imp.reexports) {
                info.selections.push_back(
                    {imp.name, rx.member.name, rx.binding().name, true,
                     !rx.alias.name.empty(), rx.member.pos, rx.alias.pos});
            }
            if (imp.wildcard) info.wildcards.push_back(imp.name);
        }
        return info;
    }
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) continue;
        std::string_view sv(line.data() + first, line.size() - first);
        if (sv.starts_with("export ")) {
            sv.remove_prefix(7);
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
        }
        if (!sv.starts_with("import ") && !sv.starts_with("import\t")) continue;
        sv.remove_prefix(6);
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
        const auto semi = sv.find(';');
        if (semi != std::string_view::npos) sv = sv.substr(0, semi);
        std::size_t mod_end = 0;
        while (mod_end < sv.size() && (is_ident_char(sv[mod_end]) || sv[mod_end] == '.')) ++mod_end;
        if (mod_end == 0) continue;
        const std::string mod(sv.substr(0, mod_end));
        if (mod_end < sv.size() && sv[mod_end] == '{') continue;
        std::string alias = mod;
        if (const auto dot = mod.rfind('.'); dot != std::string::npos) alias = mod.substr(dot + 1);
        std::string_view rest = sv.substr(mod_end);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
        if (rest.starts_with("as ") || rest.starts_with("as\t")) {
            rest.remove_prefix(2);
            while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
            std::size_t aend = 0;
            while (aend < rest.size() && is_ident_char(rest[aend])) ++aend;
            if (aend > 0) alias = std::string(rest.substr(0, aend));
        }
        info.aliases[alias] = mod;
    }
    return info;
}

std::unordered_map<std::string, std::string> parse_import_aliases(
    LspSession& session, const std::string& uri, const std::string& text) {
    return parse_import_info(session, uri, text).aliases;
}

std::optional<std::pair<std::string, std::string>> qualified_ident_at(
    const std::string& text, std::int64_t line_idx, std::int64_t ch_idx, const std::string* masked_text) {
    const std::string line = line_at(text, line_idx);
    if (line.empty() || ch_idx < 0) return std::nullopt;
    const std::string owned_masked = masked_text ? std::string{} : salus::formatting::mask_non_code(text);
    const std::string& masked = masked_text ? *masked_text : owned_masked;
    if (masked.size() != text.size()) return std::nullopt;
    std::size_t pos = std::min(utf16_pos_to_offset(text, line_idx, ch_idx), masked.size());
    if (pos == masked.size() || !is_ident_or_utf8(masked[pos])) {
        if (pos > 0 && is_ident_or_utf8(masked[pos - 1])) --pos;
        else return std::nullopt;
    }
    std::size_t id_start = pos;
    while (id_start > 0 && is_ident_or_utf8(masked[id_start - 1])) --id_start;
    std::size_t id_end = pos;
    while (id_end < masked.size() && is_ident_or_utf8(masked[id_end])) ++id_end;
    if (id_end <= id_start) return std::nullopt;

    std::size_t p = id_start;
    while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
    if (p < 2 || masked[p - 1] != ':' || masked[p - 2] != ':') return std::nullopt;
    p -= 2;
    while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
    if (p == 0 || !is_ident_or_utf8(masked[p - 1])) return std::nullopt;
    std::size_t qual_end = p;
    std::size_t qual_start = qual_end;
    while (qual_start > 0 && is_ident_or_utf8(masked[qual_start - 1])) --qual_start;
    if (qual_end <= qual_start) return std::nullopt;
    if (preceded_by_member_sep(masked, qual_start)) return std::nullopt;
    return std::make_pair(masked.substr(qual_start, qual_end - qual_start),
                          masked.substr(id_start, id_end - id_start));
}

std::string make_completion_item(const std::string& label, int kind, const std::string& detail = {}) {
    std::string out = "{\"label\":" + salus::editor::json_quoted(label) + ",\"kind\":" + std::to_string(kind);
    if (!detail.empty()) out += ",\"detail\":" + salus::editor::json_quoted(detail);
    out.push_back('}');
    return out;
}

bool starts_with_icase(std::string_view text, std::string_view prefix) {
    if (prefix.size() > text.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

std::string inspect_document_json(LspSession& session, const std::string& uri, const std::string& text) {
    const auto doc_it = session.docs.find(uri);
    if (doc_it != session.docs.end() && doc_it->second.inspect_rev == session.global_rev &&
        !doc_it->second.cached_inspect_json.empty()) {
        return doc_it->second.cached_inspect_json;
    }
    std::ostringstream os;
    try {
        salus::navigation::inspect(text, os, module_root_for(session, uri, session.workspace_root));
    } catch (...) {
        return "{\"symbols\":[],\"occurrences\":[]}";
    }
    const std::string json_out = os.str();
    if (doc_it != session.docs.end()) {
        doc_it->second.cached_inspect_json = json_out;
        doc_it->second.inspect_rev = session.global_rev;
    }
    return json_out;
}

std::string format_fn_detail(const salus::Function& fn, std::string_view display_name = {}) {
    std::string sig = "fn ";
    sig += display_name.empty() ? std::string_view(fn.name) : display_name;
    sig.push_back('(');
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
        if (i) sig += ", ";
        if (fn.params[i].name == "self" && !fn.params[i].type.name.empty() &&
            fn.params[i].type.name.front() == '&') {
            sig += fn.params[i].type.name;
        } else if (fn.params[i].name == "self") {
            sig += "self";
        } else {
            sig += fn.params[i].name + ": " + fn.params[i].type.name;
        }
    }
    sig += ")";
    if (!fn.result.name.empty() && fn.result.name != "void") sig += " -> " + fn.result.name;
    return sig;
}

const salus::Expr* find_outer_expr_in_span(const salus::Expr& expr, int target_line, int col_start, int col_end) {
    if (expr.pos.file == 0 && expr.pos.line == target_line &&
        expr.pos.column >= col_start && expr.pos.column < col_end) {
        return &expr;
    }
    for (const auto& arg : expr.args) {
        if (const auto* hit = find_outer_expr_in_span(arg, target_line, col_start, col_end)) return hit;
    }
    for (const auto& st : expr.body) {
        for (const auto& val : st.values) {
            if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
        }
        if (st.function) {
            for (const auto& fst : st.function->body) {
                for (const auto& val : fst.values) {
                    if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
                }
            }
        }
    }
    return nullptr;
}

const salus::Expr* find_expr_in_program(const salus::Program& prog, int target_line, int col_start, int col_end) {
    for (const auto& fn : prog.functions) {
        for (const auto& c : fn.contracts) {
            if (const auto* hit = find_outer_expr_in_span(c.predicate, target_line, col_start, col_end)) return hit;
        }
        for (const auto& st : fn.body) {
            for (const auto& val : st.values) {
                if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
            }
            if (st.function) {
                for (const auto& fst : st.function->body) {
                    for (const auto& val : fst.values) {
                        if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
                    }
                }
            }
        }
    }
    for (const auto& cst : prog.constants) {
        if (cst.initializer) {
            if (const auto* hit = find_outer_expr_in_span(*cst.initializer, target_line, col_start, col_end)) {
                return hit;
            }
        }
    }
    return nullptr;
}

const salus::Expr* find_named_expr_in_fn(const salus::Expr& expr, std::string_view name) {
    if (expr.kind == salus::Expr::Kind::Name && expr.text == name) return &expr;
    for (const auto& arg : expr.args) {
        if (const auto* hit = find_named_expr_in_fn(arg, name)) return hit;
    }
    for (const auto& st : expr.body) {
        for (const auto& val : st.values) {
            if (const auto* hit = find_named_expr_in_fn(val, name)) return hit;
        }
    }
    return nullptr;
}

std::optional<salus::detail::Type> infer_type_from_last_good(
    const LspSession::CachedDoc* cached_doc, std::string_view recv_text, int target_line) {
    if (!cached_doc || !cached_doc->last_good_program || !cached_doc->last_good_analysis) return std::nullopt;
    const auto& prog = *cached_doc->last_good_program;
    const auto& analysis = *cached_doc->last_good_analysis;
    const salus::Function* enclosing = nullptr;
    for (const auto& fn : prog.functions) {
        if (fn.pos.file == 0 && fn.pos.line <= target_line) {
            if (!enclosing || fn.pos.line >= enclosing->pos.line) enclosing = &fn;
        }
    }
    if (!enclosing) return std::nullopt;
    for (const auto& st : enclosing->body) {
        if (st.pos.line < target_line && st.name == recv_text) {
            if (const auto lit = analysis.locals.find(&st); lit != analysis.locals.end()) return lit->second;
        }
        for (const auto& val : st.values) {
            if (const auto* ne = find_named_expr_in_fn(val, recv_text)) {
                if (const auto eit = analysis.exprs.find(ne); eit != analysis.exprs.end()) return eit->second.type;
            }
        }
    }
    if (const auto sit = analysis.signatures.find(enclosing); sit != analysis.signatures.end()) {
        for (std::size_t i = 0; i < enclosing->params.size() && i < sit->second.params.size(); ++i) {
            if (enclosing->params[i].name == recv_text) return sit->second.params[i];
        }
    }
    return std::nullopt;
}

inline std::string_view trim_completion_view(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
}

inline std::string compact_type_spelling(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    auto is_ident = [](char ch) {
        const unsigned char u = static_cast<unsigned char>(ch);
        return std::isalnum(u) || ch == '_';
    };
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (!std::isspace(static_cast<unsigned char>(raw[i]))) {
            out.push_back(raw[i]);
            continue;
        }
        if (!out.empty() && is_ident(out.back())) {
            std::size_t j = i;
            while (j < raw.size() && std::isspace(static_cast<unsigned char>(raw[j]))) ++j;
            if (j < raw.size() && is_ident(raw[j])) out.push_back(' ');
            i = j - 1;
        }
    }
    return out;
}

inline std::string stripped_receiver_spelling(const salus::Function& fn) {
    std::string_view s;
    if (!fn.params.empty()) s = trim_completion_view(fn.params.front().type.name);
    if (s.starts_with("&mut ")) s = trim_completion_view(s.substr(5));
    else if (s.starts_with('&')) s = trim_completion_view(s.substr(1));
    if (s.empty()) {
        s = fn.associated_receiver_type.empty() ? std::string_view(fn.associated_type)
                                                : std::string_view(fn.associated_receiver_type);
    }
    return std::string(trim_completion_view(s));
}

inline std::string resolve_impl_result_spelling(const salus::Function& fn, const salus::ImplDecl* impl_decl) {
    const std::string_view res = trim_completion_view(fn.result.name);
    if (res == "Self") return stripped_receiver_spelling(fn);
    if (res.starts_with("Self::") && impl_decl) {
        const std::string_view assoc = trim_completion_view(res.substr(6));
        for (const auto& [fname, tref] : impl_decl->associated_types) {
            if (fname.name == assoc) {
                const std::string_view bound = trim_completion_view(tref.name);
                if (bound == "Self") return stripped_receiver_spelling(fn);
                return std::string(bound);
            }
        }
    }
    return std::string(res);
}

inline std::size_t find_top_level_semicolon(std::string_view text) {
    int angle = 0;
    int bracket = 0;
    int paren = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '<') ++angle;
        else if (ch == '>' && !(i > 0 && text[i - 1] == '-') && angle > 0) --angle;
        else if (ch == '[') ++bracket;
        else if (ch == ']' && bracket > 0) --bracket;
        else if (ch == '(') ++paren;
        else if (ch == ')' && paren > 0) --paren;
        else if (ch == ';' && angle == 0 && bracket == 0 && paren == 0) return i;
    }
    return std::string_view::npos;
}

inline std::vector<std::string_view> split_top_level_comma(std::string_view inner) {
    std::vector<std::string_view> out;
    if (trim_completion_view(inner).empty()) return out;
    int angle = 0;
    int bracket = 0;
    int paren = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < inner.size(); ++i) {
        const char ch = inner[i];
        if (ch == '<') ++angle;
        else if (ch == '>' && !(i > 0 && inner[i - 1] == '-') && angle > 0) --angle;
        else if (ch == '[') ++bracket;
        else if (ch == ']' && bracket > 0) --bracket;
        else if (ch == '(') ++paren;
        else if (ch == ')' && paren > 0) --paren;
        else if (ch == ',' && angle == 0 && bracket == 0 && paren == 0) {
            out.push_back(trim_completion_view(inner.substr(start, i - start)));
            start = i + 1;
        }
    }
    out.push_back(trim_completion_view(inner.substr(start)));
    return out;
}

inline std::vector<std::string_view> split_top_level_type_args(std::string_view type_text) {
    const std::size_t lt = type_text.find('<');
    if (lt == std::string_view::npos) return {};
    std::size_t gt = std::string_view::npos;
    int angle = 0;
    int bracket = 0;
    int paren = 0;
    for (std::size_t i = lt; i < type_text.size(); ++i) {
        const char ch = type_text[i];
        if (ch == '<') ++angle;
        else if (ch == '>' && !(i > 0 && type_text[i - 1] == '-') && angle > 0) {
            --angle;
            if (angle == 0 && bracket == 0 && paren == 0) {
                gt = i;
                break;
            }
        } else if (ch == '[') ++bracket;
        else if (ch == ']' && bracket > 0) --bracket;
        else if (ch == '(') ++paren;
        else if (ch == ')' && paren > 0) --paren;
    }
    if (gt == std::string_view::npos || gt <= lt + 1) return {};
    return split_top_level_comma(type_text.substr(lt + 1, gt - lt - 1));
}

inline bool extract_type_param_bindings(std::string_view pattern, std::string_view concrete,
                                        const std::unordered_set<std::string>& type_params,
                                        std::unordered_map<std::string, std::string>& out, int depth = 0) {
    if (depth > 8) return false;
    pattern = trim_completion_view(pattern);
    concrete = trim_completion_view(concrete);
    if (pattern.empty() || concrete.empty()) return false;
    if (type_params.contains(std::string(pattern))) {
        if (const auto it = out.find(std::string(pattern)); it != out.end()) {
            return it->second == concrete;
        }
        out.emplace(std::string(pattern), std::string(concrete));
        return true;
    }
    if (pattern == concrete) return true;
    const std::size_t plt = pattern.find('<');
    const std::size_t clt = concrete.find('<');
    if (plt != std::string_view::npos && clt != std::string_view::npos &&
        pattern.ends_with('>') && concrete.ends_with('>')) {
        if (trim_completion_view(pattern.substr(0, plt)) != trim_completion_view(concrete.substr(0, clt))) {
            return false;
        }
        const auto pargs = split_top_level_type_args(pattern);
        const auto cargs = split_top_level_type_args(concrete);
        if (pargs.size() != cargs.size() || pargs.empty()) return false;
        for (std::size_t i = 0; i < pargs.size(); ++i) {
            if (!extract_type_param_bindings(pargs[i], cargs[i], type_params, out, depth + 1)) {
                return false;
            }
        }
        return true;
    }
    if (pattern.starts_with('[') && pattern.ends_with(']') && concrete.starts_with('[') &&
        concrete.ends_with(']')) {
        const std::string_view pi = pattern.substr(1, pattern.size() - 2);
        const std::string_view ci = concrete.substr(1, concrete.size() - 2);
        const std::size_t ps = find_top_level_semicolon(pi);
        const std::size_t cs = find_top_level_semicolon(ci);
        if (ps == std::string_view::npos && cs == std::string_view::npos) {
            return extract_type_param_bindings(pi, ci, type_params, out, depth + 1);
        }
        if (ps != std::string_view::npos && cs != std::string_view::npos) {
            if (trim_completion_view(pi.substr(ps + 1)) != trim_completion_view(ci.substr(cs + 1))) return false;
            return extract_type_param_bindings(pi.substr(0, ps), ci.substr(0, cs), type_params, out, depth + 1);
        }
    }
    if (pattern.starts_with('(') && pattern.ends_with(')') && concrete.starts_with('(') &&
        concrete.ends_with(')')) {
        const auto pargs = split_top_level_comma(pattern.substr(1, pattern.size() - 2));
        const auto cargs = split_top_level_comma(concrete.substr(1, concrete.size() - 2));
        if (pargs.size() != cargs.size()) return false;
        for (std::size_t i = 0; i < pargs.size(); ++i) {
            if (!extract_type_param_bindings(pargs[i], cargs[i], type_params, out, depth + 1)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

inline std::string substitute_type_params(std::string_view type_text,
                                          const std::unordered_map<std::string, std::string>& subst) {
    auto is_ident = [](char ch) {
        const unsigned char u = static_cast<unsigned char>(ch);
        return std::isalnum(u) || ch == '_';
    };
    std::string out;
    out.reserve(type_text.size());
    for (std::size_t i = 0; i < type_text.size();) {
        if (!is_ident(type_text[i])) {
            out.push_back(type_text[i++]);
            continue;
        }
        const std::size_t start = i;
        while (i < type_text.size() && is_ident(type_text[i])) ++i;
        const std::string_view tok = type_text.substr(start, i - start);
        const bool preceded_by_scope = start >= 2 && type_text[start - 1] == ':' && type_text[start - 2] == ':';
        if (!preceded_by_scope) {
            if (const auto it = subst.find(std::string(tok)); it != subst.end()) {
                out += it->second;
                continue;
            }
        }
        out.append(tok);
    }
    return out;
}

inline bool matches_generic_clone_return(const salus::Function& fn, const salus::ImplDecl* impl_decl,
                                         std::string_view concrete_target, std::string_view unqual_target = {},

                                         std::unordered_map<std::string, std::string>* subst_out = nullptr) {
    const std::string recv_spelling = compact_type_spelling(stripped_receiver_spelling(fn));
    const std::string resolved_ret = compact_type_spelling(resolve_impl_result_spelling(fn, impl_decl));
    std::unordered_set<std::string> tp_names;
    for (const auto& tp : fn.all_type_parameters()) {
        tp_names.insert(tp.name);
    }
    std::unordered_map<std::string, std::string> subst;
    bool unified = extract_type_param_bindings(recv_spelling, concrete_target, tp_names, subst);
    if (!unified && !unqual_target.empty()) {
        subst.clear();
        unified = extract_type_param_bindings(recv_spelling, unqual_target, tp_names, subst);
    }
    if (!unified) return false;
    const std::string sub_ret = compact_type_spelling(substitute_type_params(resolved_ret, subst));
    if (sub_ret != concrete_target && (unqual_target.empty() || sub_ret != unqual_target)) {
        return false;
    }
    if (subst_out) *subst_out = std::move(subst);
    return true;
}

inline bool fn_has_obvious_phi_impurity(const salus::Function& fn, const salus::Program& prog,
                                        const std::unordered_map<std::string, std::string>* initial_subst = nullptr) {
    struct LocalFnEntry {
        const salus::Function* fn = nullptr;
        std::unordered_map<std::string, std::size_t> fns;
    };
    struct LexicalScope {
        std::unordered_map<std::string, std::size_t> fns;
        std::unordered_map<std::string, std::string> var_types;
    };
    struct ResolvedTypeName {
        std::string full_type;
        std::string base;
    };
    std::vector<LocalFnEntry> local_arena;
    std::map<std::pair<const salus::Function*, std::string>, int> min_depth;
    auto make_subst_key = [](const std::unordered_map<std::string, std::string>* subst) -> std::string {
        if (!subst || subst->empty()) return {};
        std::vector<std::pair<std::string_view, std::string_view>> items;
        items.reserve(subst->size());
        for (const auto& [k, v] : *subst) items.emplace_back(k, v);
        std::ranges::sort(items);
        std::string key;
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i) key.push_back(';');
            key.append(items[i].first);
            key.push_back('=');
            key.append(items[i].second);
        }
        return key;
    };
    auto strip_call_generics = [](std::string_view text) -> std::string {
        std::string out;
        out.reserve(text.size());
        int angle = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '<') {
                if (out.ends_with("::")) out.resize(out.size() - 2);
                ++angle;
                continue;
            }
            if (text[i] == '>' && angle > 0) {
                --angle;
                continue;
            }
            if (angle == 0) out.push_back(text[i]);
        }
        return out;
    };
    auto short_method_name = [](const salus::Function& f) -> std::string_view {
        const auto sep = f.name.rfind("::");
        return sep == std::string::npos ? std::string_view(f.name) : std::string_view(f.name).substr(sep + 2);
    };
    auto is_cell_like_type = [](std::string_view base) {
        return base == "Cell" || base == "MutexGuard" || base == "RwLockWriteGuard" || base == "Phi";
    };
    auto full_type_of_annotation = [](std::string_view raw) -> std::string {
        std::string_view s = trim_completion_view(raw);
        if (s.starts_with("&mut ")) s = trim_completion_view(s.substr(5));
        else if (s.starts_with('&')) s = trim_completion_view(s.substr(1));
        std::string compacted = compact_type_spelling(s);
        std::string out;
        out.reserve(compacted.size());
        for (std::size_t i = 0; i < compacted.size(); ++i) {
            if (i + 2 < compacted.size() && compacted[i] == ':' && compacted[i + 1] == ':' &&
                compacted[i + 2] == '<') {
                out.push_back('<');
                i += 2;
                continue;
            }
            out.push_back(compacted[i]);
        }
        return out;
    };
    auto base_name_of_type = [](std::string_view full) -> std::string {
        const std::size_t lt = full.find('<');
        return std::string(trim_completion_view(lt == std::string_view::npos ? full : full.substr(0, lt)));
    };
    auto erase_pattern_bindings = [](const auto& self_pat, LexicalScope& scope, const salus::Pattern& pat) -> void {
        if (pat.kind == salus::Pattern::Kind::Binding && !pat.path.empty()) {
            scope.var_types.erase(pat.path);
        }
        for (const salus::PatternField& pf : pat.fields) {
            self_pat(self_pat, scope, pf.pattern);
        }
    };

    auto check_fn = [&](const auto& self_fn, const salus::Function& cur_fn, int depth,
                        const std::unordered_map<std::string, std::size_t>* decl_fns = nullptr,
                        const std::unordered_map<std::string, std::string>* active_subst = nullptr) -> bool {
        if (depth > 16) return false;
        const std::pair<const salus::Function*, std::string> depth_key{&cur_fn, make_subst_key(active_subst)};
        if (const auto it = min_depth.find(depth_key); it != min_depth.end() && it->second <= depth) return false;
        min_depth[depth_key] = depth;

        auto apply_active_subst = [&](std::string_view raw) -> std::string {
            if (active_subst && !active_subst->empty()) {
                return full_type_of_annotation(substitute_type_params(raw, *active_subst));
            }
            return full_type_of_annotation(raw);
        };
        auto apply_stmt_binding_with_subst = [&](LexicalScope& scope, const salus::Statement& st) {
            if (st.kind == salus::Statement::Kind::Let || st.kind == salus::Statement::Kind::LetElse) {
                for (const salus::Pattern& pat : st.patterns) {
                    erase_pattern_bindings(erase_pattern_bindings, scope, pat);
                }
                if (!st.name.empty()) {
                    if (!st.annotation.name.empty()) {
                        scope.var_types.insert_or_assign(st.name, apply_active_subst(st.annotation.name));
                    } else {
                        scope.var_types.erase(st.name);
                    }
                }
            }
        };
        auto resolve_expr_with_subst = [&](const auto& self_expr_ty, const salus::Expr& expr, const LexicalScope& scope,
                                           const salus::Function& owner_fn, int expr_depth) -> ResolvedTypeName {
            using K = salus::Expr::Kind;
            if (expr_depth > 8) return {};
            if (expr.kind == K::Name) {
                if (expr.text == "self" && !owner_fn.associated_type.empty()) {
                    std::string full = apply_active_subst(stripped_receiver_spelling(owner_fn));
                    std::string base = base_name_of_type(full);
                    return {std::move(full), std::move(base)};
                }
                if (const auto vit = scope.var_types.find(expr.text); vit != scope.var_types.end()) {
                    return {vit->second, base_name_of_type(vit->second)};
                }
                return {};
            }
            if (expr.kind == K::Construct && !expr.text.empty()) {
                std::string full = apply_active_subst(expr.text);
                std::string base = base_name_of_type(full);
                return {std::move(full), std::move(base)};
            }
            if (expr.kind == K::Field && !expr.args.empty()) {
                const ResolvedTypeName owner =
                    self_expr_ty(self_expr_ty, expr.args.front(), scope, owner_fn, expr_depth + 1);
                if (owner.base.empty()) return {};
                const salus::Structure* st = nullptr;
                for (const auto& candidate : prog.structures) {
                    if (candidate.pos.file == 0 && candidate.name == owner.base) {
                        st = &candidate;
                        break;
                    }
                }
                if (!st) return {};
                for (const auto& field : st->fields) {
                    if (field.name == expr.text && !field.type.name.empty()) {
                        std::string field_ty = full_type_of_annotation(field.type.name);
                        if (st->type_parameter && owner.full_type.find('<') != std::string::npos) {
                            const auto tps = st->all_type_parameters();
                            std::string pattern = st->name + "<";
                            std::unordered_set<std::string> tp_names;
                            for (std::size_t i = 0; i < tps.size(); ++i) {
                                if (i) pattern += ",";
                                pattern += tps[i].name;
                                tp_names.insert(tps[i].name);
                            }
                            pattern += ">";
                            std::unordered_map<std::string, std::string> subst;
                            if (extract_type_param_bindings(pattern, owner.full_type, tp_names, subst)) {
                                field_ty = full_type_of_annotation(substitute_type_params(field_ty, subst));
                            }
                        }
                        std::string base = base_name_of_type(field_ty);
                        return {std::move(field_ty), std::move(base)};
                    }
                }
            }
            return {};
        };

        LexicalScope root_scope;
        if (decl_fns) root_scope.fns = *decl_fns;
        for (const auto& p : cur_fn.params) {
            if (!p.type.name.empty()) {
                root_scope.var_types.insert_or_assign(p.name, apply_active_subst(p.type.name));
            }
        }

        auto resolve_call_targets = [&](std::string_view call_text, const LexicalScope& scope) {
            struct CallTarget {
                const salus::Function* fn = nullptr;
                std::optional<std::size_t> local_id{};
            };
            std::vector<CallTarget> out;
            if (const auto lit = scope.fns.find(std::string(call_text)); lit != scope.fns.end()) {
                out.push_back({local_arena[lit->second].fn, lit->second});
                return out;
            }
            const std::string canon = strip_call_generics(call_text);
            const auto sep = canon.find("::");
            const std::string_view type_part = sep == std::string::npos ? std::string_view{}
                                                                      : std::string_view(canon).substr(0, sep);
            const std::string_view method_part =
                sep == std::string::npos ? std::string_view{} : std::string_view(canon).substr(sep + 2);
            for (const auto& cand : prog.functions) {
                if (cand.pos.file != 0) continue;
                if (cand.name == call_text || cand.name == canon) {
                    out.push_back({&cand, std::nullopt});
                    continue;
                }
                if (sep != std::string::npos && !cand.associated_type.empty() &&
                    cand.associated_type == type_part && short_method_name(cand) == method_part) {
                    out.push_back({&cand, std::nullopt});
                }
            }
            return out;
        };

        auto expr_impure = [&](const auto& self_expr, const auto& walk_blk, const salus::Expr& e,
                               const LexicalScope& scope) -> bool {
            using K = salus::Expr::Kind;
            if (e.is_unsafe || e.closure_async || e.kind == K::Await || e.kind == K::AsyncMove ||
                e.kind == K::Scope || e.kind == K::Timeout) {
                return true;
            }
            if (e.kind == K::Call) {
                if (e.text == "assert" || e.text.starts_with("io::") || e.text.starts_with("log::") ||
                    e.text.starts_with("trace::") || e.text.starts_with("task::") || e.text.starts_with("dev::")) {
                    return true;
                }
                for (const auto& ext : prog.extern_functions) {
                    if (ext.name == e.text) return true;
                }
                for (const auto& target : resolve_call_targets(e.text, scope)) {
                    if (!target.fn) continue;
                    const auto* next_fns = target.local_id ? &local_arena[*target.local_id].fns : nullptr;
                    const auto* next_subst = target.local_id ? active_subst : nullptr;
                    if (self_fn(self_fn, *target.fn, depth + 1, next_fns, next_subst)) return true;
                }
            }
            if (e.kind == K::Method) {
                if (e.text == "reveal") return true;
                const ResolvedTypeName recv = e.args.empty()
                    ? ResolvedTypeName{}
                    : resolve_expr_with_subst(resolve_expr_with_subst, e.args.front(), scope, cur_fn, 0);
                bool resolved_method = false;
                if (!recv.base.empty() && !is_cell_like_type(recv.base)) {
                    for (const auto& cand : prog.functions) {
                        if (cand.pos.file != 0 || !cand.has_receiver() || cand.associated_type != recv.base) continue;
                        if (short_method_name(cand) != e.text) continue;
                        resolved_method = true;
                        std::unordered_map<std::string, std::string> child_subst;
                        const std::unordered_map<std::string, std::string>* child_subst_ptr = nullptr;
                        if (cand.type_parameter && recv.full_type.find('<') != std::string::npos) {
                            const std::string cand_recv = full_type_of_annotation(stripped_receiver_spelling(cand));
                            std::unordered_set<std::string> cand_tps;
                            for (const auto& tp : cand.all_type_parameters()) cand_tps.insert(tp.name);
                            if (extract_type_param_bindings(cand_recv, recv.full_type, cand_tps, child_subst)) {
                                child_subst_ptr = &child_subst;
                            }
                        }
                        if (self_fn(self_fn, cand, depth + 1, nullptr, child_subst_ptr)) return true;
                    }
                }
                if ((e.text == "set" || e.text == "replace") && !resolved_method) return true;
            }
            if (!e.arms.empty() && !e.args.empty()) {
                std::vector<bool> handled(e.args.size(), false);
                handled[0] = true;
                if (self_expr(self_expr, walk_blk, e.args[0], scope)) return true;
                for (const salus::MatchArm& arm : e.arms) {
                    LexicalScope arm_scope = scope;
                    for (const salus::Pattern& pat : arm.patterns) {
                        erase_pattern_bindings(erase_pattern_bindings, arm_scope, pat);
                    }
                    if (arm.guard && *arm.guard < e.args.size() && !handled[*arm.guard]) {
                        handled[*arm.guard] = true;
                        if (self_expr(self_expr, walk_blk, e.args[*arm.guard], arm_scope)) return true;
                    }
                    if (arm.value < e.args.size() && !handled[arm.value]) {
                        handled[arm.value] = true;
                        if (self_expr(self_expr, walk_blk, e.args[arm.value], arm_scope)) return true;
                    }
                }
                for (std::size_t ai = 0; ai < e.args.size(); ++ai) {
                    if (!handled[ai] && self_expr(self_expr, walk_blk, e.args[ai], scope)) return true;
                }
            } else {
                for (const salus::Expr& arg : e.args) {
                    if (self_expr(self_expr, walk_blk, arg, scope)) return true;
                }
            }
            if (!e.body.empty()) {
                LexicalScope block_scope = scope;
                for (const salus::Parameter& cp : e.params) {
                    if (!cp.name.empty()) {
                        if (!cp.type.name.empty()) {
                            block_scope.var_types.insert_or_assign(cp.name, apply_active_subst(cp.type.name));
                        } else {
                            block_scope.var_types.erase(cp.name);
                        }
                    }
                }
                if (walk_blk(walk_blk, e.body, std::move(block_scope))) return true;
            }
            return false;
        };

        auto walk_block = [&](const auto& self_blk, const std::vector<salus::Statement>& stmts,
                              LexicalScope scope) -> bool {
            std::vector<std::size_t> added_locals;
            for (const salus::Statement& st : stmts) {
                if (st.kind == salus::Statement::Kind::LocalFunction && st.function) {
                    const std::size_t id = local_arena.size();
                    local_arena.push_back(LocalFnEntry{st.function.get(), {}});
                    scope.fns.insert_or_assign(st.function->name, id);
                    added_locals.push_back(id);
                }
            }
            for (const std::size_t id : added_locals) {
                local_arena[id].fns = scope.fns;
            }
            for (const salus::Statement& st : stmts) {
                for (const salus::Expr& v : st.values) {
                    if (expr_impure(expr_impure, self_blk, v, scope)) return true;
                }
                apply_stmt_binding_with_subst(scope, st);
            }
            return false;
        };

        return walk_block(walk_block, cur_fn.body, std::move(root_scope));
    };
    return check_fn(check_fn, fn, 0, nullptr, initial_subst);
}

inline bool is_owned_completion_type(const salus::detail::Type& type) {
    using salus::detail::Kind;
    const salus::detail::Type* cur = &type;
    while (cur->kind == Kind::Array && cur->element) cur = cur->element.get();
    if (cur->kind == Kind::Ref) {
        if (cur->is_cell_ref() || cur->is_str_ref()) return false;
        cur = &cur->referent();
    }
    return cur->owned_text || cur->kind == Kind::Phi || cur->kind == Kind::Secret ||
           cur->kind == Kind::PatientId ||
           cur->kind == Kind::Struct || cur->kind == Kind::Cell ||
           cur->kind == Kind::Closure || cur->kind == Kind::Bytes ||
           cur->kind == Kind::TcpListener || cur->kind == Kind::TcpStream ||
           cur->kind == Kind::Terminal || cur->kind == Kind::StrMap;
}

inline bool is_cloneable_completion_type(const salus::detail::Type& raw_type, const salus::detail::Analysis& analysis,
                                         bool phi_context = false, int depth = 0) {
    using salus::detail::Kind;
    using salus::detail::StructInfo;
    if (depth > 8) return false;
    const salus::detail::Type& type = raw_type.referent();
    if (type.kind == Kind::Secret) return false;
    if (type.kind == Kind::PatientId) return true;
    if (type.kind == Kind::Phi) {
        return !type.element || is_cloneable_completion_type(*type.element, analysis, true, depth + 1);
    }
    if (!is_owned_completion_type(type) || type.owned_text) return true;
    if (type.kind == Kind::Struct && type.structure) {
        const StructInfo* st = type.structure;
        if (st->is_arc() || st->is_box()) return true;
        if (const salus::detail::Type* vec_elem = st->vector_element()) {
            return is_cloneable_completion_type(*vec_elem, analysis, phi_context, depth + 1);
        }
        if (st->is_option() && !st->variants.empty() && !st->variants.front().fields.empty()) {
            return is_cloneable_completion_type(st->variants.front().fields.front(), analysis, phi_context,
                                                 depth + 1);
        }
        const auto it = analysis.editor_clone_methods.find(st);
        if (it == analysis.editor_clone_methods.end() || !it->second) return false;
        if (phi_context && analysis.phi_impure_functions.contains(it->second)) return false;
        return true;
    }
    return false;
}

template <class PushFn>
void emit_member_completions_for_type(const salus::detail::Type& type, const salus::Program& prog,
                                      const salus::detail::Analysis& analysis, const PushFn& push, int depth = 0) {
    if (depth > 2) return;
    using salus::detail::Kind;
    using salus::detail::StructInfo;
    using salus::detail::SyncKind;
    const salus::detail::Type& val = type.referent();
    if (val.kind == Kind::Struct && val.structure) {
        const StructInfo* st = val.structure;
        if (const salus::detail::Type* vec_elem = st->vector_element()) {
            const std::string elem = salus::detail::type_spelling(*vec_elem);
            push("len", 2, "fn len(&self) -> i32");
            push("is_empty", 2, "fn is_empty(&self) -> bool");
            push("push", 2, "fn push(&mut self, value: " + elem + ") -> void");
            push("pop", 2, "fn pop(&mut self) -> Option<" + elem + ">");
            push("clear", 2, "fn clear(&mut self) -> void");
            push("remove", 2, "fn remove(&mut self, index: i32) -> " + elem);
            push("swap_remove", 2, "fn swap_remove(&mut self, index: i32) -> " + elem);
            push("retain", 2, "fn retain(&mut self, predicate) -> void");
            push("map", 2, "fn map(self, f) -> Vec");
            push("filter", 2, "fn filter(self, predicate) -> Vec<" + elem + ">");
            push("fold", 2, "fn fold(self, init, f)");
            push("any", 2, "fn any(&self, predicate) -> bool");
            push("all", 2, "fn all(&self, predicate) -> bool");
            if (is_cloneable_completion_type(*vec_elem, analysis)) {
                push("clone", 2, "fn clone(&self) -> Vec<" + elem + ">");
            }
            return;
        }
        if (st->is_option()) {
            push("is_some", 2, "fn is_some(&self) -> bool");
            push("is_none", 2, "fn is_none(&self) -> bool");
            push("unwrap_or", 2, "fn unwrap_or(self, fallback)");
            push("map", 2, "fn map(self, f) -> Option");
            push("and_then", 2, "fn and_then(self, f) -> Option");
            if (!st->variants.empty() && !st->variants.front().fields.empty() &&
                is_cloneable_completion_type(st->variants.front().fields.front(), analysis)) {
                push("clone", 2, "fn clone(&self) -> Option");
            }
            return;
        }
        if (st->is_result()) {
            push("is_ok", 2, "fn is_ok(&self) -> bool");
            push("is_err", 2, "fn is_err(&self) -> bool");
            push("unwrap_or", 2, "fn unwrap_or(self, fallback)");
            push("map", 2, "fn map(self, f) -> Result");
            push("map_or", 2, "fn map_or(self, fallback, f)");
            push("and_then", 2, "fn and_then(self, f) -> Result");
            push("map_err", 2, "fn map_err(self, f) -> Result");
            return;
        }
        if (st->is_arc()) {
            push("clone", 2, "fn clone(&self) -> " + salus::detail::type_spelling(type));
            if (!st->fields.empty()) {
                emit_member_completions_for_type(st->fields[0], prog, analysis, push, depth + 1);
            }
            return;
        }
        if (st->is_box()) {
            if (!st->fields.empty()) {
                if (is_cloneable_completion_type(st->fields[0], analysis)) {
                    push("clone", 2, "fn clone(&self) -> " + salus::detail::type_spelling(type));
                }
                emit_member_completions_for_type(st->fields[0], prog, analysis, push, depth + 1);
            }
            return;
        }
        if (st->sync_kind() == SyncKind::Mutex) {
            push("lock", 2, "fn lock(&self) -> Result<MutexGuard, LockError>");
            push("try_lock", 2, "fn try_lock(&self) -> Result<MutexGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (st->sync_kind() == SyncKind::RwLock) {
            push("read", 2, "fn read(&self) -> Result<RwLockReadGuard, LockError>");
            push("try_read", 2, "fn try_read(&self) -> Result<RwLockReadGuard, LockError>");
            push("write", 2, "fn write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("try_write", 2, "fn try_write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (st->sync_kind() == SyncKind::MutexGuard ||
            st->sync_kind() == SyncKind::RwLockWriteGuard) {
            push("get", 2, "fn get(&self)");
            push("set", 2, "fn set(&self, value) -> void");
            push("replace", 2, "fn replace(&self, value)");
            return;
        }
        if (st->sync_kind() == SyncKind::RwLockReadGuard) {
            push("get", 2, "fn get(&self)");
            return;
        }
        if (st->decl && !st->decl->variants && !st->is_tuple() && !st->bounded_range()) {
            for (std::size_t fi = 0; fi < st->fields.size() && fi < st->decl->fields.size(); ++fi) {
                if (!st->module.empty() && !st->decl->fields[fi].exported) continue;
                push(st->decl->fields[fi].name, 5, salus::detail::type_spelling(st->fields[fi]));
            }
        }
        if (const auto mit = analysis.impl_methods.find(st); mit != analysis.impl_methods.end()) {
            for (const salus::Function* m : mit->second) {
                if (!m || !m->has_receiver()) continue;
                if (!st->module.empty() && m->pos.file != 0 && !m->exported &&
                    !analysis.concept_impl_methods.contains(m)) {
                    continue;
                }
                const auto sep = m->name.rfind("::");
                const std::string mname = (sep == std::string::npos) ? m->name : m->name.substr(sep + 2);
                push(mname, 2, format_fn_detail(*m, mname));
            }
        }
        if (st->decl) {
            const std::string prefix = st->decl->name + "::";
            for (const auto& fn : prog.functions) {
                if (!fn.name.starts_with(prefix) || !fn.has_receiver()) continue;
                if (!st->module.empty() && fn.pos.file != 0 && !fn.exported) continue;
                push(fn.name.substr(prefix.size()), 2, format_fn_detail(fn, fn.name.substr(prefix.size())));
            }
        }
        return;
    }
    switch (val.kind) {
    case Kind::Phi:
        if (!type.is_borrowed_value()) {
            push("reveal", 2, "fn reveal(self, reason: str)");
            push("map", 2, "fn map(self, f) -> Phi");
        }
        if (!val.element || is_cloneable_completion_type(*val.element, analysis, true)) {
            push("clone", 2, "fn clone(&self) -> Self");
        }
        break;
    case Kind::Secret:
        push("ct_eq", 2, "fn ct_eq(&self, other: &" + salus::detail::type_spelling(val) + ") -> bool");
        push("byte_len", 2, "fn byte_len(&self) -> i32");
        push("is_empty", 2, "fn is_empty(&self) -> bool");
        push("try_mlock", 2, "fn try_mlock(&self) -> bool");
        break;
    case Kind::PatientId:
        push("clone", 2, "fn clone(&self) -> PatientId");
        push("matches", 2, "fn matches(&self, other: &PatientId) -> bool");
        push("is_empty", 2, "fn is_empty(&self) -> bool");
        break;
    case Kind::LoincCode:
    case Kind::SnomedCode:
    case Kind::Kcd8Code:
    case Kind::Kcd9Code:
        push("as_str", 2, "fn as_str(&self) -> str");
        break;
    case Kind::Cell:
        push("get", 2, "fn get(&self)");
        push("set", 2, "fn set(&self, value) -> void");
        push("replace", 2, "fn replace(&self, value)");
        if (!type.is_cell_ref()) push("into_inner", 2, "fn into_inner(self)");
        break;
    case Kind::Atomic:
        push("load", 2, "fn load(&self) -> i32");
        push("store", 2, "fn store(&self, value: i32) -> void");
        break;
    case Kind::Channel:
        push("send", 2, "async fn send(&self, value) -> bool");
        push("recv", 2, "async fn recv(&self) -> Option");
        break;
    case Kind::TaskScope:
        push("spawn", 2, "fn spawn(&self, future) -> void");
        push("spawn_parallel", 2, "fn spawn_parallel(&self, job: i32, priority?: task::Priority) -> void");
        push("join_next", 2, "async fn join_next(&self) -> i32");
        break;
    case Kind::Number:
    case Kind::Float32: {
        const std::string sp = salus::detail::type_spelling(val);
        push("min", 2, "fn min(self, other: " + sp + ") -> " + sp);
        push("max", 2, "fn max(self, other: " + sp + ") -> " + sp);
        push("is_nan", 2, "fn is_nan(self) -> bool");
        push("is_finite", 2, "fn is_finite(self) -> bool");
        push("checked_div", 2, "fn checked_div(self, rhs: " + sp + ") -> Option");
        break;
    }
    case Kind::Int32:
    case Kind::Int64:
        push("checked_convert", 2, "fn checked_convert(self) -> Option");
        push("round_convert", 2, "fn round_convert(self, mode: RoundingMode)");
        push("checked_div", 2, "fn checked_div(self, rhs) -> Option");
        break;
    case Kind::Array:
        push("len", 2, "fn len(&self) -> i32");
        if (!val.element || !is_owned_completion_type(*val.element)) {
            push("clone", 2, "fn clone(&self) -> " + salus::detail::type_spelling(val));
        }
        break;
    case Kind::Slice:
        push("len", 2, "fn len(&self) -> i32");
        push("is_empty", 2, "fn is_empty(&self) -> bool");
        if (!val.element || !is_owned_completion_type(*val.element)) {
            push("get", 2, "fn get(&self, index: i32) -> Option");
            push("first", 2, "fn first(&self) -> Option");
            push("last", 2, "fn last(&self) -> Option");
        }
        break;
    case Kind::Point:
        push("distance", 2, "fn distance(self, other) -> f64[mm]");
        break;
    case Kind::Text:
        push("clone", 2, "fn clone(&self) -> String");
        break;
    default:
        break;
    }
}

inline bool is_copy_syntax_type(std::string_view raw, int depth = 0) {
    if (depth > 8) return false;
    const std::string_view s = trim_completion_view(raw);
    if (s.empty()) return false;
    if (s.starts_with("&mut ")) return false;
    if (s.starts_with('&') || s.starts_with("*const ") || s.starts_with("*mut ")) return true;
    if (s.starts_with('[') && s.ends_with(']') && s.size() >= 2) {
        const std::string_view inner = s.substr(1, s.size() - 2);
        const std::size_t semi = find_top_level_semicolon(inner);
        if (semi == std::string_view::npos) return false;
        return is_copy_syntax_type(inner.substr(0, semi), depth + 1);
    }
    if (s.starts_with('(') && s.ends_with(')') && s.size() >= 2) {
        return trim_completion_view(s.substr(1, s.size() - 2)).empty();
    }
    static constexpr std::string_view kCopyNames[] = {
        "i8",   "i16",        "i32",          "i64",           "u8",         "u16",       "u32",
        "u64",  "usize",      "f32",          "f64",           "bool",       "char",      "str",
        "void", "Duration",   "RoundingMode", "task::Priority","LoincCode",  "SnomedCode","AtomicI32",
    };
    for (const auto name : kCopyNames) {
        if (s == name) return true;
    }
    static constexpr std::string_view kCopyPrefixes[] = {
        "f64[", "f32[", "i32[", "i64[", "Code<", "Kcd<", "Point3<", "Affine<", "Range<",
    };
    for (const auto prefix : kCopyPrefixes) {
        if (s.starts_with(prefix)) return true;
    }
    return false;
}

inline bool is_cloneable_syntax_type(std::string_view raw, const salus::Program& prog, bool phi_context = false,
                                     int depth = 0) {
    if (depth > 8) return false;
    const std::string_view s = trim_completion_view(raw);
    if (s.empty()) return false;
    if (is_copy_syntax_type(s, depth)) return true;
    if (s == "PatientId" || s == "String" || (s.starts_with("Arc<") && s.ends_with('>'))) return true;
    if (s.starts_with("Phi<") && s.ends_with('>') && s.size() > 5) {
        return is_cloneable_syntax_type(s.substr(4, s.size() - 5), prog, true, depth + 1);
    }
    if (s.starts_with("Vec<") && s.ends_with('>') && s.size() > 5) {
        return is_cloneable_syntax_type(s.substr(4, s.size() - 5), prog, phi_context, depth + 1);
    }
    if (s.starts_with("Option<") && s.ends_with('>') && s.size() > 8) {
        return is_cloneable_syntax_type(s.substr(7, s.size() - 8), prog, phi_context, depth + 1);
    }
    if (s.ends_with('?') && s.size() > 1) {
        return is_cloneable_syntax_type(s.substr(0, s.size() - 1), prog, phi_context, depth + 1);
    }
    static constexpr std::string_view kNonCloneSyntaxPrefixes[] = {
        "[", "(", "Cell<", "Mutex<", "RwLock<", "Channel<", "Result<",
    };
    for (const auto prefix : kNonCloneSyntaxPrefixes) {
        if (s.starts_with(prefix)) return false;
    }
    const std::string full_target = compact_type_spelling(s);
    const std::size_t lt = s.find('<');
    const std::string_view base_name = trim_completion_view(lt == std::string_view::npos ? s : s.substr(0, lt));
    if (base_name.empty()) return false;
    const std::string direct_target = std::string(base_name) + "::clone";
    auto find_impl_decl = [&](const salus::Function& fn) -> const salus::ImplDecl* {
        for (const auto& impl_decl : prog.impls) {
            if (impl_decl.pos.file != fn.pos.file || impl_decl.target_type != base_name) continue;
            for (std::size_t i = 0; i < impl_decl.method_names.size() && i < impl_decl.method_positions.size(); ++i) {
                if (impl_decl.method_names[i] == "clone" && impl_decl.method_positions[i] == fn.pos) {
                    return &impl_decl;
                }
            }
        }
        return nullptr;
    };
    auto is_eligible_clone_fn = [&](const salus::Function& fn, const salus::ImplDecl* impl_decl) {
        if (!(fn.has_receiver() && fn.borrowed_receiver() && !fn.mutable_receiver() &&
              fn.params.size() == 1 && !fn.is_async)) {
            return false;
        }
        if (fn.type_parameter && !fn.uses_receiver_type_parameter) return false;
        if (fn.pos.file != 0 && !fn.exported && !impl_decl) return false;
        const std::string recv_spelling = compact_type_spelling(stripped_receiver_spelling(fn));
        std::unordered_map<std::string, std::string> clone_subst;
        if (!fn.type_parameter) {
            const std::string resolved_ret = compact_type_spelling(resolve_impl_result_spelling(fn, impl_decl));
            if (recv_spelling != full_target || resolved_ret != full_target) return false;
        } else {
            if (!matches_generic_clone_return(fn, impl_decl, full_target, {}, &clone_subst)) return false;
        }
        if (phi_context && fn_has_obvious_phi_impurity(fn, prog, fn.type_parameter ? &clone_subst : nullptr)) {
            return false;
        }
        return true;
    };
    for (const auto& fn : prog.functions) {
        const salus::ImplDecl* impl_decl = find_impl_decl(fn);
        const bool is_inherent_match = (fn.name == direct_target);
        if (!is_inherent_match && !impl_decl) continue;
        if (is_eligible_clone_fn(fn, impl_decl)) return true;
    }
    return false;
}

template <class PushFn>
void emit_completions_from_syntax_fallback(const std::string& text, std::string_view recv_text, int target_line,
                                           const PushFn& push) {
    try {
        std::vector<salus::Diagnostic> ignored;
        const salus::Program prog = salus::parse_for_check(text, ignored, 64);
        const salus::Function* enclosing = nullptr;
        for (const auto& fn : prog.functions) {
            if (fn.pos.file == 0 && fn.pos.line <= target_line) {
                if (!enclosing || fn.pos.line >= enclosing->pos.line) enclosing = &fn;
            }
        }
        std::string type_name;
        if (enclosing) {
            for (const auto& st : enclosing->body) {
                if (st.pos.line < target_line && st.name == recv_text && !st.annotation.name.empty()) {
                    type_name = st.annotation.name;
                }
            }
            if (type_name.empty()) {
                for (const auto& p : enclosing->params) {
                    if (p.name == recv_text) {
                        type_name = p.type.name;
                        break;
                    }
                }
            }
        }
        if (type_name.empty()) return;
        std::string_view base = type_name;
        const bool is_borrowed = base.starts_with('&');
        if (base.starts_with("&mut ")) base.remove_prefix(5);
        else if (base.starts_with('&')) base.remove_prefix(1);
        while (!base.empty() && base.front() == ' ') base.remove_prefix(1);

        if (base.starts_with("Vec<") || base == "Vec") {
            for (const char* m : {"len", "is_empty", "push", "pop", "clear", "remove", "retain",
                                  "map", "filter", "fold", "any", "all"}) {
                push(m, 2, "Vec method");
            }
            if (base == "Vec" || (base.ends_with('>') && base.size() > 5 &&
                                  is_cloneable_syntax_type(base.substr(4, base.size() - 5), prog, false))) {
                push("clone", 2, "Vec method");
            }
            return;
        }
        if (base.starts_with('[') && base.ends_with(']') && base.size() >= 2) {
            const std::string_view inner = base.substr(1, base.size() - 2);
            const std::size_t semi = find_top_level_semicolon(inner);
            if (semi == std::string_view::npos) {
                push("len", 2, "Slice method");
                push("is_empty", 2, "Slice method");
                if (is_copy_syntax_type(inner)) {
                    for (const char* m : {"get", "first", "last"}) {
                        push(m, 2, "Slice method");
                    }
                }
            } else {
                push("len", 2, "fn len(&self) -> i32");
                if (is_copy_syntax_type(inner.substr(0, semi))) {
                    push("clone", 2, "fn clone(&self) -> " + std::string(base));
                }
            }
            return;
        }
        if (base.starts_with("Option<") || base == "Option") {
            for (const char* m : {"is_some", "is_none", "unwrap_or", "map", "and_then"}) {
                push(m, 2, "Option method");
            }
            if (base == "Option" || (base.ends_with('>') && base.size() > 8 &&
                                     is_cloneable_syntax_type(base.substr(7, base.size() - 8), prog, false))) {
                push("clone", 2, "Option method");
            }
            return;
        }
        if (base.starts_with("Result<") || base == "Result") {
            for (const char* m : {"is_ok", "is_err", "unwrap_or", "map", "map_or", "and_then", "map_err"}) {
                push(m, 2, "Result method");
            }
            return;
        }
        if (base.starts_with("Phi<") || base == "Phi") {
            if (!is_borrowed) {
                push("reveal", 2, "fn reveal(self, reason: str)");
                push("map", 2, "fn map(self, f) -> Phi");
            }
            if (base == "Phi" || (base.ends_with('>') && base.size() > 5 &&
                                  is_cloneable_syntax_type(base.substr(4, base.size() - 5), prog, true))) {
                push("clone", 2, "fn clone(&self) -> Self");
            }
            return;
        }
        if (base == "PatientId") {
            push("clone", 2, "fn clone(&self) -> PatientId");
            return;
        }
        if (base.starts_with("Cell<") || base == "Cell") {
            push("get", 2, "fn get(&self)");
            push("set", 2, "fn set(&self, value) -> void");
            push("replace", 2, "fn replace(&self, value)");
            push("into_inner", 2, "fn into_inner(self)");
            return;
        }
        if (base.starts_with("Mutex<") || base == "Mutex") {
            push("lock", 2, "fn lock(&self) -> Result<MutexGuard, LockError>");
            push("try_lock", 2, "fn try_lock(&self) -> Result<MutexGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (base.starts_with("RwLock<") || base == "RwLock") {
            push("read", 2, "fn read(&self) -> Result<RwLockReadGuard, LockError>");
            push("try_read", 2, "fn try_read(&self) -> Result<RwLockReadGuard, LockError>");
            push("write", 2, "fn write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("try_write", 2, "fn try_write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (base == "AtomicI32") {
            push("load", 2, "fn load(&self) -> i32");
            push("store", 2, "fn store(&self, value: i32) -> void");
            return;
        }
        if (base.starts_with("Channel<")) {
            push("send", 2, "async fn send(&self, value) -> bool");
            push("recv", 2, "async fn recv(&self) -> Option");
            return;
        }
        const auto gen_pos = base.find('<');
        const std::string struct_name(gen_pos == std::string_view::npos ? base : base.substr(0, gen_pos));
        for (const auto& st : prog.structures) {
            if (st.name == struct_name && !st.variants) {
                for (const auto& field : st.fields) push(field.name, 5, field.type.name);
            }
        }
        const std::string prefix = struct_name + "::";
        for (const auto& fn : prog.functions) {
            if (fn.name.starts_with(prefix) && fn.has_receiver()) {
                push(fn.name.substr(prefix.size()), 2, format_fn_detail(fn, fn.name.substr(prefix.size())));
            }
        }
    } catch (...) {
    }
}

struct TraceAttrStringCtx {
    std::string prefix;
    std::size_t value_start_byte = 0;
};

std::optional<TraceAttrStringCtx> trace_attr_string_at(const std::string& line, std::size_t col) {
    bool in_str = false;
    std::size_t quote_col = 0;
    for (std::size_t i = 0; i < col && i < line.size(); ++i) {
        if (line[i] == '"' && (i == 0 || line[i - 1] != '\\')) {
            if (!in_str) {
                in_str = true;
                quote_col = i;
            } else {
                in_str = false;
            }
        }
    }
    if (!in_str) return std::nullopt;
    const auto attr_start = line.rfind("#[", quote_col);
    if (attr_start == std::string::npos) return std::nullopt;
    const auto close_br = line.find(']', attr_start + 2);
    if (close_br != std::string::npos && close_br < quote_col) return std::nullopt;
    std::size_t name_start = attr_start + 2;
    while (name_start < quote_col && (line[name_start] == ' ' || line[name_start] == '\t')) ++name_start;
    std::size_t name_end = name_start;
    while (name_end < quote_col && is_ident_char(line[name_end])) ++name_end;
    const std::string_view attr_name = std::string_view(line).substr(name_start, name_end - name_start);
    if (attr_name != "req" && attr_name != "risk_control" && attr_name != "verifies") return std::nullopt;
    const auto open_p = line.find('(', name_end);
    if (open_p == std::string::npos || open_p >= quote_col) return std::nullopt;
    if (attr_name == "risk_control") {
        // Complete the primary RC ID, not secondary key=value string arguments such as hazard = "...".
        const std::string_view args_slice = std::string_view(line).substr(open_p + 1, quote_col - (open_p + 1));
        if (args_slice.find('=') != std::string_view::npos) return std::nullopt;
    }
    return TraceAttrStringCtx{line.substr(quote_col + 1, col - (quote_col + 1)), quote_col + 1};
}

std::map<std::string, std::string> collect_workspace_files(
    const std::optional<std::filesystem::path>& workspace_root,
    const std::unordered_map<std::string, LspSession::CachedDoc>& docs,
    const std::string* pinned_uri);

std::vector<std::string> collect_trace_ids(LspSession& session, const std::string& uri) {
    std::vector<std::string> ids;
    std::set<std::string> seen;
    auto push_id = [&](const std::string& id) {
        if (id.empty() || seen.count(id)) return;
        const bool ok = std::isalnum(static_cast<unsigned char>(id.front())) &&
                        std::all_of(id.begin(), id.end(), [](char c) {
                            const auto u = static_cast<unsigned char>(c);
                            return std::isalnum(u) || c == '_' || c == '-' || c == '.';
                        });
        if (ok) {
            seen.insert(id);
            ids.push_back(id);
        }
    };
    if (const auto p = uri_to_path(uri)) {
        if (const auto proj = resolve_project_for(session, *p); proj && proj->requirements_path) {
            if (const auto req_text = salus::cli::read_file(proj->requirements_path->string())) {
                std::istringstream in(*req_text);
                std::string raw_line;
                while (std::getline(in, raw_line)) {
                    std::size_t i = 0;
                    while (i < raw_line.size() && (raw_line[i] == ' ' || raw_line[i] == '\t' || raw_line[i] == '-' ||
                                                   raw_line[i] == '|')) {
                        ++i;
                    }
                    if (i >= raw_line.size() || raw_line[i] == '#') continue;
                    std::size_t j = i;
                    while (j < raw_line.size()) {
                        const auto u = static_cast<unsigned char>(raw_line[j]);
                        if (std::isalnum(u) || raw_line[j] == '_' || raw_line[j] == '-' || raw_line[j] == '.') ++j;
                        else break;
                    }
                    if (j > i) push_id(raw_line.substr(i, j - i));
                }
            }
        }
    }
    const auto ws_root = workspace_scan_root(session, uri);
    for (const auto& [f_uri, f_text] : collect_workspace_files(ws_root, session.docs)) {
        (void)f_uri;
        std::size_t pos = 0;
        while ((pos = f_text.find("#[", pos)) != std::string::npos) {
            const std::size_t end_b = f_text.find(']', pos + 2);
            if (end_b == std::string::npos) break;
            const std::string_view attr = std::string_view(f_text).substr(pos + 2, end_b - (pos + 2));
            if (attr.find("req") != std::string_view::npos ||
                attr.find("risk_control") != std::string_view::npos) {
                const auto q1 = attr.find('"');
                if (q1 != std::string_view::npos) {
                    const auto q2 = attr.find('"', q1 + 1);
                    if (q2 != std::string_view::npos) push_id(std::string(attr.substr(q1 + 1, q2 - (q1 + 1))));
                }
            }
            pos = end_b + 1;
        }
    }
    return ids;
}

std::string build_completions(LspSession& session, const std::string& uri, const std::string& text,
                              std::int64_t line_idx, std::int64_t ch_idx) {
    const std::string line = line_at(text, line_idx);
    const std::size_t col =
        ch_idx < 0 ? 0 : std::min<std::size_t>(utf16_to_utf8_byte(line, ch_idx), line.size());

    if (const auto attr_ctx = trace_attr_string_at(line, col)) {
        const int start_u16 = utf8_byte_to_utf16(line, attr_ctx->value_start_byte);
        const int end_u16 = static_cast<int>(ch_idx < start_u16 ? start_u16 : ch_idx);
        const std::string range_json = make_range_json(static_cast<int>(line_idx), start_u16, end_u16);
        std::vector<std::string> attr_items;
        for (const auto& id : collect_trace_ids(session, uri)) {
            if (!starts_with_icase(id, attr_ctx->prefix)) continue;
            attr_items.push_back("{\"label\":" + salus::editor::json_quoted(id) +
                                 ",\"kind\":12,\"detail\":\"Requirement / Risk Control ID\",\"textEdit\":{\"range\":" +
                                 range_json + ",\"newText\":" + salus::editor::json_quoted(id) + "}}");
        }
        std::string out = "[";
        for (std::size_t i = 0; i < attr_items.size(); ++i) {
            if (i) out.push_back(',');
            out += attr_items[i];
        }
        out.push_back(']');
        return out;
    }

    std::size_t word_start = col;
    while (word_start > 0 && is_ident_or_utf8(line[word_start - 1])) --word_start;
    std::size_t word_end = col;
    while (word_end < line.size() && is_ident_or_utf8(line[word_end])) ++word_end;
    const std::string prefix = line.substr(word_start, col - word_start);

    std::vector<std::string> items;
    std::set<std::string> seen;
    auto push = [&](const std::string& label, int kind, const std::string& detail = {}) {
        if (!starts_with_icase(label, prefix)) return;
        if (!seen.insert(label).second) return;
        items.push_back(make_completion_item(label, kind, detail));
    };

    const auto root = module_root_for(session, uri, session.workspace_root);
    const std::string before = line.substr(0, word_start);
    const auto trimmed_first = line.find_first_not_of(" \t");
    const bool is_import_line = trimmed_first != std::string::npos &&
                                std::string_view(line).substr(trimmed_first).starts_with("import");

    // Case 1: `import salus.<prefix>`
    if (is_import_line && before.ends_with("salus.")) {
        for (const auto& m : salus::modules::list_stdlib_modules(root ? root : session.workspace_root)) {
            push(m, 9, "salus." + m);
        }
    } else if (word_start >= 2 && line[word_start - 1] == ':' && line[word_start - 2] == ':') {
        // Case 2: `<qualifier>::<prefix>`
        std::size_t qend = word_start - 2;
        std::size_t qstart = qend;
        while (qstart > 0 && is_ident_or_utf8(line[qstart - 1])) --qstart;
        std::size_t full_qstart = qstart;
        while (full_qstart >= 2 && line[full_qstart - 1] == ':' && line[full_qstart - 2] == ':') {
            const std::size_t seg_end = full_qstart - 2;
            std::size_t seg_start = seg_end;
            while (seg_start > 0 && is_ident_or_utf8(line[seg_start - 1])) --seg_start;
            if (seg_start == seg_end) break;
            full_qstart = seg_start;
        }
        const std::string qualifier = line.substr(qstart, qend - qstart);
        const std::string full_qualifier = line.substr(full_qstart, qend - full_qstart);
        bool resolved_module_alias = false;
        if (!qualifier.empty() && full_qualifier == qualifier) {
            const auto aliases = parse_import_aliases(session, uri, text);
            if (const auto ait = aliases.find(qualifier); ait != aliases.end()) {
                if (const auto mod = resolve_imported_module(session, ait->second, root); mod && mod->program) {
                    resolved_module_alias = true;
                    for (const auto& fn : mod->program->functions) {
                        if (!fn.exported || fn.name.find("::") != std::string::npos) continue;
                        push(fn.name, 3, format_fn_detail(fn));
                    }
                    for (const auto& st : mod->program->structures) {
                        if (!st.exported) continue;
                        push(st.name, st.variants ? 13 : 22, (st.variants ? "enum " : "struct ") + st.name);
                    }
                    for (const auto& c : mod->program->constants) {
                        if (!c.exported) continue;
                        push(c.name, 21, "const " + c.name + ": " + c.type.name);
                    }
                }
            }
        }
        if (!resolved_module_alias && !qualifier.empty()) {
            if (full_qualifier == "task::Priority") {
                push("Low", 20, "task::Priority::Low");
                push("Normal", 20, "task::Priority::Normal");
                push("High", 20, "task::Priority::High");
            } else if (full_qualifier == qualifier) {
                // Check local/cached enum variants.
                const auto doc_it = session.docs.find(uri);
                const salus::Program* prog_ptr = nullptr;
                std::optional<salus::Program> recovered_prog;
                std::shared_ptr<const salus::Program> parsed_local = get_parsed_program(session, uri, text);
                if (parsed_local) {
                    prog_ptr = parsed_local.get();
                } else {
                    try {
                        std::vector<salus::Diagnostic> ignored;
                        recovered_prog.emplace(salus::parse_for_check(text, ignored, 64));
                        prog_ptr = &*recovered_prog;
                    } catch (...) {
                        if (doc_it != session.docs.end() && doc_it->second.last_good_program) {
                            prog_ptr = &*doc_it->second.last_good_program;
                        }
                    }
                }
                if (prog_ptr) {
                    for (const auto& st : prog_ptr->structures) {
                        if (st.variants && st.name == qualifier) {
                            for (const auto& var : *st.variants) {
                                push(var.name.name, 20, st.name + "::" + var.name.name);
                            }
                        }
                    }
                }

                // Builtin compiler namespaces matching engine_checker_calls.cpp.
                if (qualifier == "io") {
                push("println", 3, "fn println(v) -> void");
                push("eprintln", 3, "fn eprintln(v) -> void");
                push("read_line", 3, "fn read_line() -> String");
            } else if (qualifier == "time") {
                push("now", 3, "fn now() -> i32");
                push("sleep_until", 3, "async fn sleep_until(ms: i32) -> void");
                push("now_unix_ms", 3, "fn now_unix_ms() -> i64");
                push("monotonic_ms", 3, "fn monotonic_ms() -> i64");
            } else if (qualifier == "log") {
                push("info", 3, "fn info(msg: str) -> void");
            } else if (qualifier == "trace") {
                push("audit", 3, "fn audit(msg: str) -> void");
            } else if (qualifier == "dev") {
                push("breakpoint_if", 3, "fn breakpoint_if(cond: bool, msg: str) -> void");
                push("trace", 3, "fn trace(tag: str, val) -> void");
            } else if (qualifier == "env") {
                push("arg_count", 3, "fn arg_count() -> i32");
                push("arg", 3, "fn arg(idx: i32) -> str");
                push("has", 3, "fn has(name: str) -> i32");
                push("get", 3, "fn get(name: str) -> str");
            } else if (qualifier == "fs") {
                push("mkdir_all", 3, "fn mkdir_all(path: str) -> i32");
                push("list_dir", 3, "fn list_dir(path: str) -> str");
            } else if (qualifier == "file") {
                push("read", 3, "fn read(path: str, buf: &mut Bytes) -> i32");
                push("publish_new", 3, "fn publish_new(path: str, buf: &mut Bytes) -> i32");
                push("write", 3, "fn write(path: str, buf: &mut Bytes) -> i32");
                push("append", 3, "fn append(path: str, buf: &mut Bytes) -> i32");
                push("exists", 3, "fn exists(path: str) -> i32");
                push("size", 3, "fn size(path: str) -> i64");
                push("remove", 3, "fn remove(path: str) -> i32");
            } else if (qualifier == "text") {
                push("field", 3, "fn field(line: str, sep: str, idx: i32) -> str");
                push("field_count", 3, "fn field_count(line: str, sep: str) -> i32");
                push("byte_len", 3, "fn byte_len(s: str) -> i32");
                push("contains_only", 3, "fn contains_only(s: str, chars: str) -> bool");
                push("trim", 3, "fn trim(s: str) -> str");
                push("contains", 3, "fn contains(s: str, pat: str) -> bool");
                push("starts_with", 3, "fn starts_with(s: str, prefix: str) -> bool");
                push("ends_with", 3, "fn ends_with(s: str, suffix: str) -> bool");
                push("replace", 3, "fn replace(s: str, from: str, to: str) -> String");
                push("byte_at", 3, "fn byte_at(s: str, idx: i32) -> Result<u8, i32>");
                push("slice", 3, "fn slice(s: str, start: i32, end: i32) -> str");
                push("index_of", 3, "fn index_of(s: str, pat: str) -> i32");
                push("parse_i32_ok", 3, "fn parse_i32_ok(s: str) -> bool");
                push("parse_i32", 3, "fn parse_i32(s: str) -> i32");
                push("parse_i64_ok", 3, "fn parse_i64_ok(s: str) -> bool");
                push("parse_i64", 3, "fn parse_i64(s: str) -> i64");
            } else if (qualifier == "bytes") {
                push("new", 3, "fn new(cap: i32) -> Bytes");
                push("from_text", 3, "fn from_text(s: str, cap: i32) -> Bytes");
                push("to_text", 3, "fn to_text(b: &mut Bytes) -> str");
                push("is_valid_utf8", 3, "fn is_valid_utf8(b: &mut Bytes) -> i32");
                push("len", 3, "fn len(b: &mut Bytes) -> i32");
                push("get", 3, "fn get(b: &mut Bytes, idx: i32) -> i32");
                push("push", 3, "fn push(b: &mut Bytes, v: i32) -> void");
                push("clear", 3, "fn clear(b: &mut Bytes) -> void");
                push("drop", 3, "fn drop(b: Bytes) -> void");
            } else if (qualifier == "map") {
                push("new", 3, "fn new() -> StrMap");
                push("set", 3, "fn set(m: &mut StrMap, k: str, v: str) -> void");
                push("get", 3, "fn get(m: &mut StrMap, k: str) -> str");
                push("has", 3, "fn has(m: &mut StrMap, k: str) -> i32");
                push("remove", 3, "fn remove(m: &mut StrMap, k: str) -> i32");
                push("len", 3, "fn len(m: &mut StrMap) -> i32");
                push("keys", 3, "fn keys(m: &mut StrMap) -> str");
                push("drop", 3, "fn drop(m: StrMap) -> void");
            } else if (qualifier == "json") {
                push("valid", 3, "fn valid(s: str) -> i32");
                push("has", 3, "fn has(s: str, ptr: str) -> i32");
                push("get_str", 3, "fn get_str(s: str, ptr: str) -> str");
                push("get_i64", 3, "fn get_i64(s: str, ptr: str) -> i64");
                push("get_num_str", 3, "fn get_num_str(s: str, ptr: str) -> str");
                push("is_str", 3, "fn is_str(s: str, ptr: str) -> i32");
                push("is_i64", 3, "fn is_i64(s: str, ptr: str) -> i32");
                push("escape", 3, "fn escape(s: str) -> str");
                push("array_len", 3, "fn array_len(s: str, ptr: str) -> i32");
            } else if (qualifier == "tcp") {
                push("listen_loopback_plaintext", 3, "fn listen_loopback_plaintext(port: i32) -> TcpListener");
                push("listen_addr", 3, "fn listen_addr(host: str, port: i32) -> TcpListener");
                push("port", 3, "fn port(l: &mut TcpListener) -> i32");
                push("accept", 3, "fn accept(l: &mut TcpListener, timeout_ms: i32) -> TcpStream");
                push("connect_loopback_plaintext", 3, "fn connect_loopback_plaintext(port: i32, timeout_ms: i32) -> TcpStream");
                push("try_connect_loopback_plaintext", 3, "fn try_connect_loopback_plaintext(port: i32, timeout_ms: i32) -> TcpStream");
                push("connect_addr", 3, "fn connect_addr(host: str, port: i32, timeout_ms: i32) -> TcpStream");
                push("try_connect_addr", 3, "fn try_connect_addr(host: str, port: i32, timeout_ms: i32) -> TcpStream");
                push("connect_status", 3, "fn connect_status(s: &mut TcpStream) -> i32");
                push("read", 3, "fn read(s: &mut TcpStream, b: &mut Bytes, max: i32, timeout_ms: i32) -> i32");
                push("write", 3, "fn write(s: &mut TcpStream, b: &mut Bytes, timeout_ms: i32) -> i32");
                push("close_stream", 3, "fn close_stream(s: TcpStream) -> void");
                push("close_listener", 3, "fn close_listener(l: TcpListener) -> void");
            } else if (qualifier == "term") {
                push("is_tty", 3, "fn is_tty() -> i32");
                push("open", 3, "fn open() -> Terminal");
                push("cols", 3, "fn cols(t: &mut Terminal) -> i32");
                push("rows", 3, "fn rows(t: &mut Terminal) -> i32");
                push("write", 3, "fn write(t: &mut Terminal, b: &mut Bytes) -> i32");
                push("read_event", 3, "fn read_event(t: &mut Terminal, timeout_ms: i32) -> i32");
                push("close", 3, "fn close(t: Terminal) -> void");
            } else if (qualifier == "task") {
                push("scope", 3, "fn scope(body)");
                push("timeout_at", 3, "fn timeout_at(deadline: i32, body)");
                push("supervise", 3, "async fn supervise(max_restarts: i32, window: i32, child, on_fail: fn(i32)) -> bool");
                push("Priority", 13, "enum Priority { Low, Normal, High }");
            } else if (qualifier == "channel") {
                push("bounded", 3, "fn bounded(cap: i32) -> Channel<i32>");
            } else if (qualifier == "Phi" || qualifier == "Vec" || qualifier == "Arc" ||
                       qualifier == "Cell" || qualifier == "Mutex" || qualifier == "RwLock" ||
                       qualifier == "AtomicI32" || qualifier == "Point3") {
                push("new", 3, "fn new(...)");
            } else if (qualifier == "LockError") {
                push("Poisoned", 20, "LockError::Poisoned");
                push("WouldBlock", 20, "LockError::WouldBlock");
            } else if (qualifier == "Duration") {
                push("from_secs_f64", 3, "fn from_secs_f64(secs: f64) -> Duration");
            } else if (qualifier == "String") {
                push("from", 3, "fn from(s: str) -> String");
            } else if (qualifier == "Affine") {
                push("flip_xy", 3, "fn flip_xy() -> Affine");
            } else if (qualifier == "u8") {
                push("try_from", 3, "fn try_from(v: i32) -> Option<u8>");
            } else if (qualifier == "Cel" || qualifier == "DegF") {
                push("from_absolute", 3, "fn from_absolute(v)");
            } else if (qualifier == "loinc" || qualifier == "snomed" || qualifier == "kcd8" || qualifier == "kcd9") {
                push("parse", 3, "fn parse(code: str) -> Result");
            } else if (qualifier == "RoundingMode") {
                push("Trunc", 20, "RoundingMode::Trunc");
                push("Floor", 20, "RoundingMode::Floor");
                push("Ceil", 20, "RoundingMode::Ceil");
                push("HalfUp", 20, "RoundingMode::HalfUp");
                push("HalfEven", 20, "RoundingMode::HalfEven");
            }
            }
        }
    } else if (!is_import_line && word_start >= 1 && line[word_start - 1] == '.' &&
               !(word_start >= 2 && line[word_start - 2] == '.')) {
        // Case 3: Dot completion `<receiver>.<prefix>` via live checker types.
        const std::size_t dot_col = word_start - 1;
        std::size_t r = dot_col;
        while (r > 0 && (line[r - 1] == ' ' || line[r - 1] == '\t')) --r;
        const std::size_t recv_end = r;
        while (r > 0) {
            const char c = line[r - 1];
            if (c == ')' || c == ']') {
                const char open = (c == ')') ? '(' : '[';
                const char close = c;
                int depth = 1;
                --r;
                bool in_str = false;
                while (r > 0 && depth > 0) {
                    --r;
                    if (line[r] == '"' && (r == 0 || line[r - 1] != '\\')) in_str = !in_str;
                    if (!in_str) {
                        if (line[r] == close) ++depth;
                        else if (line[r] == open) --depth;
                    }
                }
                continue;
            }
            if (is_ident_or_utf8(c) || c == '.') {
                --r;
                continue;
            }
            if (c == ':' && r >= 2 && line[r - 2] == ':') {
                r -= 2;
                continue;
            }
            break;
        }
        while (r < recv_end && line[r] == '.') ++r;
        const std::string recv_text = line.substr(r, recv_end - r);

        if (!recv_text.empty()) {
            const int target_line = static_cast<int>(line_idx) + 1;
            const bool has_bom = (line_idx == 0) && text.starts_with("\xEF\xBB\xBF");
            const int col_start = utf8_byte_to_codepoint_col(line, r, has_bom);
            const int col_end = utf8_byte_to_codepoint_col(line, recv_end, has_bom);
            const auto reader = make_doc_reader(session);
            const std::string label = uri_to_path(uri) ? uri_to_path(uri)->string() : uri;

            std::optional<salus::Program> solved_prog;
            std::optional<salus::detail::Analysis> solved_analysis;
            std::optional<salus::detail::Type> solved_type;
            std::optional<salus::Program> parsed_cand_prog;
            std::string parsed_cand_src;

            const auto variants = build_dot_shadow_variants(text, line_idx, dot_col, word_end);
            for (const std::string& candidate : variants) {
                try {
                    salus::Program cand_prog = salus::parse(candidate);
                    try {
                        std::vector<salus::modules::File> files{{label, candidate, {}}};
                        if (root && salus::modules::first_local_import(cand_prog)) {
                            try {
                                salus::modules::link(cand_prog, root, files, reader);
                            } catch (const salus::Diagnostic&) {
                                try {
                                    salus::modules::link_standard(cand_prog);
                                } catch (...) {
                                }
                            }
                        } else {
                            try {
                                salus::modules::link_standard(cand_prog);
                            } catch (...) {
                            }
                        }
                        salus::detail::Analysis cand_analysis;
                        salus::detail::analyze_document(cand_prog, cand_analysis);
                        if (const salus::Expr* expr = find_expr_in_program(cand_prog, target_line, col_start, col_end)) {
                            if (const auto eit = cand_analysis.exprs.find(expr); eit != cand_analysis.exprs.end()) {
                                solved_type = eit->second.type;
                                solved_prog = std::move(cand_prog);
                                solved_analysis = std::move(cand_analysis);
                                break;
                            }
                        }
                    } catch (...) {
                    }
                    if (!parsed_cand_prog) {
                        parsed_cand_prog = std::move(cand_prog);
                        parsed_cand_src = candidate;
                    }
                } catch (...) {
                }
            }

            if (solved_type && solved_prog && solved_analysis) {
                emit_member_completions_for_type(*solved_type, *solved_prog, *solved_analysis, push);
            } else {
                const std::size_t recv_offset = utf16_pos_to_offset(text, line_idx, 0) + r;
                std::optional<salus::Program> recovered_prog;
                std::string recovered_src;
                const salus::Program* check_prog = nullptr;
                const std::string* check_src = nullptr;
                bool check_parse_clean = false;
                if (parsed_cand_prog) {
                    check_prog = &*parsed_cand_prog;
                    check_src = &parsed_cand_src;
                    check_parse_clean = true;
                } else {
                    const std::string& seed = variants.empty() ? text : variants.front();
                    try {
                        std::vector<salus::Diagnostic> ignored;
                        recovered_prog.emplace(salus::parse_for_check(seed, ignored, 64));
                        check_prog = &*recovered_prog;
                        check_src = &seed;
                        check_parse_clean = ignored.empty();
                    } catch (...) {
                    }
                }
                const TaskScopeBinderState cur_scope_state = (check_prog && check_src)
                    ? classify_enclosing_task_scope_binder(
                          *check_prog, *check_src, recv_offset, target_line, recv_text, check_parse_clean)
                    : TaskScopeBinderState::Unparsed;
                if (cur_scope_state == TaskScopeBinderState::Active) {
                    salus::detail::Type ts;
                    ts.kind = salus::detail::Kind::TaskScope;
                    salus::detail::Analysis empty_analysis;
                    emit_member_completions_for_type(ts, *check_prog, empty_analysis, push);
                } else if (cur_scope_state == TaskScopeBinderState::Shadowed) {
                    emit_completions_from_syntax_fallback(text, recv_text, target_line, push);
                } else {
                    const auto doc_it = session.docs.find(uri);
                    const LspSession::CachedDoc* cdoc = doc_it != session.docs.end() ? &doc_it->second : nullptr;
                    auto fallback_ty = infer_type_from_last_good(cdoc, recv_text, target_line);
                    if (fallback_ty && fallback_ty->kind == salus::detail::Kind::TaskScope &&
                        cur_scope_state == TaskScopeBinderState::ConfirmedAbsent) {
                        fallback_ty.reset();
                    }
                    if (fallback_ty && cdoc && cdoc->last_good_program && cdoc->last_good_analysis) {
                        emit_member_completions_for_type(*fallback_ty, *cdoc->last_good_program,
                                                         *cdoc->last_good_analysis, push);
                    } else if (cur_scope_state == TaskScopeBinderState::Unparsed &&
                               cdoc && cdoc->last_good_program &&
                               classify_enclosing_task_scope_binder(
                                   *cdoc->last_good_program, text, recv_offset, target_line, recv_text, true) ==
                                   TaskScopeBinderState::Active) {
                        salus::detail::Type ts;
                        ts.kind = salus::detail::Kind::TaskScope;
                        emit_member_completions_for_type(ts, *cdoc->last_good_program,
                                                         *cdoc->last_good_analysis, push);
                    } else {
                        emit_completions_from_syntax_fallback(text, recv_text, target_line, push);
                    }
                }
            }
        }
    } else {
        // Case 4: Document symbols + keywords + real built-in types
        const auto inspected = JsonParser(inspect_document_json(session, uri, text)).parse();
        if (inspected && inspected->get("symbols")) {
            for (const auto& sym : inspected->get("symbols")->as_array()) {
                const std::string name = sym.get("name") ? sym.get("name")->as_string() : "";
                if (name.empty()) continue;
                const int kind = sym.get("kind") ? static_cast<int>(sym.get("kind")->as_int(6)) : 6;
                const std::string detail = sym.get("detail") ? sym.get("detail")->as_string() : "";
                push(name, kind == 12 ? 3 : kind == 23 ? 22 : kind == 10 ? 13 : kind == 8 ? 5 : 6, detail);
            }
        }
        static const char* kKeywords[] = {
            "fn", "let", "var", "const", "struct", "enum", "export", "import", "module",
            "return", "if", "else", "while", "for", "in", "match", "async", "await",
            "pre", "post", "assert", "true", "false", "Some", "None", "Ok", "Err",
            "concept", "impl",
        };
        for (const char* kw : kKeywords) push(kw, 14, "keyword");
        static const char* kTypes[] = {
            "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "usize", "f32", "f64", "bool", "char", "str", "String",
            "void", "Vec", "Option", "Result", "Phi", "Arc", "Cell", "Mutex", "RwLock", "MutexGuard",
            "RwLockReadGuard", "RwLockWriteGuard", "LockError", "AtomicI32", "Bytes",
            "TcpListener", "TcpStream", "Terminal", "StrMap", "Duration",
        };
        for (const char* ty : kTypes) push(ty, 25, "type");
    }

    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out.push_back(',');
        out += items[i];
    }
    out.push_back(']');
    return out;
}

} // namespace salus::cli::lsp_detail
