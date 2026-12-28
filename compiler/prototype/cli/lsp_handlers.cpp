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

std::optional<std::string> resolve_cross_file_definition(LspSession& session, const std::string& uri,
                                                         const std::string& text, std::int64_t line_idx,
                                                         std::int64_t ch_idx) {
    const auto qual = qualified_ident_at(text, line_idx, ch_idx);
    if (!qual) return std::nullopt;
    const auto aliases = parse_import_aliases(session, uri, text);
    const auto it = aliases.find(qual->first);
    if (it != aliases.end()) {
        const auto mod =
            resolve_imported_module(session, it->second, module_root_for(session, uri, session.workspace_root));
        if (mod && mod->program && !mod->uri.empty()) {
            std::optional<salus::Position> found;
            for (const auto& fn : mod->program->functions) {
                if (fn.name == qual->second) { found = fn.pos; break; }
            }
            if (!found) {
                for (const auto& st : mod->program->structures) {
                    if (st.name == qual->second) { found = st.pos; break; }
                }
            }
            if (!found) {
                for (const auto& c : mod->program->constants) {
                    if (c.name == qual->second) { found = c.pos; break; }
                }
            }
            if (found) {
                const int ln = std::max(0, found->line - 1);
                const auto [col, end_col] = token_span_utf16(mod->text, found->line, found->column);
                return "{\"uri\":" + salus::editor::json_quoted(mod->uri) +
                       ",\"range\":{\"start\":{\"line\":" + std::to_string(ln) + ",\"character\":" +
                       std::to_string(col) + "},\"end\":{\"line\":" + std::to_string(ln) + ",\"character\":" +
                       std::to_string(std::max(end_col, col + static_cast<int>(qual->second.size()))) + "}}}";
            }
        }
    }
    return std::nullopt;
}

std::map<std::string, std::string> collect_workspace_files(
    const std::optional<std::filesystem::path>& workspace_root,
    const std::unordered_map<std::string, LspSession::CachedDoc>& docs,
    const std::string* pinned_uri) {
    std::map<std::string, std::string> files;
    std::unordered_map<std::string, std::string> canon_to_uri;
    if (workspace_root && std::filesystem::is_directory(*workspace_root)) {
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(*workspace_root, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            const auto& p = it->path();
            const std::string fname = p.filename().string();
            if (it->is_directory(ec)) {
                if (fname == ".git" || fname == ".salus-build" || fname == "build" || fname == "node_modules") {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (p.extension() != ".sal") continue;
            if (const auto text = salus::cli::read_file(p.string())) {
                const std::string fu = path_to_uri(p);
                const std::string ckey = canonical_uri_key(fu);
                if (const auto prev = canon_to_uri.find(ckey); prev != canon_to_uri.end() && prev->second != fu) {
                    files.erase(prev->second);
                }
                canon_to_uri[ckey] = fu;
                files[fu] = *text;
            }
        }
    }
    const std::optional<std::string> pinned_key =
        (pinned_uri && docs.contains(*pinned_uri))
            ? std::optional<std::string>(canonical_uri_key(*pinned_uri))
            : std::nullopt;
    std::vector<std::pair<std::string, const LspSession::CachedDoc*>> sorted_docs;
    sorted_docs.reserve(docs.size());
    for (const auto& [u, doc] : docs) sorted_docs.emplace_back(u, &doc);
    std::sort(sorted_docs.begin(), sorted_docs.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::unordered_map<std::string, std::pair<std::string, std::uint64_t>> chosen_open;
    for (const auto& [u, doc] : sorted_docs) {
        const std::string ckey = canonical_uri_key(u);
        if (pinned_key && ckey == *pinned_key && u != *pinned_uri) continue;
        const auto cit = chosen_open.find(ckey);
        bool pick = (cit == chosen_open.end());
        if (!pick && !(pinned_key && ckey == *pinned_key)) {
            if (doc->rev != cit->second.second) {
                pick = doc->rev > cit->second.second;
            }
        }
        if (pick) {
            if (const auto prev = canon_to_uri.find(ckey); prev != canon_to_uri.end() && prev->second != u) {
                files.erase(prev->second);
            }
            chosen_open[ckey] = {u, doc->rev};
            canon_to_uri[ckey] = u;
            files[u] = doc->text;
        }
    }
    return files;
}

template <class Callback>
void scan_masked_occurrences(const std::string& orig, const std::string& masked, const std::string& needle,
                             const Callback& cb) {
    int line_no = 0;
    std::size_t line_start = 0;
    while (line_start <= orig.size()) {
        const auto nl = orig.find('\n', line_start);
        const std::size_t line_len = (nl == std::string::npos) ? (orig.size() - line_start) : (nl - line_start);
        const std::string_view orig_line = std::string_view(orig).substr(line_start, line_len);
        const std::string_view code_line = std::string_view(masked).substr(line_start, line_len);
        std::size_t pos = 0;
        while ((pos = code_line.find(needle, pos)) != std::string_view::npos) {
            cb(line_no, line_start, orig_line, code_line, pos);
            pos += needle.size();
        }
        if (nl == std::string::npos) break;
        line_start = nl + 1;
        ++line_no;
    }
}

bool is_inside_statement_keyword(const std::string& masked, std::size_t abs, std::string_view kw) {
    if (masked.empty()) return false;
    const std::size_t limit = std::min(abs, masked.size());
    const auto semi = limit > 0 ? masked.rfind(';', limit - 1) : std::string::npos;
    std::size_t pos = limit;
    while (true) {
        const std::size_t found = masked.rfind(kw, pos);
        if (found == std::string::npos) return false;
        if (semi != std::string::npos && found < semi) return false;
        const bool left_ok = (found == 0) || !is_ident_char(masked[found - 1]);
        const std::size_t after = found + kw.size();
        const bool right_ok = (after >= masked.size()) || !is_ident_char(masked[after]);
        if (left_ok && right_ok) return true;
        if (found == 0) return false;
        pos = found - 1;
    }
}

std::vector<std::string> find_qualified_member_ranges(const std::string& text, const std::string& alias,
                                                      const std::string& member) {
    std::vector<std::string> ranges;
    if (alias.empty() || member.empty()) return ranges;
    const std::string masked = mask_salus_comments_and_strings(text);
    if (masked.size() != text.size()) return ranges;
    scan_masked_occurrences(text, masked, member,
        [&](int line_no, std::size_t line_start, std::string_view line, std::string_view code_line, std::size_t pos) {
            const bool left_ok = pos == 0 || !is_ident_char(code_line[pos - 1]);
            const bool right_ok =
                pos + member.size() == code_line.size() || !is_ident_char(code_line[pos + member.size()]);
            if (!left_ok || !right_ok) return;
            const std::size_t abs = line_start + pos;
            std::size_t p = abs;
            while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
            if (p < 2 || masked[p - 1] != ':' || masked[p - 2] != ':') return;
            p -= 2;
            while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
            std::size_t qual_end = p;
            std::size_t qual_start = qual_end;
            while (qual_start > 0 && is_ident_char(masked[qual_start - 1])) --qual_start;
            if (qual_end - qual_start != alias.size() ||
                std::string_view(masked).substr(qual_start, alias.size()) != alias)
                return;
            if (preceded_by_member_sep(masked, qual_start)) return;
            if (is_inside_statement_keyword(masked, abs, "import") ||
                is_inside_statement_keyword(masked, abs, "module"))
                return;
            ranges.push_back(make_range_json(line_no, utf8_byte_to_utf16(line, pos),
                                             utf8_byte_to_utf16(line, pos + member.size())));
        });
    return ranges;
}

std::optional<CrossFileSymbol> resolve_linked_export_origin(
    LspSession& session, const std::optional<std::filesystem::path>& root,
    const std::string& mod_name, const std::string& member_name,
    std::set<std::string>& visited, const std::string* pinned_uri = nullptr) {
    const auto mod = resolve_imported_module(session, mod_name, root, true, pinned_uri);
    if (!mod || !mod->program || mod->uri.empty()) return std::nullopt;
    const std::string visit_key = canonical_uri_key(mod->uri) + "|" + member_name;
    if (!visited.insert(visit_key).second) return std::nullopt;

    std::optional<salus::Position> found;
    bool is_type = false;
    bool is_generic_type = false;
    for (const auto& fn : mod->program->functions) {
        if (fn.exported && fn.name == member_name) { found = fn.pos; break; }
    }
    if (!found) {
        for (const auto& st : mod->program->structures) {
            if (st.exported && st.name == member_name) {
                found = st.pos;
                is_type = true;
                is_generic_type = st.type_parameter.has_value();
                break;
            }
        }
    }
    if (!found) {
        for (const auto& c : mod->program->constants) {
            if (c.exported && c.name == member_name) { found = c.pos; break; }
        }
    }
    if (found) {
        const auto rng = ident_range_at_pos(mod->text, *found, member_name);
        if (!rng) return std::nullopt;
        return CrossFileSymbol{mod_name, member_name, mod->uri, *rng, is_type, is_generic_type};
    }

    std::optional<std::filesystem::path> mod_root;
    if (const auto mod_path = uri_to_path(mod->uri)) {
        if (const auto proj = resolve_project_for(session, *mod_path); proj && !proj->entry_dir.empty()) {
            mod_root = proj->entry_dir;
        }
    }
    if (!mod_root && root &&
        canonical_uri_key(mod->uri) == normalize_path_key(*root / module_relative_file(mod_name))) {
        mod_root = root;
    }
    if (!mod_root && session.workspace_root &&
        canonical_uri_key(mod->uri) == normalize_path_key(*session.workspace_root / module_relative_file(mod_name))) {
        mod_root = session.workspace_root;
    }
    if (!mod_root) {
        mod_root = module_root_for(session, mod->uri, root ? root : session.workspace_root, pinned_uri);
    }
    for (const auto& imp : mod->program->imports) {
        for (const auto& rx : imp.reexports) {
            if (rx.binding().name == member_name) {
                if (!rx.alias.name.empty()) return std::nullopt;
                return resolve_linked_export_origin(
                    session, mod_root, imp.name, rx.member.name, visited, pinned_uri);
            }
        }
    }
    return std::nullopt;
}

bool import_resolves_to_symbol(LspSession& session, const std::string& file_uri,
                                const std::string& mod_name, const std::string& exported_name,
                                const CrossFileSymbol& xsym, const std::string* pinned_uri = nullptr) {
    if (exported_name != xsym.member_name) return false;
    const std::string* active_pin = pinned_uri ? pinned_uri : &file_uri;
    const auto root = module_root_for(session, file_uri, session.workspace_root, active_pin);
    std::set<std::string> visited;
    const auto origin = resolve_linked_export_origin(session, root, mod_name, exported_name, visited, active_pin);
    return origin && origin->member_name == xsym.member_name &&
           canonical_uri_key(origin->decl_uri) == canonical_uri_key(xsym.decl_uri);
}

std::vector<std::string> find_imported_member_ranges(const std::string& text, const ParsedImports& imports,
                                                     const CrossFileSymbol& xsym, LspSession& session,
                                                     const std::string& file_uri,
                                                     const std::string* pinned_uri = nullptr) {
    std::vector<std::string> ranges;
    for (const auto& [alias, mod] : imports.aliases) {
        if (import_resolves_to_symbol(session, file_uri, mod, xsym.member_name, xsym, pinned_uri)) {
            auto r = find_qualified_member_ranges(text, alias, xsym.member_name);
            ranges.insert(ranges.end(), std::make_move_iterator(r.begin()), std::make_move_iterator(r.end()));
        }
    }
    bool match_bare = false;
    for (const auto& wmod : imports.wildcards) {
        if (import_resolves_to_symbol(session, file_uri, wmod, xsym.member_name, xsym, pinned_uri)) {
            match_bare = true;
            break;
        }
    }
    bool has_selection_pos = false;
    for (const auto& sel : imports.selections) {
        if (import_resolves_to_symbol(session, file_uri, sel.module_name, sel.orig_name, xsym, pinned_uri)) {
            if (sel.member_pos.line > 0) {
                if (const auto r = ident_range_at_pos(text, sel.member_pos, sel.orig_name)) {
                    ranges.push_back(*r);
                    has_selection_pos = true;
                }
            }
            if (!sel.reexported && !sel.has_alias) match_bare = true;
        }
    }
    if (!has_selection_pos && !match_bare) return ranges;

    const std::string masked = mask_salus_comments_and_strings(text);

    if (match_bare) {
        std::set<std::tuple<std::int64_t, std::int64_t, std::int64_t, std::int64_t>> local_occ_ranges;
        if (const auto inspected = JsonParser(inspect_document_json(session, file_uri, text)).parse();
            inspected && inspected->get("occurrences")) {
            for (const auto& occ : inspected->get("occurrences")->as_array()) {
                if (!occ.get("symbol") || !occ.get("symbol")->is_int() || occ.get("symbol")->as_int() < 0)
                    continue;
                const auto* rng = occ.get("range");
                const auto* st = rng ? rng->get("start") : nullptr;
                const auto* en = rng ? rng->get("end") : nullptr;
                if (!st || !en || !st->get("line") || !st->get("character") ||
                    !en->get("line") || !en->get("character"))
                    continue;
                local_occ_ranges.emplace(
                    st->get("line")->as_int(), st->get("character")->as_int(),
                    en->get("line")->as_int(), en->get("character")->as_int());
            }
        }
        scan_masked_occurrences(text, masked, xsym.member_name,
            [&](int line_no, std::size_t line_start, std::string_view line, std::string_view code_line, std::size_t pos) {
                const bool left_ok = pos == 0 || !is_ident_char(code_line[pos - 1]);
                const bool right_ok =
                    pos + xsym.member_name.size() == code_line.size() ||
                    !is_ident_char(code_line[pos + xsym.member_name.size()]);
                if (!left_ok || !right_ok) return;
                const std::size_t abs = line_start + pos;
                if (preceded_by_member_sep(masked, abs)) return;
                if (is_inside_statement_keyword(masked, abs, "import") ||
                    is_inside_statement_keyword(masked, abs, "module"))
                    return;
                if (followed_by_single_colon(masked, abs + xsym.member_name.size())) return;
                const int sc = utf8_byte_to_utf16(line, pos);
                const int ec = utf8_byte_to_utf16(line, pos + xsym.member_name.size());
                if (local_occ_ranges.contains({line_no, sc, line_no, ec})) return;
                ranges.push_back(make_range_json(line_no, sc, ec));
            });
    }
    return ranges;
}

std::string build_workspace_symbols(LspSession& session, const std::string& query) {
    const std::string q_lower = to_lower_ascii(query);
    const auto files = collect_workspace_files(session.workspace_root, session.docs);
    std::vector<std::string> results;
    auto push_sym = [&](const std::string& name, int kind, const std::string& uri, const std::string& text,
                        salus::Position pos) {
        if (!q_lower.empty() && to_lower_ascii(name).find(q_lower) == std::string::npos) return;
        const auto rng = ident_range_at_pos(text, pos, name);
        const std::string range_json = rng ? *rng
                                           : make_range_json(std::max(0, pos.line - 1), std::max(0, pos.column - 1),
                                                             std::max(0, pos.column - 1) + static_cast<int>(name.size()));
        results.push_back("{\"name\":" + salus::editor::json_quoted(name) +
                          ",\"kind\":" + std::to_string(kind) +
                          ",\"location\":{\"uri\":" + salus::editor::json_quoted(uri) +
                          ",\"range\":" + range_json + "}}");
    };
    for (const auto& [uri, text] : files) {
        std::shared_ptr<const salus::Program> prog;
        if (session.docs.contains(uri)) {
            prog = get_parsed_program(session, uri, text);
        } else if (const auto p = uri_to_path(uri)) {
            const std::string key = normalize_path_key(*p);
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(*p, ec);
            if (!ec) {
                if (const auto cit = session.module_cache.find(key);
                    cit != session.module_cache.end() && cit->second.mtime == mtime && cit->second.program) {
                    prog = cit->second.program;
                } else {
                    try {
                        auto parsed = std::make_shared<salus::Program>(salus::parse(text));
                        session.module_cache[key] = LspSession::CachedModule{mtime, text, parsed};
                        prog = std::move(parsed);
                    } catch (...) {
                    }
                }
            }
        }
        if (!prog) {
            try {
                prog = std::make_shared<salus::Program>(salus::parse(text));
            } catch (...) {
            }
        }
        if (prog) {
            for (const auto& fn : prog->functions) push_sym(fn.name, 12, uri, text, fn.pos);
            for (const auto& st : prog->structures) push_sym(st.name, st.variants ? 10 : 23, uri, text, st.pos);
            for (const auto& c : prog->constants) push_sym(c.name, 14, uri, text, c.pos);
        }
    }
    std::string out = "[";
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (i) out.push_back(',');
        out += results[i];
    }
    out.push_back(']');
    return out;
}

std::string build_signature_help(LspSession& session, const std::string& uri, const std::string& text,
                                 std::int64_t line_idx, std::int64_t ch_idx) {
    const std::size_t offset = utf16_pos_to_offset(text, line_idx, ch_idx);

    int depth = 0;
    int active_param = 0;
    std::size_t open_paren = std::string::npos;
    for (std::size_t i = offset; i > 0; --i) {
        const char c = text[i - 1];
        if (c == ')') ++depth;
        else if (c == '(') {
            if (depth == 0) { open_paren = i - 1; break; }
            --depth;
        } else if (c == ',' && depth == 0) {
            ++active_param;
        }
    }
    if (open_paren == std::string::npos) return "null";

    std::size_t end = open_paren;
    while (end > 0 && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    std::size_t start = end;
    while (start > 0 && is_ident_char(text[start - 1])) --start;
    if (start == end) return "null";
    const std::string fn_name = text.substr(start, end - start);

    std::string qualifier;
    if (start >= 2 && text[start - 1] == ':' && text[start - 2] == ':') {
        std::size_t q_end = start - 2;
        std::size_t q_start = q_end;
        while (q_start > 0 && is_ident_char(text[q_start - 1])) --q_start;
        qualifier = text.substr(q_start, q_end - q_start);
    }

    auto format_fn_sig = [&](const salus::Function& fn) -> std::string {
        std::string label = "fn " + fn.name + "(";
        std::string params_json = "[";
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            if (i) { label += ", "; params_json.push_back(','); }
            const std::string plabel = fn.params[i].name + ": " + fn.params[i].type.name;
            label += plabel;
            params_json += "{\"label\":" + salus::editor::json_quoted(plabel) + "}";
        }
        params_json.push_back(']');
        label += ")";
        if (!fn.result.name.empty() && fn.result.name != "void") label += " -> " + fn.result.name;
        const int clamped = fn.params.empty() ? 0 : std::min<int>(active_param, static_cast<int>(fn.params.size()) - 1);
        return "{\"signatures\":[{\"label\":" + salus::editor::json_quoted(label) +
               ",\"parameters\":" + params_json + "}],\"activeSignature\":0,\"activeParameter\":" +
               std::to_string(clamped) + "}";
    };

    if (!qualifier.empty()) {
        const auto aliases = parse_import_aliases(session, uri, text);
        if (const auto it = aliases.find(qualifier); it != aliases.end()) {
            if (const auto mod = resolve_imported_module(
                    session, it->second, module_root_for(session, uri, session.workspace_root));
                mod && mod->program) {
                for (const auto& fn : mod->program->functions) {
                    if (fn.exported && fn.name == fn_name) return format_fn_sig(fn);
                }
            }
        }
        return "null";
    }

    // Parse current doc (tolerant fallback: strip incomplete current call line if needed)
    if (const auto prog = get_parsed_program(session, uri, text)) {
        for (const auto& fn : prog->functions) {
            if (fn.name == fn_name) return format_fn_sig(fn);
        }
        const auto imports = parse_import_info(session, uri, text);
        const auto root = module_root_for(session, uri, session.workspace_root);
        for (const auto& sel : imports.selections) {
            if (sel.local_name != fn_name) continue;
            if (const auto mod = resolve_imported_module(session, sel.module_name, root); mod && mod->program) {
                for (const auto& fn : mod->program->functions) {
                    if (fn.exported && fn.name == sel.orig_name) return format_fn_sig(fn);
                }
            }
        }
        for (const auto& wmod : imports.wildcards) {
            if (const auto mod = resolve_imported_module(session, wmod, root); mod && mod->program) {
                for (const auto& fn : mod->program->functions) {
                    if (fn.exported && fn.name == fn_name) return format_fn_sig(fn);
                }
            }
        }
    } else {
        // Fallback: scan lines for `fn <fn_name>(` signature when file is mid-edit
        std::size_t pos = 0;
        const std::string needle = "fn " + fn_name + "(";
        while ((pos = text.find(needle, pos)) != std::string::npos) {
            const bool left_ok = pos == 0 || !is_ident_char(text[pos - 1]);
            if (left_ok) {
                const auto close_p = text.find(')', pos + needle.size());
                const auto brace = text.find('{', pos + needle.size());
                if (close_p != std::string::npos && (brace == std::string::npos || close_p < brace)) {
                    const std::string param_str = text.substr(pos + needle.size(), close_p - (pos + needle.size()));
                    std::string ret_str;
                    if (brace != std::string::npos) {
                        ret_str = text.substr(close_p + 1, brace - (close_p + 1));
                        while (!ret_str.empty() && std::isspace(static_cast<unsigned char>(ret_str.back()))) ret_str.pop_back();
                        while (!ret_str.empty() && std::isspace(static_cast<unsigned char>(ret_str.front()))) ret_str.erase(ret_str.begin());
                    }
                    std::string label = "fn " + fn_name + "(" + param_str + ")" + (ret_str.empty() ? "" : " " + ret_str);
                    std::vector<std::string> plist;
                    std::size_t ps = 0;
                    while (ps < param_str.size()) {
                        const auto comma = param_str.find(',', ps);
                        std::string item = param_str.substr(ps, comma == std::string::npos ? std::string::npos : comma - ps);
                        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front()))) item.erase(item.begin());
                        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back()))) item.pop_back();
                        if (!item.empty()) plist.push_back(item);
                        if (comma == std::string::npos) break;
                        ps = comma + 1;
                    }
                    std::string params_json = "[";
                    for (std::size_t i = 0; i < plist.size(); ++i) {
                        if (i) params_json.push_back(',');
                        params_json += "{\"label\":" + salus::editor::json_quoted(plist[i]) + "}";
                    }
                    params_json.push_back(']');
                    const int clamped = plist.empty() ? 0 : std::min<int>(active_param, static_cast<int>(plist.size()) - 1);
                    return "{\"signatures\":[{\"label\":" + salus::editor::json_quoted(label) +
                           ",\"parameters\":" + params_json + "}],\"activeSignature\":0,\"activeParameter\":" +
                           std::to_string(clamped) + "}";
                }
            }
            pos += needle.size();
        }
    }
    return "null";
}

std::string build_inlay_hints(LspSession& session, const std::string& uri, const std::string& text, const Json* range_json) {
    const auto inspected = JsonParser(inspect_document_json(session, uri, text)).parse();
    if (!inspected || !inspected->get("symbols")) return "[]";
    const auto lines = split_lines_view(text);
    const auto& syms = inspected->get("symbols")->as_array();
    std::set<std::pair<std::int64_t, std::int64_t>> seen;
    std::vector<std::string> hints;
    for (const auto& sym : syms) {
        if (!sym.get("kind") || sym.get("kind")->as_int() != 13) continue;
        if (!sym.get("detail") || !sym.get("detail")->is_string()) continue;
        const std::string& detail = sym.get("detail")->as_string();
        if (!detail.starts_with("let ") && !detail.starts_with("var ")) continue;
        const auto colon = detail.find(": ");
        if (colon == std::string::npos) continue;
        const std::string type_str = detail.substr(colon + 2);
        if (type_str.empty() || type_str.find("<error>") != std::string::npos || type_str == "<unknown>") continue;

        const auto* sel = sym.get("selectionRange");
        const auto* end_pos = sel ? sel->get("end") : nullptr;
        if (!end_pos) continue;
        const auto line = end_pos->get("line") ? end_pos->get("line")->as_int(-1) : -1;
        const auto ch = end_pos->get("character") ? end_pos->get("character")->as_int(-1) : -1;
        if (line < 0 || ch < 0 || static_cast<std::size_t>(line) >= lines.size()) continue;
        if (range_json && !pos_in_range(line, ch, *range_json)) continue;

        const std::string_view line_text = lines[static_cast<std::size_t>(line)];
        std::size_t after = utf16_to_utf8_byte(line_text, ch);
        while (after < line_text.size() && (line_text[after] == ' ' || line_text[after] == '\t')) ++after;
        if (after < line_text.size() && line_text[after] == ':') continue;
        if (!seen.emplace(line, ch).second) continue;

        hints.push_back("{\"position\":{\"line\":" + std::to_string(line) + ",\"character\":" +
                        std::to_string(ch) + "},\"label\":" + salus::editor::json_quoted(": " + type_str) +
                        ",\"kind\":1,\"paddingLeft\":false,\"paddingRight\":false}");
    }
    std::string out = "[";
    for (std::size_t i = 0; i < hints.size(); ++i) {
        if (i) out.push_back(',');
        out += hints[i];
    }
    out.push_back(']');
    return out;
}

std::string build_semantic_tokens(LspSession& session, const std::string& uri, const std::string& text) {
    const auto inspected = JsonParser(inspect_document_json(session, uri, text)).parse();
    if (!inspected || !inspected->get("occurrences") || !inspected->get("symbols")) return "{\"data\":[]}";
    const auto& syms = inspected->get("symbols")->as_array();
    const auto& occs = inspected->get("occurrences")->as_array();

    // Compute line start byte offsets for mapping occurrences to unsafe { ... } spans.
    std::vector<std::size_t> line_starts{0};
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n') line_starts.push_back(i + 1);
    }
    const auto lines = split_lines_view(text);
    const std::string masked = mask_salus_comments_and_strings(text);
    std::vector<std::pair<std::size_t, std::size_t>> unsafe_spans;
    for (std::size_t pos = 0; (pos = masked.find("unsafe", pos)) != std::string::npos;) {
        const bool left_ok = pos == 0 || !is_ident_char(masked[pos - 1]);
        const bool right_ok = pos + 6 >= masked.size() || !is_ident_char(masked[pos + 6]);
        std::size_t brace = pos + 6;
        while (brace < masked.size() &&
               (masked[brace] == ' ' || masked[brace] == '\t' || masked[brace] == '\r' || masked[brace] == '\n')) {
            ++brace;
        }
        if (left_ok && right_ok && brace < masked.size() && masked[brace] == '{') {
            int depth = 0;
            std::size_t end_b = brace;
            for (; end_b < masked.size(); ++end_b) {
                if (masked[end_b] == '{') ++depth;
                else if (masked[end_b] == '}' && --depth == 0) {
                    ++end_b;
                    break;
                }
            }
            unsafe_spans.emplace_back(pos, end_b);
        }
        pos += 6;
    }

    auto inside_unsafe = [&](std::int64_t line, std::int64_t ch) {
        if (unsafe_spans.empty() || line < 0 || static_cast<std::size_t>(line) >= line_starts.size()) return false;
        const std::size_t abs_off =
            line_starts[static_cast<std::size_t>(line)] + utf16_to_utf8_byte(lines[static_cast<std::size_t>(line)], ch);
        for (const auto& [s, e] : unsafe_spans) {
            if (abs_off >= s && abs_off < e) return true;
        }
        return false;
    };

    auto apply_domain_mods = [](std::string_view type_hint, unsigned& mods, bool is_fn) {
        if (type_hint.find("Phi<") != std::string_view::npos || type_hint.find("PatientId") != std::string_view::npos) {
            mods |= (1u << 3); // phi
        }
        auto is_ident_char = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        };
        std::string_view unit_view = type_hint;
        if (is_fn) {
            const auto arrow = type_hint.rfind(" -> ");
            unit_view = (arrow != std::string_view::npos) ? type_hint.substr(arrow + 4) : std::string_view{};
        } else {
            const auto colon = type_hint.find(": ");
            if (colon != std::string_view::npos) unit_view = type_hint.substr(colon + 2);
        }
        for (const std::string_view prefix : {"f64[", "f32[", "i32[", "i64["}) {
            std::size_t pos = 0;
            while ((pos = unit_view.find(prefix, pos)) != std::string_view::npos) {
                if (pos == 0 || !is_ident_char(unit_view[pos - 1])) {
                    std::size_t cur = pos + prefix.size();
                    int depth = 1;
                    bool has_semi = false;
                    while (cur < unit_view.size() && depth > 0) {
                        const char c = unit_view[cur];
                        if (c == '[') ++depth;
                        else if (c == ']') --depth;
                        else if (c == ';') {
                            has_semi = true;
                            break;
                        }
                        ++cur;
                    }
                    const std::size_t inner_len =
                        cur > pos + prefix.size() ? cur - (pos + prefix.size()) - 1 : 0;
                    if (depth == 0 && !has_semi && inner_len > 0) {
                        mods |= (1u << 4); // unit
                        break;
                    }
                }
                pos += prefix.size();
            }
            if (mods & (1u << 4)) break;
        }
    };

    struct TokEntry {
        std::int64_t line;
        std::int64_t start;
        std::int64_t len;
        int type;
        unsigned mods;
    };
    std::vector<TokEntry> tokens;

    for (const auto& occ : occs) {
        const auto* rng = occ.get("range");
        if (!rng) continue;
        const auto* st = rng->get("start");
        const auto* en = rng->get("end");
        if (!st || !en) continue;
        const auto sl = st->get("line") ? st->get("line")->as_int(-1) : -1;
        const auto sc = st->get("character") ? st->get("character")->as_int(-1) : -1;
        const auto el = en->get("line") ? en->get("line")->as_int(-1) : -1;
        const auto ec = en->get("character") ? en->get("character")->as_int(-1) : -1;
        if (sl < 0 || sc < 0 || sl != el || ec <= sc) continue;

        int type = -1;
        unsigned mods = 0;
        const std::string occ_detail =
            (occ.get("detail") && occ.get("detail")->is_string()) ? occ.get("detail")->as_string() : std::string{};
        if (occ.get("symbol") && occ.get("symbol")->is_int()) {
            const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int(-1));
            if (idx >= syms.size()) continue;
            const auto& sym = syms[idx];
            const auto kind = sym.get("kind") ? sym.get("kind")->as_int(0) : 0;
            const std::string sym_detail =
                (sym.get("detail") && sym.get("detail")->is_string()) ? sym.get("detail")->as_string() : std::string{};
            switch (kind) {
            case 12: type = 0; break; // function
            case 23: type = 1; break; // struct
            case 10: type = 2; break; // enum
            case 22: type = 3; break; // enumMember
            case 8:  type = 4; break; // property
            case 14: type = 5; mods |= (1u << 1); break; // variable (const) + readonly
            case 13:
                if (sym_detail.starts_with("var ")) { type = 5; mods |= (1u << 2); }
                else if (sym_detail.starts_with("let ")) { type = 5; mods |= (1u << 1); }
                else { type = 6; mods |= (1u << 1); }
                break;
            default: continue;
            }
            if (occ.get("declaration") && occ.get("declaration")->as_bool(false)) mods |= (1u << 0);
            const bool is_fn = (type == 0);
            apply_domain_mods(sym_detail, mods, is_fn);
            apply_domain_mods(occ_detail, mods, is_fn);
        } else if (occ.get("definition") || occ_detail.find(" -> ") != std::string::npos) {
            const bool is_ext_fn = occ_detail.find(" -> ") != std::string::npos ||
                                   occ_detail.starts_with("fn ") ||
                                   occ_detail.starts_with("async fn ");
            if (is_ext_fn) {
                type = 0; // external function / method call
            } else if (occ_detail.starts_with("const ")) {
                type = 5; // imported constant (variable + readonly)
                mods |= (1u << 1);
            } else if (occ_detail.find(": ") != std::string::npos) {
                type = 4; // imported field / property
            } else {
                type = 1; // imported type
            }
            apply_domain_mods(occ_detail, mods, is_ext_fn);
        } else {
            continue;
        }
        if (inside_unsafe(sl, sc)) mods |= (1u << 5);
        tokens.push_back({sl, sc, ec - sc, type, mods});
    }

    std::sort(tokens.begin(), tokens.end(), [](const TokEntry& a, const TokEntry& b) {
        if (a.line != b.line) return a.line < b.line;
        if (a.start != b.start) return a.start < b.start;
        return a.len > b.len;
    });

    std::ostringstream os;
    os << "{\"data\":[";
    bool first = true;
    std::int64_t prev_line = 0;
    std::int64_t prev_start = 0;
    std::int64_t last_line = -1;
    std::int64_t last_end = -1;
    for (const auto& tok : tokens) {
        if (tok.line == last_line && tok.start < last_end) continue;
        const std::int64_t d_line = tok.line - prev_line;
        const std::int64_t d_start = d_line == 0 ? (tok.start - prev_start) : tok.start;
        if (!first) os << ',';
        first = false;
        os << d_line << ',' << d_start << ',' << tok.len << ',' << tok.type << ',' << tok.mods;
        prev_line = tok.line;
        prev_start = tok.start;
        last_line = tok.line;
        last_end = tok.start + tok.len;
    }
    os << "]}";
    return os.str();
}

std::optional<std::string> bare_ident_at(const std::string& text, std::int64_t line_idx,
                                          std::int64_t ch_idx, const std::string* masked_text = nullptr,
                                          bool* in_import_stmt = nullptr) {
    if (in_import_stmt) *in_import_stmt = false;
    const std::string line = line_at(text, line_idx);
    if (line.empty() || ch_idx < 0) return std::nullopt;
    const std::string owned_masked = masked_text ? std::string{} : mask_salus_comments_and_strings(text);
    const std::string& masked = masked_text ? *masked_text : owned_masked;
    const std::string mline = line_at(masked, line_idx);
    if (mline.size() != line.size()) return std::nullopt;
    std::size_t col = std::min<std::size_t>(utf16_to_utf8_byte(line, ch_idx), line.size());
    if (col == line.size() && col > 0) --col;
    if (!is_ident_char(mline[col])) {
        if (col > 0 && is_ident_char(mline[col - 1])) --col;
        else return std::nullopt;
    }
    std::size_t start = col;
    while (start > 0 && is_ident_char(mline[start - 1])) --start;
    std::size_t end = col;
    while (end < mline.size() && is_ident_char(mline[end])) ++end;
    if (end <= start) return std::nullopt;
    std::size_t line_abs = 0;
    for (std::int64_t l = 0; l < line_idx && line_abs < masked.size(); ++l) {
        const auto nl = masked.find('\n', line_abs);
        if (nl == std::string::npos) {
            line_abs = masked.size();
            break;
        }
        line_abs = nl + 1;
    }
    const std::size_t abs_start = std::min(line_abs + start, masked.size());
    if (preceded_by_member_sep(masked, abs_start)) return std::nullopt;
    const std::size_t abs_end = std::min(line_abs + end, masked.size());
    if (followed_by_single_colon(masked, abs_end)) return std::nullopt;
    if (in_import_stmt) {
        if (is_inside_statement_keyword(masked, abs_start, "import") ||
            is_inside_statement_keyword(masked, abs_start, "module")) {
            *in_import_stmt = true;
        }
    }
    return mline.substr(start, end - start);
}

std::optional<CrossFileSymbol> resolve_cross_file_symbol(
    LspSession& session, const std::string& uri, const std::string& text,
    std::int64_t line_idx, std::int64_t ch_idx) {
    const auto root = module_root_for(session, uri, session.workspace_root, &uri);
    const auto imports = parse_import_info(session, uri, text, &uri);
    const std::string masked = mask_salus_comments_and_strings(text);
    auto match_exported = [&](const std::string& mod_name, const std::string& member_name)
        -> std::optional<CrossFileSymbol> {
        std::set<std::string> visited;
        return resolve_linked_export_origin(session, root, mod_name, member_name, visited, &uri);
    };

    // Case 1: cursor on qualified `<alias>::<member>`
    if (const auto qual = qualified_ident_at(text, line_idx, ch_idx, &masked)) {
        if (const auto it = imports.aliases.find(qual->first); it != imports.aliases.end()) {
            if (auto sym = match_exported(it->second, qual->second)) return sym;
        }
    }
    // Case 1a: cursor directly on a parsed import selection member (or its explicit alias)
    for (const auto& sel : imports.selections) {
        if (sel.has_alias && sel.alias_pos.line > 0) {
            if (const auto arng = ident_range_at_pos(text, sel.alias_pos, sel.local_name)) {
                if (const auto parsed_arng = JsonParser(*arng).parse();
                    parsed_arng && pos_in_range(line_idx, ch_idx, *parsed_arng)) {
                    return std::nullopt;
                }
            }
        }
        if (sel.member_pos.line > 0) {
            if (const auto mrng = ident_range_at_pos(text, sel.member_pos, sel.orig_name)) {
                if (const auto parsed_mrng = JsonParser(*mrng).parse();
                    parsed_mrng && pos_in_range(line_idx, ch_idx, *parsed_mrng)) {
                    return match_exported(sel.module_name, sel.orig_name);
                }
            }
        }
    }
    // Case 1b: cursor on a bare unaliased selective / dotted-member / wildcard identifier in code
    bool in_import_stmt = false;
    if (const auto ident = bare_ident_at(text, line_idx, ch_idx, &masked, &in_import_stmt);
        ident && !in_import_stmt) {
        for (const auto& sel : imports.selections) {
            if (!sel.reexported && !sel.has_alias && sel.local_name == *ident) {
                if (auto sym = match_exported(sel.module_name, sel.orig_name)) return sym;
            }
        }
        for (const auto& wmod : imports.wildcards) {
            if (auto sym = match_exported(wmod, *ident)) return sym;
        }
    }
    // Case 2: cursor on an exported declaration in the current file
    if (const auto prog = get_parsed_program(session, uri, text)) {
        if (prog->module_name.empty()) return std::nullopt;
        const int target_line = static_cast<int>(line_idx) + 1;
        auto match_decl = [&](const std::string& name, salus::Position pos,
                              bool is_type, bool is_generic_type = false) -> std::optional<CrossFileSymbol> {
            if (pos.line != target_line) return std::nullopt;
            const auto rng = ident_range_at_pos(text, pos, name);
            if (!rng) return std::nullopt;
            // Require cursor column to actually fall within the declaration identifier, not a parameter on the same line.
            const auto parsed_rng = JsonParser(*rng).parse();
            if (!parsed_rng || !pos_in_range(line_idx, ch_idx, *parsed_rng)) return std::nullopt;
            return CrossFileSymbol{prog->module_name, name, uri, *rng, is_type, is_generic_type};
        };
        for (const auto& fn : prog->functions) {
            if (fn.exported) if (auto r = match_decl(fn.name, fn.pos, false)) return r;
        }
        for (const auto& st : prog->structures) {
            if (st.exported) if (auto r = match_decl(st.name, st.pos, true, st.type_parameter.has_value())) return r;
        }
        for (const auto& c : prog->constants) {
            if (c.exported) if (auto r = match_decl(c.name, c.pos, false)) return r;
        }
    }
    return std::nullopt;
}

template <class Emit>
void collect_decl_file_occurrences(LspSession& session, const CrossFileSymbol& xsym,
                                   const std::map<std::string, std::string>* ws_files,
                                   bool include_decl, Emit&& emit,
                                   const std::string* pinned_uri = nullptr) {
    std::string loaded_decl_text;
    const std::string* decl_text = nullptr;
    std::string inspect_uri = xsym.decl_uri;
    const std::string decl_key = canonical_uri_key(xsym.decl_uri);
    if (const auto exact = session.docs.find(xsym.decl_uri); exact != session.docs.end()) {
        decl_text = &exact->second.text;
        inspect_uri = exact->first;
    } else if (const auto* best_doc = find_canonical_open_doc(session, decl_key, pinned_uri)) {
        decl_text = &best_doc->second.text;
        inspect_uri = best_doc->first;
    } else if (ws_files) {
        if (const auto ws_it = ws_files->find(xsym.decl_uri); ws_it != ws_files->end()) {
            decl_text = &ws_it->second;
        } else {
            for (const auto& [wu, wtext] : *ws_files) {
                if (canonical_uri_key(wu) == decl_key) {
                    decl_text = &wtext;
                    inspect_uri = wu;
                    break;
                }
            }
        }
    }
    if (!decl_text) {
        if (const auto p = uri_to_path(xsym.decl_uri)) {
            if (const auto disk_text = salus::cli::read_file(p->string())) {
                loaded_decl_text = *disk_text;
                decl_text = &loaded_decl_text;
            }
        }
    }
    if (!decl_text) return;
    const auto decl_coords = parse_range_coords(xsym.decl_range);
    if (!decl_coords) return;
    const auto [dsl, dsc, del, dec] = *decl_coords;
    const auto decl_inspected = JsonParser(inspect_document_json(session, inspect_uri, *decl_text)).parse();
    if (!decl_inspected || !decl_inspected->get("occurrences") || !decl_inspected->get("symbols")) return;
    const auto& occs = decl_inspected->get("occurrences")->as_array();
    const auto& syms = decl_inspected->get("symbols")->as_array();
    std::optional<std::int64_t> decl_sym;
    for (const auto& occ : occs) {
        const auto* rng = occ.get("range");
        if (!rng || !pos_in_range(dsl, dsc, *rng)) continue;
        if (occ.get("symbol") && occ.get("symbol")->is_int() && occ.get("symbol")->as_int() >= 0) {
            decl_sym = occ.get("symbol")->as_int();
            break;
        }
    }
    if (!decl_sym) return;
    if (include_decl && static_cast<std::size_t>(*decl_sym) < syms.size() &&
        syms[static_cast<std::size_t>(*decl_sym)].get("selectionRange")) {
        emit(inspect_uri, json_serialize(*syms[static_cast<std::size_t>(*decl_sym)].get("selectionRange")));
    }
    for (const auto& occ : occs) {
        if (!occ.get("symbol") || !occ.get("symbol")->is_int() || occ.get("symbol")->as_int() != *decl_sym)
            continue;
        const auto* rng = occ.get("range");
        if (!rng) continue;
        const std::string rs = json_serialize(*rng);
        if (!include_decl && parse_range_coords(rs) == decl_coords) continue;
        emit(inspect_uri, rs);
    }
}

void publish_diagnostics_for_uri(std::ostream& out, const std::string& target_uri,
                                 const std::vector<LspDiagnostic>& list) {
    std::ostringstream payload;
    payload << "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":"
            << salus::editor::json_quoted(target_uri) << ",\"diagnostics\":[";
    bool first = true;
    for (const auto& d : list) {
        if (!first) payload << ',';
        first = false;
        payload << "{\"range\":{\"start\":{\"line\":" << d.range.start_line
                << ",\"character\":" << d.range.start_char
                << "},\"end\":{\"line\":" << d.range.end_line
                << ",\"character\":" << d.range.end_char
                << "}},\"severity\":1,\"code\":" << salus::editor::json_quoted(d.code)
                << ",\"source\":\"Salus\",\"message\":" << salus::editor::json_quoted(d.message);
        if (!d.related.empty()) {
            payload << ",\"relatedInformation\":[";
            for (std::size_t i = 0; i < d.related.size(); ++i) {
                if (i) payload << ',';
                const auto& r = d.related[i];
                payload << "{\"location\":{\"uri\":" << salus::editor::json_quoted(r.uri)
                        << ",\"range\":{\"start\":{\"line\":" << r.range.start_line
                        << ",\"character\":" << r.range.start_char
                        << "},\"end\":{\"line\":" << r.range.end_line
                        << ",\"character\":" << r.range.end_char
                        << "}}},\"message\":" << salus::editor::json_quoted(r.message) << "}";
            }
            payload << ']';
        }
        payload << '}';
    }
    payload << "]}}";
    send_lsp_message(out, payload.str());
}

void republish_merged_diagnostics(std::ostream& out, LspSession& session, const std::string& target_uri) {
    std::vector<LspDiagnostic> merged;
    auto push_unique = [&](const LspDiagnostic& diag) {
        for (const auto& existing : merged) {
            if (existing.range == diag.range && existing.code == diag.code && existing.message == diag.message) {
                return;
            }
        }
        merged.push_back(diag);
    };
    for (const auto& [doc_uri, doc] : session.docs) {
        if (same_document_uri(doc_uri, target_uri)) {
            for (const auto& item : doc.own_diags) push_unique(item);
        }
    }
    for (const auto& [other_uri, other_doc] : session.docs) {
        if (same_document_uri(other_uri, target_uri)) continue;
        for (const auto& [f_uri, list] : other_doc.foreign_diags) {
            if (same_document_uri(f_uri, target_uri)) {
                for (const auto& item : list) push_unique(item);
            }
        }
    }
    publish_diagnostics_for_uri(out, target_uri, merged);
}

void publish_diagnostics(std::ostream& out, LspSession& session, const std::string& uri,
                         bool refresh_importers = true) {
    const auto doc_it = session.docs.find(uri);
    if (doc_it == session.docs.end()) return;
    LspSession::CachedDoc& doc = doc_it->second;
    const std::string& text = doc.text;

    if (!session.lint_enabled) {
        const auto old_foreign = std::move(doc.published_foreign_uris);
        doc.own_diags.clear();
        doc.foreign_diags.clear();
        doc.imported_uris.clear();
        doc.published_foreign_uris.clear();
        republish_merged_diagnostics(out, session, uri);
        for (const auto& old_uri : old_foreign) {
            republish_merged_diagnostics(out, session, old_uri);
        }
        return;
    }

    const auto root = module_root_for(session, uri, session.workspace_root);
    const std::string label = uri_to_path(uri) ? uri_to_path(uri)->string() : uri;
    const auto reader = make_doc_reader(session);

    std::vector<salus::Diagnostic> diags;
    std::vector<salus::modules::File> files{{label, text, {}}};
    try {
        salus::Program program = salus::parse_for_check(text, diags, session.lint_max_errors);
        if (diags.empty()) {
            try {
                salus::modules::link(program, root, files, reader);
            } catch (const salus::Diagnostic& d) {
                diags.push_back(d);
            }
            if (diags.empty()) {
                bool require_main = session.lint_require_main;
                if (require_main) {
                    if (const auto p = uri_to_path(uri)) {
                        if (const auto proj = resolve_project_for(session, *p)) {
                            if (!proj->entry_file_key.empty() && normalize_path_key(*p) != proj->entry_file_key) {
                                require_main = false;
                            }
                        }
                    }
                }
                salus::detail::collect_diagnostics(program, require_main, session.lint_max_errors, diags, false);
            }
            auto cached_prog = std::make_shared<salus::Program>(std::move(program));
            auto cached_an = std::make_shared<salus::detail::Analysis>();
            if (salus::detail::analyze_document(*cached_prog, *cached_an) || !cached_an->exprs.empty()) {
                doc.last_good_program = std::move(cached_prog);
                doc.last_good_analysis = std::move(cached_an);
            }
        }
    } catch (const salus::Diagnostic& d) {
        diags.push_back(d);
    } catch (...) {
        // Keep LSP resilient on unexpected internal errors.
    }

    std::set<std::string> next_imported;
    for (std::size_t i = 1; i < files.size(); ++i) {
        if (!files[i].path.empty()) {
            next_imported.insert(resolve_open_or_file_uri(session, std::filesystem::path(files[i].path)));
        }
    }
    doc.imported_uris = std::move(next_imported);

    const auto prog_for_imports = diags.empty() ? nullptr : get_parsed_program(session, uri, text);
    std::vector<LspDiagnostic> root_diags;
    std::map<std::string, std::vector<LspDiagnostic>> foreign_diags;
    for (const auto& d : diags) {
        if (d.pos.file == 0 || d.pos.file >= files.size()) {
            root_diags.push_back(LspDiagnostic{make_lsp_range(text, d.pos), d.code, d.message, {}});
            continue;
        }
        const auto& mod_file = files[d.pos.file];
        const std::string f_uri = mod_file.path.empty()
                                      ? uri
                                      : resolve_open_or_file_uri(session, std::filesystem::path(mod_file.path));
        if (same_document_uri(f_uri, uri)) {
            root_diags.push_back(LspDiagnostic{make_lsp_range(text, d.pos), d.code, d.message, {}});
        } else {
            const LspRange foreign_range = make_lsp_range(mod_file.text, d.pos);
            foreign_diags[f_uri].push_back(LspDiagnostic{foreign_range, d.code, d.message, {}});
            const LspRange summary_range = find_import_summary_range(text, prog_for_imports, root, mod_file.path);
            const std::string display_label = relative_display_path(root, session.workspace_root, mod_file.path);
            const std::string summary_msg = "Error in imported module " + display_label + ":" +
                                            std::to_string(d.pos.line) + ":" + std::to_string(d.pos.column) + ": " +
                                            d.message;
            root_diags.push_back(LspDiagnostic{summary_range,
                                               d.code,
                                               summary_msg,
                                               {LspRelatedInfo{f_uri, foreign_range, d.message}}});
        }
    }

    const auto old_foreign = std::move(doc.published_foreign_uris);
    doc.own_diags = std::move(root_diags);
    doc.foreign_diags = std::move(foreign_diags);

    republish_merged_diagnostics(out, session, uri);
    std::set<std::string> new_foreign;
    for (const auto& [f_uri, unused_list] : doc.foreign_diags) {
        (void)unused_list;
        new_foreign.insert(f_uri);
        republish_merged_diagnostics(out, session, f_uri);
    }
    for (const auto& old_uri : old_foreign) {
        if (!new_foreign.contains(old_uri)) {
            republish_merged_diagnostics(out, session, old_uri);
        }
    }
    doc.published_foreign_uris = std::move(new_foreign);

    if (refresh_importers) {
        std::vector<std::string> importers;
        for (auto& [other_uri, other_doc] : session.docs) {
            if (same_document_uri(other_uri, uri)) continue;
            bool matches = std::any_of(other_doc.imported_uris.begin(), other_doc.imported_uris.end(),
                                       [&](const std::string& iu) { return same_document_uri(iu, uri); });
            for (auto fit = other_doc.foreign_diags.begin(); fit != other_doc.foreign_diags.end();) {
                if (same_document_uri(fit->first, uri)) {
                    fit = other_doc.foreign_diags.erase(fit);
                    matches = true;
                } else {
                    ++fit;
                }
            }
            if (matches) importers.push_back(other_uri);
        }
        for (const auto& imp_uri : importers) {
            publish_diagnostics(out, session, imp_uri, false);
        }
    }
}

std::optional<std::string> resolve_inspected_external_definition(
    LspSession& session, const std::string& origin_uri, const Json& inspected,
    const Json& occ, bool& suppressed_stale) {
    const auto* def = occ.get("definition");
    const auto* sources = inspected.get("definitionSources");
    if (!def || !sources || !sources->is_object()) return std::nullopt;
    const auto* src_id = def->get("source");
    const auto* rng = def->get("range");
    if (!src_id || !src_id->is_int() || src_id->as_int() <= 0 || !rng || !rng->is_object()) {
        return std::nullopt;
    }
    const auto* src = sources->get(std::to_string(src_id->as_int()));
    if (!src || !src->is_object()) return std::nullopt;
    const std::string rel_path = src->get("path") ? src->get("path")->as_string() : "";
    const std::string expected_sha = src->get("sha256") ? src->get("sha256")->as_string() : "";
    if (rel_path.empty() || expected_sha.empty()) return std::nullopt;

    const auto root = module_root_for(session, origin_uri, session.workspace_root);
    if (!root) return std::nullopt;
    const std::filesystem::path target_path = (*root / std::filesystem::path(rel_path)).lexically_normal();
    const std::string target_key = normalize_path_key(target_path);

    for (const auto& [doc_uri, doc] : session.docs) {
        const auto dp = uri_to_path(doc_uri);
        if (!dp || normalize_path_key(*dp) != target_key) continue;
        const auto [has_bom, normalized] = normalize_for_source_digest(doc.text);
        if (salus::replay::source_digest(normalized) != expected_sha) {
            suppressed_stale = true;
            return std::nullopt;
        }
        return "{\"uri\":" + salus::editor::json_quoted(doc_uri) + ",\"range\":" +
               shift_range_json_for_bom(*rng, has_bom ? 1 : 0) + "}";
    }
    return "{\"uri\":" + salus::editor::json_quoted(path_to_uri(target_path, false)) +
           ",\"range\":" + json_serialize(*rng) + "}";
}

void apply_lsp_config(LspSession& session, const Json* cfg) {
    if (!cfg || !cfg->is_object()) return;
    if (const auto* cm = cfg->get("clientHandlesMissingModuleQuickFix"); cm && cm->is_bool()) {
        session.client_handles_missing_module_quick_fix = cm->as_bool(false);
    }
    if (const auto* lint = cfg->get("lint"); lint && lint->is_object()) {
        if (const auto* en = lint->get("enabled"); en && en->is_bool())
            session.lint_enabled = en->as_bool(true);
        if (const auto* rm = lint->get("requireMain"); rm && rm->is_bool())
            session.lint_require_main = rm->as_bool(false);
        if (const auto* me = lint->get("maxErrors"); me && me->is_int()) {
            const auto n = me->as_int(32);
            session.lint_max_errors = static_cast<std::size_t>(std::clamp<std::int64_t>(n, 1, 128));
        }
    }
    if (const auto* fmt = cfg->get("formatting"); fmt && fmt->is_object()) {
        bool insert_spaces = true;
        if (const auto* ins = fmt->get("insertSpaces"); ins && ins->is_bool())
            insert_spaces = ins->as_bool(true);
        if (!insert_spaces) {
            session.default_indent = "\t";
        } else if (const auto* ts = fmt->get("tabSize"); ts && ts->is_int()) {
            const auto width = ts->as_int(4);
            if (width >= 1 && width <= 16)
                session.default_indent.assign(static_cast<std::size_t>(width), ' ');
        }
    }
}

void refresh_all_open_diagnostics(std::ostream& out, LspSession& session) {
    std::vector<std::string> uris;
    uris.reserve(session.docs.size());
    for (const auto& [u, unused_doc] : session.docs) {
        (void)unused_doc;
        uris.push_back(u);
    }
    std::sort(uris.begin(), uris.end());
    for (const auto& u : uris) {
        publish_diagnostics(out, session, u, false);
    }
}

} // namespace salus::cli::lsp_detail

namespace salus::cli {
using namespace lsp_detail;

int run_lsp(std::istream& in, std::ostream& out) {
    LspSession session;
    bool shutdown_requested = false;

    while (const auto raw = read_lsp_message(in)) {
        const auto msg = JsonParser(*raw).parse();
        if (!msg || !msg->is_object()) continue;

        const Json* id = msg->get("id");
        const std::string method = msg->get("method") ? msg->get("method")->as_string() : "";
        const Json* params = msg->get("params");

        if (method == "initialize") {
            if (params) {
                if (params->get("rootUri") && params->get("rootUri")->is_string()) {
                    session.workspace_root = uri_to_path(params->get("rootUri")->as_string());
                } else if (params->get("rootPath") && params->get("rootPath")->is_string()) {
                    session.workspace_root = std::filesystem::path(params->get("rootPath")->as_string());
                }
                if (const auto* caps_obj = params->get("capabilities"); caps_obj && caps_obj->get("textDocument")) {
                    const auto* td_caps = caps_obj->get("textDocument");
                    if (const auto* ds = td_caps->get("documentSymbol");
                        ds && ds->get("hierarchicalDocumentSymbolSupport")) {
                        session.hierarchical_symbols = ds->get("hierarchicalDocumentSymbolSupport")->as_bool(false);
                    }
                }
                apply_lsp_config(session, params->get("initializationOptions"));
            }
            const std::string caps =
                "{\"capabilities\":{\"positionEncoding\":\"utf-16\",\"textDocumentSync\":2,"
                "\"hoverProvider\":true,\"definitionProvider\":true,\"referencesProvider\":true,"
                "\"renameProvider\":{\"prepareProvider\":true},\"codeActionProvider\":true,"
                "\"documentSymbolProvider\":true,\"workspaceSymbolProvider\":true,"
                "\"documentFormattingProvider\":true,\"inlayHintProvider\":true,"
                "\"semanticTokensProvider\":{\"legend\":{\"tokenTypes\":[\"function\",\"struct\",\"enum\","
                "\"enumMember\",\"property\",\"variable\",\"parameter\",\"type\",\"namespace\"],"
                "\"tokenModifiers\":[\"declaration\",\"readonly\",\"mutable\",\"phi\",\"unit\",\"unsafe\"]},"
                "\"full\":true},"
                "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
                "\"completionProvider\":{\"triggerCharacters\":[\".\",\":\",\"\\\"\"]}},"
                "\"serverInfo\":{\"name\":\"salus-lsp\",\"version\":\"" +
                std::string(salus::kSalusVersion) + "\"}}";
            if (id) send_response(out, *id, caps);
        } else if (method == "shutdown") {
            shutdown_requested = true;
            if (id) send_response(out, *id, "null");
        } else if (method == "exit") {
            return shutdown_requested ? 0 : 1;
        } else if (method == "textDocument/didOpen" && params) {
            if (const auto* td = params->get("textDocument")) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                const std::string text = td->get("text") ? td->get("text")->as_string() : "";
                if (!uri.empty()) {
                    auto& doc = session.docs[uri];
                    doc.text = text;
                    if (td->get("version") && td->get("version")->is_int()) {
                        doc.version = td->get("version")->as_int();
                        doc.has_version = true;
                    }
                    doc.rev = ++session.global_rev;
                    doc.cached_inspect_json.clear();
                    publish_diagnostics(out, session, uri);
                }
            }
        } else if (method == "textDocument/didChange" && params) {
            const auto* td = params->get("textDocument");
            const auto* changes = params->get("contentChanges");
            if (td && changes && changes->is_array() && !changes->as_array().empty()) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                if (!uri.empty()) {
                    auto& doc = session.docs[uri];
                    for (const auto& ch : changes->as_array()) {
                        apply_content_change(doc.text, ch);
                    }
                    if (td->get("version") && td->get("version")->is_int()) {
                        doc.version = td->get("version")->as_int();
                        doc.has_version = true;
                    }
                    doc.rev = ++session.global_rev;
                    doc.cached_inspect_json.clear();
                    publish_diagnostics(out, session, uri);
                }
            }
        } else if (method == "textDocument/didClose" && params) {
            if (const auto* td = params->get("textDocument")) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                std::set<std::string> foreign_to_clear;
                if (const auto dit = session.docs.find(uri); dit != session.docs.end()) {
                    foreign_to_clear = std::move(dit->second.published_foreign_uris);
                    session.docs.erase(dit);
                    ++session.global_rev;
                }
                if (!uri.empty()) {
                    republish_merged_diagnostics(out, session, uri);
                }
                for (const auto& f_uri : foreign_to_clear) {
                    republish_merged_diagnostics(out, session, f_uri);
                }
            }
        } else if (method == "textDocument/didSave" && params) {
            session.module_cache.clear();
            session.manifest_cache.clear();
            ++session.global_rev;
            refresh_all_open_diagnostics(out, session);
        } else if (method == "salus/configurationChanged") {
            apply_lsp_config(session, params);
            session.module_cache.clear();
            session.manifest_cache.clear();
            ++session.global_rev;
            refresh_all_open_diagnostics(out, session);
        } else if (method == "salus/lintDocument" && id) {
            std::string result = "null";
            if (params && params->get("uri")) {
                const std::string uri = params->get("uri")->as_string();
                if (session.docs.contains(uri)) {
                    publish_diagnostics(out, session, uri, false);
                    result = "true";
                }
            }
            send_response(out, *id, result);
        } else if (method == "salus/missingModule" && id) {
            std::string result = "null";
            if (params) {
                const std::string uri = params->get("uri") ? params->get("uri")->as_string() : "";
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const Json* ver = params->get("version");
                    const bool version_ok = !ver || !ver->is_int() || !it->second.has_version ||
                                            it->second.version == ver->as_int();
                    if (version_ok) {
                        const auto inspected =
                            JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                        if (inspected && inspected->get("missingModule") &&
                            !inspected->get("missingModule")->is_null()) {
                            result = json_serialize(*inspected->get("missingModule"));
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/documentSymbol" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    if (inspected && inspected->get("symbols")) {
                        if (session.hierarchical_symbols) {
                            result = build_hierarchical_symbols_json(inspected->get("symbols")->as_array());
                        } else {
                            result = json_serialize(*inspected->get("symbols"));
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if ((method == "textDocument/hover" || method == "textDocument/definition") && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                bool suppressed_stale_def = false;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& syms = inspected->get("symbols")->as_array();
                        for (const auto& occ : inspected->get("occurrences")->as_array()) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (method == "textDocument/hover") {
                                std::string detail;
                                if (occ.get("detail") && occ.get("detail")->is_string()) {
                                    detail = occ.get("detail")->as_string();
                                } else if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                    const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                    if (idx < syms.size() && syms[idx].get("detail"))
                                        detail = syms[idx].get("detail")->as_string();
                                }
                                if (!detail.empty()) {
                                    result = "{\"contents\":{\"kind\":\"markdown\",\"value\":" +
                                             salus::editor::json_quoted("```salus\n" + detail + "\n```") +
                                             "},\"range\":" + json_serialize(*rng) + "}";
                                    break;
                                }
                            } else {
                                if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                    const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                    if (idx < syms.size() && syms[idx].get("selectionRange")) {
                                        result = "{\"uri\":" + salus::editor::json_quoted(uri) +
                                                 ",\"range\":" + json_serialize(*syms[idx].get("selectionRange")) + "}";
                                        break;
                                    }
                                }
                                if (const auto ext = resolve_inspected_external_definition(
                                        session, uri, *inspected, occ, suppressed_stale_def)) {
                                    result = *ext;
                                    break;
                                }
                                if (suppressed_stale_def) break;
                            }
                        }
                    }
                    if (method == "textDocument/definition" && result == "null" && !suppressed_stale_def) {
                        if (const auto cross = resolve_cross_file_definition(session, uri, it->second.text, line, ch)) {
                            result = *cross;
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/completion" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_completions(session, uri, it->second.text, line, ch);
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/references" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                bool include_decl = true;
                if (const auto* ctx = params->get("context"); ctx && ctx->get("includeDeclaration")) {
                    const auto& flag = *ctx->get("includeDeclaration");
                    if (std::holds_alternative<bool>(flag.v)) include_decl = std::get<bool>(flag.v);
                }
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    std::vector<std::string> locs;
                    std::set<std::string> seen_locs;
                    std::unordered_map<std::string, std::string> canon_out_uri;
                    canon_out_uri.emplace(canonical_uri_key(uri), uri);
                    auto add_loc = [&](const std::string& loc_uri, const std::string& range_json) {
                        if (range_json.empty()) return;
                        const std::string ckey = canonical_uri_key(loc_uri);
                        const std::string& out_uri = canon_out_uri.emplace(ckey, loc_uri).first->second;
                        if (out_uri != loc_uri) {
                            const auto a = session.docs.find(out_uri);
                            const auto b = session.docs.find(loc_uri);
                            if (a != session.docs.end() && b != session.docs.end() &&
                                a->second.text != b->second.text)
                                return;
                        }
                        if (const auto coords = parse_range_coords(range_json)) {
                            const auto [sl, sc, el, ec] = *coords;
                            const std::string key = ckey + "|" + std::to_string(sl) + ":" +
                                                    std::to_string(sc) + "-" + std::to_string(el) + ":" +
                                                    std::to_string(ec);
                            if (seen_locs.insert(key).second) {
                                locs.push_back("{\"uri\":" + salus::editor::json_quoted(out_uri) +
                                               ",\"range\":" + make_range_json(sl, sc, el, ec) + "}");
                            }
                            return;
                        }
                        const std::string key = ckey + "|" + range_json;
                        if (seen_locs.insert(key).second) {
                            locs.push_back("{\"uri\":" + salus::editor::json_quoted(out_uri) +
                                           ",\"range\":" + range_json + "}");
                        }
                    };
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    std::optional<std::int64_t> target_sym;
                    bool is_top_level_decl = false;
                    std::int64_t xsym_line = line;
                    std::int64_t xsym_ch = ch;
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& occs = inspected->get("occurrences")->as_array();
                        const auto& syms = inspected->get("symbols")->as_array();
                        for (const auto& occ : occs) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (occ.get("symbol") && occ.get("symbol")->is_int() &&
                                occ.get("symbol")->as_int() >= 0) {
                                target_sym = occ.get("symbol")->as_int();
                                break;
                            }
                        }
                        if (target_sym && static_cast<std::size_t>(*target_sym) < syms.size()) {
                            const auto& sym = syms[static_cast<std::size_t>(*target_sym)];
                            const auto kind = sym.get("kind") && sym.get("kind")->is_int()
                                ? sym.get("kind")->as_int() : -1;
                            const bool has_parent = (sym.get("parent") != nullptr);
                            is_top_level_decl = !has_parent &&
                                (kind == 10 || kind == 12 || kind == 14 || kind == 23);
                            if (is_top_level_decl && sym.get("selectionRange") && sym.get("selectionRange")->get("start")) {
                                const auto* st = sym.get("selectionRange")->get("start");
                                xsym_line = st->get("line") ? st->get("line")->as_int(line) : line;
                                xsym_ch = st->get("character") ? st->get("character")->as_int(ch) : ch;
                            }
                            const std::string decl_range =
                                sym.get("selectionRange")
                                    ? json_serialize(*sym.get("selectionRange"))
                                    : std::string{};
                            const auto decl_coords = parse_range_coords(decl_range);
                            if (include_decl) add_loc(uri, decl_range);
                            for (const auto& occ : occs) {
                                if (!occ.get("symbol") || !occ.get("symbol")->is_int() ||
                                    occ.get("symbol")->as_int() != *target_sym)
                                    continue;
                                const auto* rng = occ.get("range");
                                if (!rng) continue;
                                const std::string rs = json_serialize(*rng);
                                if (!include_decl &&
                                    (decl_coords ? (parse_range_coords(rs) == decl_coords) : (rs == decl_range)))
                                    continue;
                                add_loc(uri, rs);
                            }
                        }
                    }
                    if (!target_sym || is_top_level_decl) {
                        auto xsym = resolve_cross_file_symbol(session, uri, it->second.text, xsym_line, xsym_ch);
                        if (target_sym && xsym &&
                            canonical_uri_key(xsym->decl_uri) != canonical_uri_key(uri))
                            xsym.reset();
                        if (xsym) {
                            if (include_decl) add_loc(xsym->decl_uri, xsym->decl_range);
                            const auto root = workspace_scan_root(session, uri);
                            const auto ws_files = collect_workspace_files(root, session.docs, &uri);
                            collect_decl_file_occurrences(session, *xsym, &ws_files, include_decl,
                                [&](const std::string& occ_uri, const std::string& r) { add_loc(occ_uri, r); },
                                &uri);
                            for (const auto& [f_uri, f_text] : ws_files) {
                                const auto imports = parse_import_info(session, f_uri, f_text, &uri);
                                for (const auto& r :
                                     find_imported_member_ranges(f_text, imports, *xsym, session, f_uri, &uri)) {
                                    add_loc(f_uri, r);
                                }
                            }
                        }
                    }
                    if (!locs.empty()) {
                        result = "[";
                        for (std::size_t i = 0; i < locs.size(); ++i) {
                            if (i) result.push_back(',');
                            result += locs[i];
                        }
                        result.push_back(']');
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/prepareRename" && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& syms = inspected->get("symbols")->as_array();
                        for (const auto& occ : inspected->get("occurrences")->as_array()) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (occ.get("symbol") && occ.get("symbol")->is_int() &&
                                occ.get("symbol")->as_int() >= 0) {
                                const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                if (idx < syms.size() && syms[idx].get("name")) {
                                    result = "{\"range\":" + json_serialize(*rng) +
                                             ",\"placeholder\":" + salus::editor::json_quoted(syms[idx].get("name")->as_string()) + "}";
                                }
                                break;
                            }
                        }
                    }
                    if (result == "null") {
                        if (const auto xsym = resolve_cross_file_symbol(session, uri, it->second.text, line, ch)) {
                            std::string matched_range;
                            const auto imports = parse_import_info(session, uri, it->second.text, &uri);
                            for (const auto& r : find_imported_member_ranges(it->second.text, imports, *xsym,
                                                                             session, uri, &uri)) {
                                if (const auto parsed_rng = JsonParser(r).parse();
                                    parsed_rng && pos_in_range(line, ch, *parsed_rng)) {
                                    matched_range = r;
                                    break;
                                }
                            }
                            if (matched_range.empty() &&
                                canonical_uri_key(uri) == canonical_uri_key(xsym->decl_uri)) {
                                if (const auto parsed_rng = JsonParser(xsym->decl_range).parse();
                                    parsed_rng && pos_in_range(line, ch, *parsed_rng)) {
                                    matched_range = xsym->decl_range;
                                }
                            }
                            if (!matched_range.empty()) {
                                result = "{\"range\":" + matched_range +
                                         ",\"placeholder\":" + salus::editor::json_quoted(xsym->member_name) + "}";
                            }
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/rename" && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position") && params->get("newName")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const std::string new_name = params->get("newName")->as_string();
                const bool valid_ident = !new_name.empty() &&
                                         (std::isalpha(static_cast<unsigned char>(new_name[0])) || new_name[0] == '_') &&
                                         std::all_of(new_name.begin(), new_name.end(), is_ident_char) &&
                                         !is_reserved_or_unsupported_ident(new_name);
                if (!valid_ident) {
                    send_error(out, *id, -32602, "invalid Salus identifier: " + new_name);
                    continue;
                }
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                        std::map<std::string, std::vector<std::string>> edits_by_uri;
                        std::set<std::string> seen;
                        std::unordered_map<std::string, std::string> canon_out_uri;
                        canon_out_uri.emplace(canonical_uri_key(uri), uri);
                        auto push_edit = [&](const std::string& edit_uri, const std::string& range_json) {
                            if (range_json.empty()) return;
                            const std::string ckey = canonical_uri_key(edit_uri);
                            const std::string& out_uri = canon_out_uri.emplace(ckey, edit_uri).first->second;
                            if (out_uri != edit_uri) {
                                const auto a = session.docs.find(out_uri);
                                const auto b = session.docs.find(edit_uri);
                                if (a != session.docs.end() && b != session.docs.end() &&
                                    a->second.text != b->second.text)
                                    return;
                            }
                            if (const auto coords = parse_range_coords(range_json)) {
                                const auto [sl, sc, el, ec] = *coords;
                                const std::string key = ckey + "|" + std::to_string(sl) + ":" +
                                                        std::to_string(sc) + "-" + std::to_string(el) + ":" +
                                                        std::to_string(ec);
                                if (seen.insert(key).second) {
                                    edits_by_uri[out_uri].push_back(
                                        "{\"range\":" + make_range_json(sl, sc, el, ec) + ",\"newText\":" +
                                        salus::editor::json_quoted(new_name) + "}");
                                }
                                return;
                            }
                            const std::string key = ckey + "|" + range_json;
                            if (seen.insert(key).second) {
                                edits_by_uri[out_uri].push_back(
                                    "{\"range\":" + range_json + ",\"newText\":" +
                                    salus::editor::json_quoted(new_name) + "}");
                            }
                        };
                        const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                        std::optional<std::int64_t> target_sym;
                        std::int64_t target_kind = -1;
                        bool is_top_level_decl = false;
                        bool target_generic_type = false;
                        std::int64_t xsym_line = line;
                        std::int64_t xsym_ch = ch;
                        if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                            const auto& occs = inspected->get("occurrences")->as_array();
                            const auto& syms = inspected->get("symbols")->as_array();
                            for (const auto& occ : occs) {
                                const auto* rng = occ.get("range");
                                if (!rng || !pos_in_range(line, ch, *rng)) continue;
                                if (occ.get("symbol") && occ.get("symbol")->is_int() &&
                                    occ.get("symbol")->as_int() >= 0) {
                                    target_sym = occ.get("symbol")->as_int();
                                    break;
                                }
                            }
                            if (target_sym && static_cast<std::size_t>(*target_sym) < syms.size()) {
                                const auto& sym = syms[static_cast<std::size_t>(*target_sym)];
                                const auto* kind_val = sym.get("kind");
                                if (kind_val && kind_val->is_int()) target_kind = kind_val->as_int();
                                const bool has_parent = (sym.get("parent") != nullptr);
                                is_top_level_decl = !has_parent &&
                                    (target_kind == 10 || target_kind == 12 || target_kind == 14 || target_kind == 23);
                                if (is_top_level_decl && sym.get("selectionRange") && sym.get("selectionRange")->get("start")) {
                                    const auto* st = sym.get("selectionRange")->get("start");
                                    xsym_line = st->get("line") ? st->get("line")->as_int(line) : line;
                                    xsym_ch = st->get("character") ? st->get("character")->as_int(ch) : ch;
                                }
                                if (sym.get("detail") && sym.get("detail")->is_string()) {
                                    const std::string& det = sym.get("detail")->as_string();
                                    if ((det.starts_with("struct ") || det.starts_with("enum ")) &&
                                        det.find('<') != std::string::npos) {
                                        target_generic_type = true;
                                    }
                                }
                            }
                        }
                        std::optional<CrossFileSymbol> xsym;
                        if (!target_sym || is_top_level_decl) {
                            xsym = resolve_cross_file_symbol(session, uri, it->second.text, xsym_line, xsym_ch);
                            if (target_sym && xsym &&
                                canonical_uri_key(xsym->decl_uri) != canonical_uri_key(uri))
                                xsym.reset();
                        }
                        if (target_sym && target_kind == 26) {
                            if (salus::is_reserved_type_parameter_name(new_name)) {
                                send_error(out, *id, -32602,
                                           "reserved built-in type name cannot be used for a type parameter: " +
                                               new_name);
                                continue;
                            }
                        } else if ((target_sym && (target_kind == 10 || target_kind == 23)) ||
                                   (xsym && xsym->is_type)) {
                            const bool is_generic = target_generic_type || (xsym && xsym->is_generic_type);
                            const bool bad_name = is_generic
                                ? salus::is_reserved_generic_struct_name(new_name)
                                : salus::is_reserved_builtin_type_name(new_name);
                            if (bad_name) {
                                send_error(out, *id, -32602,
                                           "reserved built-in type name cannot be used for a type declaration: " +
                                               new_name);
                                continue;
                            }
                        }
                        std::optional<std::map<std::string, std::string>> ws_files;
                        auto get_ws_files = [&]() -> const std::map<std::string, std::string>& {
                            if (!ws_files) {
                                const auto root = workspace_scan_root(session, uri);
                                ws_files = collect_workspace_files(root, session.docs, &uri);
                            }
                            return *ws_files;
                        };
                        if (xsym && salus::is_reserved_selection_name(new_name)) {
                            bool illegal_import = false;
                            for (const auto& [f_uri, f_text] : get_ws_files()) {
                                const auto imports = parse_import_info(session, f_uri, f_text, &uri);
                                for (const auto& sel : imports.selections) {
                                    if (import_resolves_to_symbol(session, f_uri, sel.module_name, sel.orig_name,
                                                                  *xsym, &uri) &&
                                        !sel.reexported &&
                                        !sel.has_alias) {
                                        illegal_import = true;
                                        break;
                                    }
                                }
                                if (illegal_import) break;
                                for (const auto& wmod : imports.wildcards) {
                                    if (import_resolves_to_symbol(
                                            session, f_uri, wmod, xsym->member_name, *xsym, &uri)) {
                                        illegal_import = true;
                                        break;
                                    }
                                }
                                if (illegal_import) break;
                            }
                            if (illegal_import) {
                                send_error(out, *id, -32602,
                                           "selected import `" + new_name + "` conflicts with a built-in name");
                                continue;
                            }
                        }
                        if (target_sym && inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                            const auto& occs = inspected->get("occurrences")->as_array();
                            const auto& syms = inspected->get("symbols")->as_array();
                            if (*target_sym >= 0 && static_cast<std::size_t>(*target_sym) < syms.size() &&
                                syms[static_cast<std::size_t>(*target_sym)].get("selectionRange")) {
                                push_edit(uri, json_serialize(*syms[static_cast<std::size_t>(*target_sym)].get("selectionRange")));
                            }
                            for (const auto& occ : occs) {
                                if (!occ.get("symbol") || !occ.get("symbol")->is_int() ||
                                    occ.get("symbol")->as_int() != *target_sym)
                                    continue;
                                if (const auto* rng = occ.get("range")) push_edit(uri, json_serialize(*rng));
                            }
                        }
                        if (xsym) {
                            push_edit(xsym->decl_uri, xsym->decl_range);
                            const auto& files = get_ws_files();
                            collect_decl_file_occurrences(session, *xsym, &files, true,
                                [&](const std::string& occ_uri, const std::string& r) { push_edit(occ_uri, r); },
                                &uri);
                            for (const auto& [f_uri, f_text] : files) {
                                const auto imports = parse_import_info(session, f_uri, f_text, &uri);
                                for (const auto& r :
                                     find_imported_member_ranges(f_text, imports, *xsym, session, f_uri, &uri)) {
                                    push_edit(f_uri, r);
                                }
                            }
                        }
                        if (!edits_by_uri.empty()) {
                            std::string changes = "{";
                            bool first_uri = true;
                            for (const auto& [e_uri, list] : edits_by_uri) {
                                if (!first_uri) changes.push_back(',');
                                first_uri = false;
                                changes += salus::editor::json_quoted(e_uri) + ":[";
                                for (std::size_t i = 0; i < list.size(); ++i) {
                                    if (i) changes.push_back(',');
                                    changes += list[i];
                                }
                                changes.push_back(']');
                            }
                            changes.push_back('}');
                            result = "{\"changes\":" + changes + "}";
                        }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/codeAction" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    std::vector<std::string> actions;
                    bool missing_module = false;
                    if (const auto* ctx = params->get("context"); ctx && ctx->get("diagnostics") && ctx->get("diagnostics")->is_array()) {
                        for (const auto& d : ctx->get("diagnostics")->as_array()) {
                            const std::string code = d.get("code") ? d.get("code")->as_string() : "";
                            const std::string dmsg = d.get("message") ? d.get("message")->as_string() : "";
                            if (code == "E_SYNTAX" && dmsg.find("module") != std::string::npos) {
                                missing_module = true;
                                break;
                            }
                        }
                    }
                    if (missing_module && !session.client_handles_missing_module_quick_fix) {
                        actions.push_back(
                            "{\"title\":\"Add module declaration\",\"kind\":\"quickfix\",\"isPreferred\":true,"
                            "\"edit\":{\"changes\":{" + salus::editor::json_quoted(uri) +
                            ":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":0}},"
                            "\"newText\":\"module app;\\n\"}]}}}");
                    }
                    try {
                        const std::string formatted =
                            salus::formatting::format(it->second.text, session.default_indent);
                        if (formatted != it->second.text) {
                            const std::size_t line_count =
                                static_cast<std::size_t>(std::count(it->second.text.begin(), it->second.text.end(), '\n')) + 1;
                            actions.push_back(
                                "{\"title\":\"Format Salus document\",\"kind\":\"source.formatDocument\","
                                "\"edit\":{\"changes\":{" + salus::editor::json_quoted(uri) +
                                ":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":" +
                                std::to_string(line_count) + ",\"character\":0}},\"newText\":" +
                                salus::editor::json_quoted(formatted) + "}]}}}");
                        }
                    } catch (...) {
                    }
                    result = "[";
                    for (std::size_t i = 0; i < actions.size(); ++i) {
                        if (i) result.push_back(',');
                        result += actions[i];
                    }
                    result.push_back(']');
                }
            }
            send_response(out, *id, result);
        } else if (method == "workspace/symbol" && id) {
            const std::string query = (params && params->get("query")) ? params->get("query")->as_string() : "";
            send_response(out, *id, build_workspace_symbols(session, query));
        } else if (method == "textDocument/signatureHelp" && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_signature_help(session, uri, it->second.text, line, ch);
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/inlayHint" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_inlay_hints(session, uri, it->second.text, params->get("range"));
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/semanticTokens/full" && id) {
            std::string result = "{\"data\":[]}";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_semantic_tokens(session, uri, it->second.text);
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/formatting" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    try {
                        std::string indent = session.default_indent;
                        if (const auto* opts = params->get("options"); opts && opts->is_object()) {
                            const auto* insert_spaces = opts->get("insertSpaces");
                            if (insert_spaces && insert_spaces->is_bool() && !insert_spaces->as_bool()) {
                                indent = "\t";
                            } else if (const auto* tab_size = opts->get("tabSize"); tab_size && tab_size->is_int()) {
                                const auto width = tab_size->as_int();
                                if (width >= 1 && width <= 16) {
                                    indent.assign(static_cast<std::size_t>(width), ' ');
                                }
                            }
                        }
                        const std::string formatted =
                            salus::formatting::format(it->second.text, indent);
                        if (formatted != it->second.text) {
                            const std::size_t line_count =
                                static_cast<std::size_t>(std::count(it->second.text.begin(), it->second.text.end(), '\n')) + 1;
                            result = "[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":" +
                                     std::to_string(line_count) + ",\"character\":0}},\"newText\":" +
                                     salus::editor::json_quoted(formatted) + "}]";
                        }
                    } catch (...) {
                        result = "[]";
                    }
                }
            }
            send_response(out, *id, result);
        } else if (id) {
            send_error(out, *id, -32601, "method not found");
        }
    }
    return shutdown_requested ? 0 : 0;
}

} // namespace salus::cli
