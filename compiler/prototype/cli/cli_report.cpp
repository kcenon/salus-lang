#include "cli_report.hpp"

#include "cli_file.hpp"
#include "editor_text.hpp"
#include "replay_fingerprint.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace salus::cli {
namespace {

using editor::json_quoted;

struct CompanionFile {
    std::string name;
    std::string content;
    std::string sha256;
    std::size_t bytes = 0;
};

struct AuditBreakdown {
    std::size_t plaintext_allow_count = 0;
    std::size_t project_plaintext_allow_count = 0;
    std::size_t stdlib_plaintext_allow_count = 0;
    std::size_t unsafe_block_count = 0;
    std::size_t project_unsafe_block_count = 0;
    std::size_t stdlib_unsafe_block_count = 0;
    std::size_t extern_function_count = 0;
    std::size_t project_extern_function_count = 0;
    std::size_t stdlib_extern_function_count = 0;
    std::size_t live_io_count = 0;
    std::size_t project_live_io_count = 0;
    std::size_t stdlib_live_io_count = 0;
    std::size_t live_io_blocking_count = 0;
};

std::filesystem::path weakly_canonical_path(const std::filesystem::path& p) {
    if (p.empty()) return {};
    std::error_code ec;
    auto res = std::filesystem::weakly_canonical(p, ec);
    if (ec || res.empty()) {
        const auto abs = std::filesystem::absolute(p, ec);
        res = (!ec && !abs.empty()) ? abs.lexically_normal() : p.lexically_normal();
    } else {
        res = res.lexically_normal();
    }
    const std::string g = res.generic_string();
    if (res != res.root_path() && g.size() > 1 && g.back() == '/') {
        return std::filesystem::path(g.substr(0, g.size() - 1));
    }
    return res;
}

bool is_within_canon(const std::filesystem::path& canon_c, const std::filesystem::path& canon_p) {
    if (canon_c.empty() || canon_p.empty()) return false;
    if (canon_c == canon_p) return true;
    const auto rel = canon_c.lexically_relative(canon_p);
    return !rel.empty() && rel != "." && *rel.begin() != ".." && !rel.is_absolute();
}

bool is_within_dir(const std::filesystem::path& child, const std::filesystem::path& parent) {
    return is_within_canon(weakly_canonical_path(child), weakly_canonical_path(parent));
}

std::filesystem::path trim_trailing_seps(const char* raw_cstr) {
    std::string raw = raw_cstr ? raw_cstr : "";
    while (raw.size() > 1 && (raw.back() == '/' || raw.back() == '\\')) raw.pop_back();
    return std::filesystem::path(raw).lexically_normal();
}

std::optional<std::uint64_t> parse_source_date_epoch() {
    const char* raw = std::getenv("SOURCE_DATE_EPOCH");
    if (!raw || !*raw) return std::nullopt;
    std::string_view sv(raw);
    std::uint64_t val = 0;
    const auto [end, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec != std::errc{} || end != sv.data() + sv.size()) return std::nullopt;
    return val;
}

std::string md_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '\r') continue;
        if (c == '\n') {
            out += ' ';
        } else if (c == '|') {
            out += "\\|";
        } else if (c == '`') {
            out += '\'';
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string html_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        const char c = static_cast<char>(ch);
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            case '\r': break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

unsigned percent_of(std::size_t part, std::size_t total) {
    if (total == 0) return 0u;
    const std::size_t pct = (part * 100u) / total;
    return pct > 100u ? 100u : static_cast<unsigned>(pct);
}

cli_sub::AuditReport normalize_audit_report(cli_sub::AuditReport audit, const ReportPathNormalizer& norm) {
    for (auto& a : audit.allows) a.file = norm.normalize(a.file);
    for (auto& u : audit.unsafes) u.file = norm.normalize(u.file);
    for (auto& ex : audit.externs) ex.file = norm.normalize(ex.file);
    for (auto& l : audit.live_ios) l.file = norm.normalize(l.file);
    return audit;
}

AuditBreakdown compute_audit_breakdown(const cli_sub::AuditReport& audit, const ReportPathNormalizer& norm) {
    AuditBreakdown out;
    out.plaintext_allow_count = audit.allows.size();
    for (const auto& a : audit.allows) {
        if (norm.is_stdlib(a.file)) ++out.stdlib_plaintext_allow_count;
        else ++out.project_plaintext_allow_count;
    }
    out.unsafe_block_count = audit.unsafes.size();
    for (const auto& u : audit.unsafes) {
        if (norm.is_stdlib(u.file)) ++out.stdlib_unsafe_block_count;
        else ++out.project_unsafe_block_count;
    }
    out.extern_function_count = audit.externs.size();
    for (const auto& ex : audit.externs) {
        if (norm.is_stdlib(ex.file)) ++out.stdlib_extern_function_count;
        else ++out.project_extern_function_count;
    }
    out.live_io_count = audit.live_ios.size();
    for (const auto& l : audit.live_ios) {
        if (l.may_block) ++out.live_io_blocking_count;
        if (norm.is_stdlib(l.file)) ++out.stdlib_live_io_count;
        else ++out.project_live_io_count;
    }
    return out;
}

bool check_no_output_collisions(const std::filesystem::path& out_dir,
                                 const std::vector<std::string>& filenames,
                                 const std::vector<std::string>& protected_inputs,
                                 std::string& error_out) {
    std::error_code ec;
    if (std::filesystem::exists(out_dir, ec) && !ec && !std::filesystem::is_directory(out_dir, ec)) {
        error_out = "report output path '" + out_dir.string() + "' is an existing non-directory file";
        return false;
    }
    for (const auto& name : filenames) {
        const std::filesystem::path cand = out_dir / name;
        for (const auto& in : protected_inputs) {
            if (in.empty()) continue;
            ec.clear();
            if (std::filesystem::exists(cand, ec) && !ec &&
                std::filesystem::exists(in, ec) && !ec &&
                std::filesystem::equivalent(cand, in, ec) && !ec) {
                error_out = "report output '" + cand.string() + "' would overwrite input/artifact '" + in + "'";
                return false;
            }
        }
    }
    return true;
}

bool write_report_bundle(const std::filesystem::path& out_dir,
                         const std::vector<CompanionFile>& companions,
                         const std::optional<std::pair<std::string, std::string>>& primary_json,
                         const std::optional<std::pair<std::string, std::string>>& primary_md,
                         const std::optional<std::pair<std::string, std::string>>& primary_html,
                         std::string& error_out) {
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        error_out = "cannot create report directory '" + out_dir.string() + "': " + ec.message();
        return false;
    }
    for (const auto& c : companions) {
        const std::filesystem::path dst = out_dir / c.name;
        if (!salus::cli::write_file_atomic(dst.string(), c.content, false)) {
            error_out = "cannot write companion report '" + dst.string() + "'";
            return false;
        }
    }
    if (primary_json) {
        const std::filesystem::path dst = out_dir / primary_json->first;
        if (!salus::cli::write_file_atomic(dst.string(), primary_json->second, false)) {
            error_out = "cannot write JSON report '" + dst.string() + "'";
            return false;
        }
    }
    if (primary_md) {
        const std::filesystem::path dst = out_dir / primary_md->first;
        if (!salus::cli::write_file_atomic(dst.string(), primary_md->second, false)) {
            error_out = "cannot write Markdown report '" + dst.string() + "'";
            return false;
        }
    }
    if (primary_html) {
        const std::filesystem::path dst = out_dir / primary_html->first;
        if (!salus::cli::write_file_atomic(dst.string(), primary_html->second, false)) {
            error_out = "cannot write HTML report '" + dst.string() + "'";
            return false;
        }
    }
    return true;
}

std::vector<salus::modules::File> collect_project_doc_files(const std::vector<salus::modules::File>& linked_files,
                                                            const ReportPathNormalizer& norm,
                                                            const std::optional<std::string>& checks_path) {
    std::vector<salus::modules::File> selected;
    std::set<std::filesystem::path> seen;
    for (std::size_t idx = 0; idx < linked_files.size(); ++idx) {
        const auto& f = linked_files[idx];
        const auto canon = weakly_canonical_path(f.path);
        if (idx == 0 || (is_within_dir(canon, norm.base_dir) && !norm.is_stdlib(canon.string()))) {
            if (seen.insert(canon).second) selected.push_back(f);
        }
    }
    if (checks_path && !checks_path->empty()) {
        std::error_code ec;
        if (std::filesystem::exists(*checks_path, ec) && !ec) {
            try {
                for (const auto& p : source_files(*checks_path)) {
                    const auto canon = weakly_canonical_path(p);
                    if (seen.contains(canon) || norm.is_stdlib(canon.string())) continue;
                    if (const auto bytes = read_file(p.string())) {
                        seen.insert(canon);
                        selected.push_back({p.string(), *bytes, {}});
                    }
                }
            } catch (const std::exception&) {
                // Checks path listing failed; keep already linked project files.
            }
        }
    }
    std::sort(selected.begin(), selected.end(), [&](const auto& a, const auto& b) {
        return norm.normalize(a.path) < norm.normalize(b.path);
    });
    return selected;
}

void append_companions_json(std::ostream& os, const std::vector<CompanionFile>& companions) {
    os << ",\"companions\":{";
    for (std::size_t i = 0; i < companions.size(); ++i) {
        if (i) os << ',';
        os << json_quoted(companions[i].name)
           << ":{\"sha256\":" << json_quoted(companions[i].sha256)
           << ",\"bytes\":" << companions[i].bytes << '}';
    }
    os << '}';
}

void append_regulatory_scope_json(std::ostream& os) {
    os << ",\"regulatory_scope\":{\"automated_technical_evidence_only\":true"
          ",\"independent_human_reviewers\":0"
          ",\"clinical_regulatory_ready\":false}";
}

void append_trace_summary_json(std::ostream& os, const TraceReport& trace, bool enabled,
                               const ReportPathNormalizer& norm) {
    std::size_t impl_count = 0;
    std::size_t ver_count = 0;
    for (const auto& row : trace.rows) {
        if (row.external || row.impl_count > 0) ++impl_count;
        if (row.test_count > 0 || row.has_passing_evidence) ++ver_count;
    }
    os << ",\"traceability\":{\"enabled\":" << (enabled ? "true" : "false")
       << ",\"status\":" << (enabled ? trace.status : 0)
       << ",\"all_inputs_checked\":" << (trace.all_inputs_checked ? "true" : "false")
       << ",\"total_ids\":" << (enabled ? trace.rows.size() : 0)
       << ",\"implemented_count\":" << (enabled ? impl_count : 0)
       << ",\"verified_count\":" << (enabled ? ver_count : 0)
       << ",\"issue_count\":" << (enabled ? trace.issues.size() : 0)
       << ",\"evidence_count\":" << (enabled ? trace.evidence_records_count : 0)
       << ",\"groups\":{";
    if (enabled) {
        bool first_g = true;
        for (const auto& [gname, gsum] : trace.groups) {
            if (!first_g) os << ',';
            first_g = false;
            os << json_quoted(gname)
               << ":{\"total\":" << gsum.total
               << ",\"implemented\":" << gsum.implemented
               << ",\"verified\":" << gsum.verified << '}';
        }
    }
    os << "},\"issues\":[";
    if (enabled) {
        for (std::size_t i = 0; i < trace.issues.size(); ++i) {
            if (i) os << ',';
            const auto& is = trace.issues[i];
            os << "{\"file\":" << json_quoted(norm.normalize(is.file))
               << ",\"line\":" << is.line
               << ",\"column\":" << is.column
               << ",\"code\":" << json_quoted(is.code)
               << ",\"message\":" << json_quoted(is.message);
            if (!is.id.empty()) os << ",\"id\":" << json_quoted(is.id);
            os << '}';
        }
    }
    os << "]}";
}

void append_audit_summary_json(std::ostream& os, const cli_sub::AuditReport& audit, const AuditBreakdown& bd) {
    os << ",\"audit\":{\"runtime_backend\":" << json_quoted(audit.runtime_backend)
       << ",\"plaintext_allow_count\":" << bd.plaintext_allow_count
       << ",\"project_plaintext_allow_count\":" << bd.project_plaintext_allow_count
       << ",\"stdlib_plaintext_allow_count\":" << bd.stdlib_plaintext_allow_count
       << ",\"unsafe_block_count\":" << bd.unsafe_block_count
       << ",\"project_unsafe_block_count\":" << bd.project_unsafe_block_count
       << ",\"stdlib_unsafe_block_count\":" << bd.stdlib_unsafe_block_count
       << ",\"extern_function_count\":" << bd.extern_function_count
       << ",\"project_extern_function_count\":" << bd.project_extern_function_count
       << ",\"stdlib_extern_function_count\":" << bd.stdlib_extern_function_count
       << ",\"live_io_count\":" << bd.live_io_count
       << ",\"project_live_io_count\":" << bd.project_live_io_count
       << ",\"stdlib_live_io_count\":" << bd.stdlib_live_io_count
       << ",\"live_io_blocking_count\":" << bd.live_io_blocking_count << '}';
}

void append_sbom_summary_json(std::ostream& os, const cli_sub::SbomReport& sbom) {
    os << ",\"sbom\":{\"format\":" << json_quoted(sbom.format)
       << ",\"spec_version\":\"1.5\""
       << ",\"serial_number\":" << json_quoted(sbom.serial_number)
       << ",\"component_count\":" << sbom.components.size() << '}';
}

void append_api_summary_json(std::ostream& os,
                             const std::vector<cli_sub::DocItemSummary>& items,
                             const ReportPathNormalizer& norm) {
    std::size_t documented = 0;
    for (const auto& it : items) {
        if (!it.doc.empty()) ++documented;
    }
    os << ",\"api\":{\"exported_items_count\":" << items.size()
       << ",\"documented_items_count\":" << documented
       << ",\"items\":[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) os << ',';
        const auto& it = items[i];
        os << "{\"module\":" << json_quoted(it.module_name)
           << ",\"file\":" << json_quoted(norm.normalize(it.file))
           << ",\"kind\":" << json_quoted(it.kind)
           << ",\"name\":" << json_quoted(it.name)
           << ",\"signature\":" << json_quoted(it.signature)
           << ",\"documented\":" << (it.doc.empty() ? "false" : "true")
           << ",\"line\":" << it.line << '}';
    }
    os << "]}";
}

void append_markdown_audit_section(std::ostream& md, const cli_sub::AuditReport& audit,
                                   const ReportPathNormalizer& norm, const AuditBreakdown& bd) {
    md << "## Static Safety Audit\n\n"
       << "| Metric | Total | Project | Stdlib |\n|---|---:|---:|---:|\n"
       << "| `#[allow(plaintext)]` | " << bd.plaintext_allow_count
       << " | " << bd.project_plaintext_allow_count
       << " | " << bd.stdlib_plaintext_allow_count << " |\n"
       << "| `unsafe` blocks | " << bd.unsafe_block_count
       << " | " << bd.project_unsafe_block_count
       << " | " << bd.stdlib_unsafe_block_count << " |\n"
       << "| `extern` functions | " << bd.extern_function_count
       << " | " << bd.project_extern_function_count
       << " | " << bd.stdlib_extern_function_count << " |\n"
       << "| Live I/O call sites | " << bd.live_io_count << " (" << bd.live_io_blocking_count << " blocking)"
       << " | " << bd.project_live_io_count
       << " | " << bd.stdlib_live_io_count << " |\n\n";

    if (!audit.allows.empty()) {
        md << "### Plaintext Allow Annotations\n\n"
           << "| Location | Function | Risk | PHI | Reason |\n|---|---|---|---|---|\n";
        for (const auto& a : audit.allows) {
            md << "| `" << norm.normalize(a.file) << ":" << a.line << ":" << a.column
               << "` | `" << md_escape(a.function) << "` | `" << md_escape(a.risk) << "` | `" << md_escape(a.phi)
               << "` | " << md_escape(a.reason) << " |\n";
        }
        md << '\n';
    }

    std::vector<const cli_sub::AuditUnsafeEntry*> project_unsafes;
    std::map<std::string, std::size_t> stdlib_unsafe_counts;
    for (const auto& u : audit.unsafes) {
        if (norm.is_stdlib(u.file)) {
            ++stdlib_unsafe_counts[norm.normalize(u.file)];
        } else {
            project_unsafes.push_back(&u);
        }
    }
    if (!project_unsafes.empty()) {
        md << "### Project Unsafe Blocks\n\n"
           << "| Location | Function | Rationale |\n|---|---|---|\n";
        for (const auto* u : project_unsafes) {
            md << "| `" << norm.normalize(u->file) << ":" << u->line << ":" << u->column
               << "` | `" << md_escape(u->function) << "` | " << md_escape(u->rationale) << " |\n";
        }
        md << '\n';
    }
    if (!stdlib_unsafe_counts.empty()) {
        md << "### Stdlib Unsafe Blocks Summary\n\n"
           << "Detailed line sites are recorded in companion [`audit.json`](audit.json).\n\n"
           << "| Stdlib File | Unsafe Blocks |\n|---|---:|\n";
        for (const auto& [file, count] : stdlib_unsafe_counts) {
            md << "| `" << md_escape(file) << "` | " << count << " |\n";
        }
        md << '\n';
    }
}

void append_markdown_trace_section(std::ostream& md, const TraceReport& trace, bool enabled,
                                   const ReportPathNormalizer& norm) {
    md << "## Traceability Matrix\n\n";
    if (!enabled) {
        md << "No `requirements`, `--evidence`, or source trace attributes configured.\n\n";
        return;
    }
    std::size_t impl_count = 0;
    std::size_t ver_count = 0;
    for (const auto& row : trace.rows) {
        if (row.external || row.impl_count > 0) ++impl_count;
        if (row.test_count > 0 || row.has_passing_evidence) ++ver_count;
    }
    md << "| Metric | Value |\n|---|---|\n"
       << "| Status | `" << (trace.status == 0 ? "passed" : "issues") << "` (exit " << trace.status << ") |\n"
       << "| Traced IDs | " << trace.rows.size() << " |\n"
       << "| Implemented / External | " << impl_count << " / " << trace.rows.size() << " |\n"
       << "| Verified (Test or Evidence) | " << ver_count << " / " << trace.rows.size() << " |\n"
       << "| External Evidence Records | " << trace.evidence_records_count << " |\n"
       << "| Issues | " << trace.issues.size() << " |\n\n";

    if (!trace.groups.empty()) {
        md << "### Coverage by Group\n\n"
           << "| Group | Total | Implemented | Verified |\n|---|---|---|---|\n";
        for (const auto& [gname, gsum] : trace.groups) {
            md << "| `" << md_escape(gname) << "` | " << gsum.total << " | " << gsum.implemented
               << " | " << gsum.verified << " |\n";
        }
        md << '\n';
    }
    if (!trace.issues.empty()) {
        md << "### Traceability Issues\n\n"
           << "| Location | Code | ID | Message |\n|---|---|---|---|\n";
        for (const auto& is : trace.issues) {
            md << "| `" << norm.normalize(is.file) << ":" << is.line << ":" << is.column
               << "` | `" << md_escape(is.code) << "` | `" << md_escape(is.id)
               << "` | " << md_escape(is.message) << " |\n";
        }
        md << '\n';
    }
}

void append_markdown_sbom_api_companions(std::ostream& md,
                                         const cli_sub::SbomReport& sbom,
                                         const std::vector<cli_sub::DocItemSummary>& api_items,
                                         const std::vector<CompanionFile>& companions,
                                         const std::string& bundle_digest,
                                         const ReportPathNormalizer& norm) {
    md << "## Supply Chain (SBOM)\n\n"
       << "- Format: `CycloneDX 1.5`\n"
       << "- Serial Number: `" << sbom.serial_number << "`\n"
       << "- Components: `" << sbom.components.size() << "`\n\n"
       << "| Component | Version | Type | Scope | Class | License |\n|---|---|---|---|---|---|\n";
    for (const auto& c : sbom.components) {
        md << "| `" << md_escape(c.name) << "` | `" << (c.version.empty() ? "-" : md_escape(c.version))
           << "` | `" << md_escape(c.type) << "` | `" << md_escape(c.scope)
           << "` | `" << (c.component_class.empty() ? "project" : md_escape(c.component_class))
           << "` | " << (c.license.empty() ? "-" : md_escape(c.license)) << " |\n";
    }
    md << '\n';

    std::size_t documented = 0;
    for (const auto& it : api_items) {
        if (!it.doc.empty()) ++documented;
    }
    md << "## Exported API Summary\n\n"
       << "- Exported declarations: `" << api_items.size() << "` (`" << documented << "` documented)\n\n";
    if (!api_items.empty()) {
        md << "| Module | File | Kind | Signature | Doc |\n|---|---|---|---|---|\n";
        for (const auto& it : api_items) {
            md << "| `" << (it.module_name.empty() ? "-" : md_escape(it.module_name)) << "` | `"
               << norm.normalize(it.file) << ":" << it.line << "` | `" << it.kind
               << "` | `" << md_escape(it.signature) << "` | " << (it.doc.empty() ? "-" : md_escape(it.doc)) << " |\n";
        }
        md << '\n';
    }

    md << "## Companion Artifacts & Bundle Integrity\n\n"
       << "- Bundle Digest (SHA-256): `" << bundle_digest << "`\n\n"
       << "| File | Bytes | SHA-256 |\n|---|---|---|\n";
    for (const auto& c : companions) {
        md << "| `" << c.name << "` | " << c.bytes << " | `" << c.sha256 << "` |\n";
    }
    md << "\n## Regulatory Scope\n\n"
       << "> **Notice:** This document contains automated technical build/verification evidence only "
          "(`automated_technical_evidence_only: true`, `independent_human_reviewers: 0`, "
          "`clinical_regulatory_ready: false`). Clinical validation, usability engineering, and independent "
          "human review remain required outside compiler automation.\n";
}

void append_html_head(std::ostream& html, std::string_view title) {
    html << "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
         << "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
         << "<title>" << html_escape(title) << "</title>\n<style>\n"
         << ":root{--bg:#f8fafc;--surface:#ffffff;--surface2:#f1f5f9;--border:#cbd5e1;"
         << "--text:#0f172a;--muted:#475569;--accent:#0369a1;"
         << "--pass-bg:#dcfce7;--pass-fg:#166534;--fail-bg:#fee2e2;--fail-fg:#991b1b;"
         << "--warn-bg:#fef3c7;--warn-fg:#92400e;--info-bg:#e0f2fe;--info-fg:#075985;}\n"
         << "@media(prefers-color-scheme:dark){:root{--bg:#0b1120;--surface:#111827;"
         << "--surface2:#1e293b;--border:#334155;--text:#f1f5f9;--muted:#94a3b8;--accent:#38bdf8;"
         << "--pass-bg:#14532d;--pass-fg:#bbf7d0;--fail-bg:#7f1d1d;--fail-fg:#fecaca;"
         << "--warn-bg:#78350f;--warn-fg:#fde68a;--info-bg:#0c4a6e;--info-fg:#bae6fd;}}\n"
         << "*{box-sizing:border-box;}\n"
         << "body{margin:0;background:var(--bg);color:var(--text);font-family:system-ui,-apple-system,"
         << "Segoe UI,Roboto,sans-serif;line-height:1.5;font-size:14px;}\n"
         << ".wrap{max-width:1160px;margin:0 auto;padding:24px 18px 48px;}\n"
         << ".header{background:var(--surface);border:1px solid var(--border);border-radius:10px;"
         << "padding:18px 20px;margin-bottom:16px;}\n"
         << ".title-row{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:12px;}\n"
         << "h1{margin:0;font-size:22px;letter-spacing:-0.01em;}\n"
         << "h2{margin:0 0 12px;font-size:16px;border-bottom:1px solid var(--border);padding-bottom:6px;}\n"
         << "h3{margin:16px 0 8px;font-size:14px;color:var(--muted);}\n"
         << ".badges{display:flex;flex-wrap:wrap;gap:6px;}\n"
         << ".badge{display:inline-block;padding:2px 9px;border-radius:999px;font-size:11px;font-weight:700;"
         << "text-transform:uppercase;letter-spacing:0.03em;}\n"
         << ".badge-pass{background:var(--pass-bg);color:var(--pass-fg);}\n"
         << ".badge-fail{background:var(--fail-bg);color:var(--fail-fg);}\n"
         << ".badge-warn{background:var(--warn-bg);color:var(--warn-fg);}\n"
         << ".badge-info{background:var(--info-bg);color:var(--info-fg);}\n"
         << ".meta-line{margin-top:8px;color:var(--muted);font-size:12px;word-break:break-all;}\n"
         << ".kpi-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:12px;margin-bottom:16px;}\n"
         << ".kpi-card{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:14px 16px;}\n"
         << ".kpi-label{font-size:11px;font-weight:700;text-transform:uppercase;color:var(--muted);}\n"
         << ".kpi-val{font-size:20px;font-weight:700;margin:4px 0 2px;}\n"
         << ".kpi-sub{font-size:12px;color:var(--muted);}\n"
         << "section{background:var(--surface);border:1px solid var(--border);border-radius:10px;"
         << "padding:16px 18px;margin-bottom:16px;}\n"
         << ".table-wrap{overflow-x:auto;}\n"
         << "table{width:100%;border-collapse:collapse;font-size:13px;}\n"
         << "th,td{text-align:left;padding:7px 9px;border-bottom:1px solid var(--border);vertical-align:top;}\n"
         << "th{background:var(--surface2);font-weight:600;color:var(--muted);font-size:12px;}\n"
         << "td.num,th.num{text-align:right;font-variant-numeric:tabular-nums;}\n"
         << "code,.mono{font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;font-size:12px;word-break:break-word;}\n"
         << ".bar-row{display:flex;align-items:center;gap:8px;min-width:120px;}\n"
         << ".bar-wrap{flex:1;height:7px;background:var(--surface2);border-radius:999px;overflow:hidden;border:1px solid var(--border);}\n"
         << ".bar-fill{height:100%;background:var(--accent);}\n"
         << "details{margin-top:10px;border:1px solid var(--border);border-radius:8px;padding:8px 12px;background:var(--surface2);}\n"
         << "details summary{cursor:pointer;font-weight:600;font-size:13px;}\n"
         << ".callout{border-left:4px solid var(--warn-fg);background:var(--warn-bg);color:var(--warn-fg);"
         << "padding:12px 16px;border-radius:8px;margin-top:16px;font-size:13px;}\n"
         << "a{color:var(--accent);text-decoration:none;}a:hover{text-decoration:underline;}\n"
         << "@media print{body{background:#fff;color:#000;}.header,.kpi-card,section{break-inside:avoid;}}\n"
         << "</style>\n</head>\n<body>\n<div class=\"wrap\">\n";
}

void append_html_kv_row(std::ostream& html, std::string_view key, std::string_view value, bool mono = false) {
    html << "<tr><th>" << html_escape(key) << "</th><td>";
    if (mono) html << "<code>" << html_escape(value) << "</code>";
    else html << html_escape(value);
    html << "</td></tr>\n";
}

void append_html_audit_section(std::ostream& html, const cli_sub::AuditReport& audit, const AuditBreakdown& bd) {
    html << "<section>\n<h2>Static Safety Audit</h2>\n<div class=\"table-wrap\">\n"
         << "<table><thead><tr><th>Metric</th><th class=\"num\">Total</th>"
         << "<th class=\"num\">Project</th><th class=\"num\">Stdlib</th></tr></thead><tbody>\n"
         << "<tr><td><code>#[allow(plaintext)]</code></td><td class=\"num\">" << bd.plaintext_allow_count
         << "</td><td class=\"num\">" << bd.project_plaintext_allow_count
         << "</td><td class=\"num\">" << bd.stdlib_plaintext_allow_count << "</td></tr>\n"
         << "<tr><td><code>unsafe</code> blocks</td><td class=\"num\">" << bd.unsafe_block_count
         << "</td><td class=\"num\">" << bd.project_unsafe_block_count
         << "</td><td class=\"num\">" << bd.stdlib_unsafe_block_count << "</td></tr>\n"
         << "<tr><td><code>extern</code> functions</td><td class=\"num\">" << bd.extern_function_count
         << "</td><td class=\"num\">" << bd.project_extern_function_count
         << "</td><td class=\"num\">" << bd.stdlib_extern_function_count << "</td></tr>\n"
         << "<tr><td>Live I/O call sites (" << bd.live_io_blocking_count << " blocking)</td><td class=\"num\">"
         << bd.live_io_count << "</td><td class=\"num\">" << bd.project_live_io_count
         << "</td><td class=\"num\">" << bd.stdlib_live_io_count << "</td></tr>\n"
         << "</tbody></table>\n</div>\n";

    if (!audit.allows.empty()) {
        html << "<h3>Plaintext Allow Annotations</h3>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Location</th><th>Function</th><th>Risk</th><th>PHI</th><th>Reason</th></tr></thead><tbody>\n";
        for (const auto& a : audit.allows) {
            html << "<tr><td><code>" << html_escape(a.file) << ':' << a.line << ':' << a.column
                 << "</code></td><td><code>" << html_escape(a.function) << "</code></td><td><code>"
                 << html_escape(a.risk) << "</code></td><td><code>" << html_escape(a.phi)
                 << "</code></td><td>" << html_escape(a.reason) << "</td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n";
    }

    std::vector<const cli_sub::AuditUnsafeEntry*> project_unsafes;
    std::vector<const cli_sub::AuditUnsafeEntry*> stdlib_unsafes;
    std::set<std::string> stdlib_unsafe_files;
    for (const auto& u : audit.unsafes) {
        if (u.file == "stdlib" || u.file.rfind("stdlib/", 0) == 0) {
            stdlib_unsafes.push_back(&u);
            stdlib_unsafe_files.insert(u.file);
        } else {
            project_unsafes.push_back(&u);
        }
    }
    if (!project_unsafes.empty()) {
        html << "<h3>Project Unsafe Blocks</h3>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Location</th><th>Function</th><th>Rationale</th></tr></thead><tbody>\n";
        for (const auto* u : project_unsafes) {
            html << "<tr><td><code>" << html_escape(u->file) << ':' << u->line << ':' << u->column
                 << "</code></td><td><code>" << html_escape(u->function) << "</code></td><td>"
                 << html_escape(u->rationale) << "</td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n";
    }
    if (!stdlib_unsafes.empty()) {
        html << "<details><summary>Stdlib Unsafe Blocks (" << stdlib_unsafes.size() << " across "
             << stdlib_unsafe_files.size() << (stdlib_unsafe_files.size() == 1 ? " file" : " files")
             << ")</summary>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Location</th><th>Function</th><th>Rationale</th></tr></thead><tbody>\n";
        for (const auto* u : stdlib_unsafes) {
            html << "<tr><td><code>" << html_escape(u->file) << ':' << u->line << ':' << u->column
                 << "</code></td><td><code>" << html_escape(u->function) << "</code></td><td>"
                 << html_escape(u->rationale) << "</td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n</details>\n";
    }

    std::vector<const cli_sub::AuditExternEntry*> project_externs;
    std::map<std::string, std::size_t> stdlib_extern_counts;
    for (const auto& ex : audit.externs) {
        if (ex.file == "stdlib" || ex.file.rfind("stdlib/", 0) == 0) {
            ++stdlib_extern_counts[ex.file];
        } else {
            project_externs.push_back(&ex);
        }
    }
    if (!project_externs.empty()) {
        html << "<h3>Project Extern Functions</h3>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Location</th><th>ABI</th><th>Name</th></tr></thead><tbody>\n";
        for (const auto* ex : project_externs) {
            html << "<tr><td><code>" << html_escape(ex->file) << ':' << ex->line << ':' << ex->column
                 << "</code></td><td><code>" << html_escape(ex->abi) << "</code></td><td><code>"
                 << html_escape(ex->name) << "</code></td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n";
    }
    if (!stdlib_extern_counts.empty()) {
        html << "<details><summary>Stdlib Extern Functions (" << bd.stdlib_extern_function_count << " across "
             << stdlib_extern_counts.size() << (stdlib_extern_counts.size() == 1 ? " file" : " files")
             << ")</summary>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Stdlib File</th><th class=\"num\">Extern Functions</th></tr></thead><tbody>\n";
        for (const auto& [file, cnt] : stdlib_extern_counts) {
            html << "<tr><td><code>" << html_escape(file) << "</code></td><td class=\"num\">" << cnt << "</td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n</details>\n";
    }
    html << "</section>\n";
}

void append_html_trace_section(std::ostream& html, const TraceReport& trace, bool enabled,
                               const ReportPathNormalizer& norm) {
    html << "<section>\n<h2>Traceability Matrix</h2>\n";
    if (!enabled) {
        html << "<p class=\"kpi-sub\">No <code>requirements</code>, <code>--evidence</code>, or source trace "
                "attributes configured.</p>\n</section>\n";
        return;
    }
    std::size_t impl_count = 0;
    std::size_t ver_count = 0;
    for (const auto& row : trace.rows) {
        if (row.external || row.impl_count > 0) ++impl_count;
        if (row.test_count > 0 || row.has_passing_evidence) ++ver_count;
    }
    html << "<div class=\"table-wrap\">\n<table><tbody>\n"
         << "<tr><th>Status</th><td><span class=\"badge "
         << (trace.status == 0 ? "badge-pass" : "badge-fail") << "\">"
         << (trace.status == 0 ? "passed" : "issues") << "</span> (exit " << trace.status << ")</td></tr>\n"
         << "<tr><th>Traced IDs</th><td>" << trace.rows.size() << "</td></tr>\n"
         << "<tr><th>Implemented / External</th><td>" << impl_count << " / " << trace.rows.size() << "</td></tr>\n"
         << "<tr><th>Verified (Test or Evidence)</th><td>" << ver_count << " / " << trace.rows.size() << "</td></tr>\n"
         << "<tr><th>External Evidence Records</th><td>" << trace.evidence_records_count << "</td></tr>\n"
         << "<tr><th>Issues</th><td>" << trace.issues.size() << "</td></tr>\n"
         << "</tbody></table>\n</div>\n";

    if (!trace.groups.empty()) {
        html << "<h3>Coverage by Group</h3>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Group</th><th class=\"num\">Total</th><th class=\"num\">Implemented</th>"
             << "<th class=\"num\">Verified</th><th>Verified Coverage</th></tr></thead><tbody>\n";
        for (const auto& [gname, gsum] : trace.groups) {
            const unsigned pct = percent_of(gsum.verified, gsum.total);
            html << "<tr><td><code>" << html_escape(gname) << "</code></td>"
                 << "<td class=\"num\">" << gsum.total << "</td>"
                 << "<td class=\"num\">" << gsum.implemented << "</td>"
                 << "<td class=\"num\">" << gsum.verified << "</td>"
                 << "<td><div class=\"bar-row\"><div class=\"bar-wrap\"><div class=\"bar-fill\" style=\"width:"
                 << pct << "%\"></div></div><span class=\"mono\">" << pct << "%</span></div></td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n";
    }
    if (!trace.issues.empty()) {
        html << "<h3>Traceability Issues</h3>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Location</th><th>Code</th><th>ID</th><th>Message</th></tr></thead><tbody>\n";
        for (const auto& is : trace.issues) {
            html << "<tr><td><code>" << html_escape(norm.normalize(is.file)) << ':' << is.line << ':' << is.column
                 << "</code></td><td><code>" << html_escape(is.code) << "</code></td><td><code>"
                 << html_escape(is.id) << "</code></td><td>" << html_escape(is.message) << "</td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n";
    }
    html << "</section>\n";
}

void append_html_sbom_api_companions(std::ostream& html,
                                     const cli_sub::SbomReport& sbom,
                                     const std::vector<cli_sub::DocItemSummary>& api_items,
                                     const std::vector<CompanionFile>& companions,
                                     const std::string& bundle_digest,
                                     const ReportPathNormalizer& norm) {
    html << "<section>\n<h2>Supply Chain (SBOM)</h2>\n"
         << "<p class=\"kpi-sub\">Format: <code>CycloneDX 1.5</code> &middot; Serial: <code>"
         << html_escape(sbom.serial_number) << "</code> &middot; Components: <strong>"
         << sbom.components.size() << "</strong></p>\n<div class=\"table-wrap\">\n"
         << "<table><thead><tr><th>Component</th><th>Version</th><th>Type</th><th>Scope</th>"
         << "<th>Class</th><th>License</th></tr></thead><tbody>\n";
    for (const auto& c : sbom.components) {
        html << "<tr><td><code>" << html_escape(c.name) << "</code></td><td><code>"
             << (c.version.empty() ? "-" : html_escape(c.version)) << "</code></td><td><code>"
             << html_escape(c.type) << "</code></td><td><code>" << html_escape(c.scope)
             << "</code></td><td><code>" << (c.component_class.empty() ? "project" : html_escape(c.component_class))
             << "</code></td><td>" << (c.license.empty() ? "-" : html_escape(c.license)) << "</td></tr>\n";
    }
    html << "</tbody></table>\n</div>\n</section>\n";

    std::size_t documented = 0;
    for (const auto& it : api_items) {
        if (!it.doc.empty()) ++documented;
    }
    html << "<section>\n<h2>Exported API Summary</h2>\n"
         << "<p class=\"kpi-sub\">Exported declarations: <strong>" << api_items.size()
         << "</strong> (<strong>" << documented << "</strong> documented)</p>\n";
    if (!api_items.empty()) {
        html << "<details" << (api_items.size() <= 20 ? " open" : "") << "><summary>Exported Declarations ("
             << api_items.size() << " items)</summary>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>Module</th><th>File</th><th>Kind</th><th>Signature</th><th>Doc</th></tr></thead><tbody>\n";
        for (const auto& it : api_items) {
            html << "<tr><td><code>" << (it.module_name.empty() ? "-" : html_escape(it.module_name))
                 << "</code></td><td><code>" << html_escape(norm.normalize(it.file)) << ':' << it.line
                 << "</code></td><td><code>" << html_escape(it.kind) << "</code></td><td><code>"
                 << html_escape(it.signature) << "</code></td><td>"
                 << (it.doc.empty() ? "-" : html_escape(it.doc)) << "</td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n</details>\n";
    }
    html << "</section>\n";

    html << "<section>\n<h2>Companion Artifacts &amp; Bundle Integrity</h2>\n"
         << "<p class=\"kpi-sub\">Bundle Digest (SHA-256): <code>" << html_escape(bundle_digest)
         << "</code></p>\n<div class=\"table-wrap\">\n"
         << "<table><thead><tr><th>File</th><th class=\"num\">Bytes</th><th>SHA-256</th></tr></thead><tbody>\n";
    for (const auto& c : companions) {
        const std::string esc_name = html_escape(c.name);
        html << "<tr><td><a class=\"mono\" href=\"" << esc_name << "\">" << esc_name
             << "</a></td><td class=\"num\">" << c.bytes << "</td><td><code>"
             << html_escape(c.sha256) << "</code></td></tr>\n";
    }
    html << "</tbody></table>\n</div>\n"
         << "<div class=\"callout\"><strong>Regulatory Scope:</strong> This document contains automated technical "
            "build/verification evidence only (<code>automated_technical_evidence_only: true</code>, "
            "<code>independent_human_reviewers: 0</code>, <code>clinical_regulatory_ready: false</code>). "
            "Clinical validation, usability engineering, and independent human review remain required outside "
            "compiler automation.</div>\n</section>\n</div>\n</body>\n</html>\n";
}

} // namespace

ReportPathNormalizer::ReportPathNormalizer(const std::filesystem::path& base, const char* driver)
    : base_dir(weakly_canonical_path(base)) {
    std::error_code ec;
    auto add_stdlib_dir = [&](const std::filesystem::path& cand) {
        if (cand.empty()) return;
        std::error_code dec;
        if (!std::filesystem::is_directory(cand / "salus", dec) || dec) return;
        const auto canon = weakly_canonical_path(cand);
        if (canon.empty()) return;
        if (std::find(stdlib_dirs.begin(), stdlib_dirs.end(), canon) == stdlib_dirs.end()) {
            stdlib_dirs.push_back(canon);
        }
    };

    if (const char* env_dir = std::getenv("SALUS_STDLIB_DIR"); env_dir && *env_dir) {
        const auto p = trim_trailing_seps(env_dir);
        add_stdlib_dir(p);
        add_stdlib_dir(p / "stdlib");
        add_stdlib_dir(p / "share" / "salus" / "stdlib");
        if (p.filename() == "salus" && p.has_parent_path()) add_stdlib_dir(p.parent_path());
    }
    if (const char* home_dir = std::getenv("SALUS_HOME"); home_dir && *home_dir) {
        const auto p = trim_trailing_seps(home_dir);
        add_stdlib_dir(p / "share" / "salus" / "stdlib");
        add_stdlib_dir(p / "stdlib");
        add_stdlib_dir(p);
    }

    std::vector<std::filesystem::path> starts;
    auto add_start = [&](const std::filesystem::path& dir) {
        if (dir.empty()) return;
        if (std::find(starts.begin(), starts.end(), dir) == starts.end()) starts.push_back(dir);
    };
    const std::filesystem::path driver_path = (driver && *driver) ? std::filesystem::path(driver) : std::filesystem::path{};
    if (const auto self_bin = salus::modules::resolve_self_executable(driver_path); !self_bin.empty() && self_bin.has_parent_path()) {
        add_start(self_bin.parent_path());
    }
    if (!driver_path.empty()) {
        if (const auto inv_bin = salus::modules::resolve_invoked_executable(driver_path); !inv_bin.empty() && inv_bin.has_parent_path()) {
            add_start(inv_bin.parent_path());
        }
    }
    add_start(base_dir);
    if (const auto cwd = std::filesystem::current_path(ec); !ec && !cwd.empty()) {
        add_start(cwd);
    }
    for (const auto& start : starts) {
        std::filesystem::path cur = start;
        for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
            add_stdlib_dir(cur / "stdlib");
            add_stdlib_dir(cur / "share" / "salus" / "stdlib");
            if (!cur.has_parent_path() || cur.parent_path() == cur) break;
            cur = cur.parent_path();
        }
    }

    if (const char* xdg_data = std::getenv("XDG_DATA_HOME"); xdg_data && *xdg_data) {
        add_stdlib_dir(trim_trailing_seps(xdg_data) / "salus" / "stdlib");
    }
    if (const char* user_home = std::getenv("HOME"); user_home && *user_home) {
        add_stdlib_dir(trim_trailing_seps(user_home) / ".local" / "share" / "salus" / "stdlib");
    }
    for (const char* sys_dir : {"/usr/local/share/salus/stdlib",
                                "/usr/local/lib/salus/share/salus/stdlib",
                                "/opt/homebrew/share/salus/stdlib",
                                "/usr/share/salus/stdlib"}) {
        add_stdlib_dir(sys_dir);
    }
}

std::string ReportPathNormalizer::normalize(const std::string& raw) const {
    if (raw.empty()) return {};
    std::string slash = raw;
    std::replace(slash.begin(), slash.end(), '\\', '/');
    if (slash.rfind("stdlib/salus/", 0) == 0 || slash == "stdlib/salus") return slash;

    const std::filesystem::path p(raw);
    const auto canon_p = weakly_canonical_path(p);
    for (const auto& sdir : stdlib_dirs) {
        if (canon_p == sdir) return "stdlib";
        if (is_within_canon(canon_p, sdir)) {
            const auto rel = canon_p.lexically_relative(sdir);
            if (!rel.empty() && *rel.begin() != "..") {
                return "stdlib/" + rel.generic_string();
            }
        }
    }
    if (!base_dir.empty()) {
        if (canon_p == base_dir) return ".";
        if (is_within_canon(canon_p, base_dir)) {
            const auto rel = canon_p.lexically_relative(base_dir);
            if (!rel.empty() && *rel.begin() != "..") {
                return rel.generic_string();
            }
        }
    }
    const std::string canon_g = canon_p.generic_string();
    if (const auto pos = canon_g.rfind("/stdlib/salus/"); pos != std::string::npos) {
        return canon_g.substr(pos + 1);
    }
    if (p.is_relative()) return p.lexically_normal().generic_string();
    return canon_g;
}

bool ReportPathNormalizer::is_stdlib(const std::string& path_or_normalized) const {
    if (path_or_normalized == "stdlib" || path_or_normalized.rfind("stdlib/", 0) == 0) return true;
    const std::string norm = normalize(path_or_normalized);
    return norm == "stdlib" || norm.rfind("stdlib/", 0) == 0;
}

bool emit_build_report(const BuildReportRequest& req, BuildReportOutcome& out, std::string& error_out) {
    const auto bin_bytes = read_file(req.output_binary);
    if (!bin_bytes) {
        error_out = "cannot read built binary '" + req.output_binary + "' for report generation";
        return false;
    }

    const std::filesystem::path base_dir = req.manifest_path
        ? weakly_canonical_path(*req.manifest_path).parent_path()
        : weakly_canonical_path(req.entry_path).parent_path();
    const ReportPathNormalizer norm(base_dir, req.driver);
    const std::string entry_display = norm.normalize(req.entry_path);

    const std::string resolved_backend = req.backend.backend.empty() ? "standalone" : req.backend.backend;
    const std::vector<std::string> resolved_adapters =
        (resolved_backend == "kcenon") ? salus::mir::resolve_native_kcenon_adapters(req.mir_module, req.backend)
                                       : std::vector<std::string>{};
    const cli_sub::AuditReport audit = normalize_audit_report(
        cli_sub::collect_audit(req.program, req.analysis, req.files, req.entry_path, resolved_backend), norm);
    const AuditBreakdown audit_bd = compute_audit_breakdown(audit, norm);

    cli_sub::SbomReport sbom;
    try {
        sbom = cli_sub::collect_sbom_report(
            req.raw_arg, req.entry_path, req.program, req.files, resolved_backend, "", req.driver, "cyclonedx", false,
            resolved_adapters);
    } catch (const std::exception& e) {
        error_out = std::string("failed to collect SBOM for build report: ") + e.what();
        return false;
    }
    cli_sub::ProvenanceReport prov;
    try {
        prov = cli_sub::collect_provenance_report(
            req.raw_arg, req.entry_path, req.files, req.mir_module, *bin_bytes, req.backend, "", req.driver,
            req.verify_reproducible, req.release_build, false, entry_display);
    } catch (const std::exception& e) {
        error_out = std::string("failed to collect provenance for build report: ") + e.what();
        return false;
    }

    const bool explicit_trace_cfg =
        (req.manifest && req.manifest->requirements.has_value()) || !req.evidence_files.empty();
    const std::string trace_target = req.manifest ? req.manifest->checks : req.entry_path;
    const std::optional<std::string> trace_inv = req.manifest ? req.manifest->requirements : std::nullopt;
    const std::optional<std::string> trace_root =
        req.manifest ? std::optional<std::string>(salus::project::module_root(*req.manifest)) : std::nullopt;
    const auto format_path = [&](const std::string& p) { return norm.normalize(p); };
    const TraceReport trace = collect_trace_report(
        trace_target, trace_inv, trace_root, req.evidence_files, false, explicit_trace_cfg, format_path);
    const bool write_trace =
        explicit_trace_cfg || !trace.rows.empty() || !trace.issues.empty();

    out.trace_enabled = write_trace;
    out.trace_status = write_trace ? trace.status : 0;
    out.reproducible = prov.reproducible;

    std::vector<CompanionFile> companions;
    auto push_companion = [&](std::string name, std::string content) {
        const std::string sha = salus::replay::source_digest(content);
        const std::size_t sz = content.size();
        companions.push_back({std::move(name), std::move(content), sha, sz});
    };
    push_companion("audit.json", cli_sub::format_audit_json(audit));
    push_companion("provenance.json", prov.json);
    push_companion("sbom.cdx.json", sbom.json);
    if (write_trace) push_companion("trace.json", trace.json);
    std::sort(companions.begin(), companions.end(), [](const CompanionFile& a, const CompanionFile& b) {
        return a.name < b.name;
    });

    const bool emit_json = (req.report_format == "json" || req.report_format == "both" || req.report_format == "all");
    const bool emit_md = (req.report_format == "markdown" || req.report_format == "both" || req.report_format == "all");
    const bool emit_html = (req.report_format == "html" || req.report_format == "all");
    std::vector<std::string> all_outputs;
    for (const auto& c : companions) all_outputs.push_back(c.name);
    if (emit_json) all_outputs.emplace_back("build-report.json");
    if (emit_md) all_outputs.emplace_back("build-report.md");
    if (emit_html) all_outputs.emplace_back("build-report.html");

    std::vector<std::string> protected_inputs = {req.raw_arg, req.entry_path, req.output_binary};
    if (req.manifest_path) protected_inputs.push_back(*req.manifest_path);
    if (req.manifest) {
        if (req.manifest->requirements) protected_inputs.push_back(*req.manifest->requirements);
        protected_inputs.push_back(req.manifest->checks);
    }
    for (const auto& f : req.files) protected_inputs.push_back(f.path);
    for (const auto& ev : req.evidence_files) protected_inputs.push_back(ev);

    const std::filesystem::path out_dir(req.report_dir);
    if (!check_no_output_collisions(out_dir, all_outputs, protected_inputs, error_out)) {
        return false;
    }

    const auto doc_files = collect_project_doc_files(
        req.files, norm, req.manifest ? std::optional<std::string>(req.manifest->checks) : std::nullopt);
    auto api_items = cli_sub::collect_doc_summary(doc_files);
    std::sort(api_items.begin(), api_items.end(), [&](const auto& a, const auto& b) {
        const auto pa = norm.normalize(a.file);
        const auto pb = norm.normalize(b.file);
        if (pa != pb) return pa < pb;
        return a.line < b.line;
    });

    std::vector<std::string> linked_paths;
    linked_paths.reserve(doc_files.size());
    for (const auto& f : doc_files) linked_paths.push_back(norm.normalize(f.path));
    std::sort(linked_paths.begin(), linked_paths.end());
    linked_paths.erase(std::unique(linked_paths.begin(), linked_paths.end()), linked_paths.end());

    std::size_t mir_decision_points = 0;
    for (const auto& mfn : req.mir_module.functions) {
        for (const auto& ins : mfn.code) {
            if (ins.op == salus::mir::Op::Branch) ++mir_decision_points;
        }
    }

    const auto sde = parse_source_date_epoch();
    const std::string safety_str = req.safety_class ? std::string(1, *req.safety_class) : "";
    const bool recording_stripped = req.release_build;
    const std::string manifest_display = req.manifest_path ? norm.normalize(*req.manifest_path) : "";
    const std::string checks_display = req.manifest ? norm.normalize(req.manifest->checks) : "";
    const std::string reqs_display = (req.manifest && req.manifest->requirements)
        ? norm.normalize(*req.manifest->requirements) : "";
    const std::string binary_display = norm.normalize(req.output_binary);
    const std::string target_display = req.target_triple.empty() ? "host" : req.target_triple;

    std::ostringstream core;
    core << "\"schema\":\"salus.build_report.v1\"";
    if (sde) core << ",\"source_date_epoch\":" << *sde;
    core << ",\"project\":{\"manifest\":" << (req.manifest_path ? json_quoted(manifest_display) : "null")
         << ",\"entry\":" << json_quoted(entry_display)
         << ",\"checks\":" << (req.manifest ? json_quoted(checks_display) : "null")
         << ",\"requirements\":" << ((req.manifest && req.manifest->requirements) ? json_quoted(reqs_display) : "null")
         << ",\"runtime_backend\":" << json_quoted(req.backend.backend)
         << ",\"report_format\":" << json_quoted(req.report_format) << '}';
    core << ",\"artifact\":{\"path\":" << json_quoted(binary_display)
         << ",\"profile\":" << json_quoted(req.release_build ? "release" : "debug")
         << ",\"target\":" << json_quoted(target_display)
         << ",\"safety_class\":" << (safety_str.empty() ? "null" : json_quoted(safety_str))
         << ",\"recording_stripped\":" << (recording_stripped ? "true" : "false")
         << ",\"binary_size\":" << prov.binary_size
         << ",\"source_digest\":" << json_quoted(prov.source_digest)
         << ",\"mir_digest\":" << json_quoted(prov.mir_digest)
         << ",\"binary_digest\":" << json_quoted(prov.binary_digest)
         << ",\"lockfile_digest\":" << (prov.lockfile_digest ? json_quoted(*prov.lockfile_digest) : "null")
         << ",\"kcenon_lock_digest\":" << (prov.kcenon_lock_digest ? json_quoted(*prov.kcenon_lock_digest) : "null")
         << ",\"reproducible_check\":" << json_quoted(prov.host_release_comparison)
         << ",\"reproducible\":" << (prov.reproducible ? "true" : "false") << '}';
    core << ",\"complexity\":{\"linked_files\":[";
    for (std::size_t i = 0; i < linked_paths.size(); ++i) {
        if (i) core << ',';
        core << json_quoted(linked_paths[i]);
    }
    core << "],\"functions\":" << req.program.functions.size()
         << ",\"extern_functions\":" << req.program.extern_functions.size()
         << ",\"mir_decision_points\":" << mir_decision_points << '}';
    append_audit_summary_json(core, audit, audit_bd);
    append_trace_summary_json(core, trace, write_trace, norm);
    append_sbom_summary_json(core, sbom);
    append_api_summary_json(core, api_items, norm);
    append_companions_json(core, companions);
    append_regulatory_scope_json(core);

    const std::string core_str = core.str();
    const std::string bundle_digest = salus::replay::source_digest(core_str);
    const std::string json_text = "{" + core_str + ",\"bundle_digest\":" + json_quoted(bundle_digest) + "}\n";

    std::string md_text;
    if (emit_md) {
        std::ostringstream md;
        md << "# Salus Build Report\n\n"
           << "## Build & Artifact Summary\n\n"
           << "| Field | Value |\n|---|---|\n"
           << "| Schema | `salus.build_report.v1` |\n";
        if (sde) md << "| Source Date Epoch | `" << *sde << "` |\n";
        if (req.manifest_path) md << "| Manifest | `" << manifest_display << "` |\n";
        md << "| Entry | `" << entry_display << "` |\n"
           << "| Binary Artifact | `" << binary_display << "` (" << prov.binary_size << " bytes) |\n"
           << "| Profile | `" << (req.release_build ? "release" : "debug") << "` |\n"
           << "| Target | `" << target_display << "` |\n"
           << "| Runtime Backend | `" << req.backend.backend << "` |\n"
           << "| Safety Class | `" << (safety_str.empty() ? "unspecified" : safety_str) << "` |\n"
           << "| Recording Stripped (CL-01) | `" << (recording_stripped ? "true" : "false") << "` |\n"
           << "| Reproducibility Check | `" << prov.host_release_comparison << "` (`"
           << (prov.reproducible ? "true" : "false") << "`) |\n"
           << "| Source Digest (SHA-256) | `" << prov.source_digest << "` |\n"
           << "| MIR Digest (SHA-256) | `" << prov.mir_digest << "` |\n"
           << "| Binary Digest (SHA-256) | `" << prov.binary_digest << "` |\n"
           << "| Bundle Digest (SHA-256) | `" << bundle_digest << "` |\n\n";

        md << "## Module & MIR Complexity\n\n"
           << "| Metric | Value |\n|---|---|\n"
           << "| Project Source Files | " << linked_paths.size() << " |\n"
           << "| Functions (linked AST) | " << req.program.functions.size() << " |\n"
           << "| Extern Functions | " << req.program.extern_functions.size() << " |\n"
           << "| MIR Decision Points | " << mir_decision_points << " |\n\n";
        if (!linked_paths.empty()) {
            md << "**Project Files:** ";
            for (std::size_t i = 0; i < linked_paths.size(); ++i) {
                if (i) md << ", ";
                md << "`" << linked_paths[i] << "`";
            }
            md << "\n\n";
        }

        append_markdown_audit_section(md, audit, norm, audit_bd);
        append_markdown_trace_section(md, trace, write_trace, norm);
        append_markdown_sbom_api_companions(md, sbom, api_items, companions, bundle_digest, norm);
        md_text = std::move(md).str();
    }

    std::string html_text;
    if (emit_html) {
        std::size_t trace_ver = 0;
        for (const auto& row : trace.rows) {
            if (row.test_count > 0 || row.has_passing_evidence) ++trace_ver;
        }
        std::ostringstream html;
        append_html_head(html, "Salus Build Report — " + entry_display);
        html << "<div class=\"header\">\n<div class=\"title-row\">\n<h1>Salus Build Report</h1>\n"
             << "<div class=\"badges\">"
             << "<span class=\"badge " << (req.release_build ? "badge-pass" : "badge-info") << "\">"
             << (req.release_build ? "release" : "debug") << "</span>"
             << (recording_stripped ? "<span class=\"badge badge-pass\">CL-01 Stripped</span>" : "")
             << (prov.reproducible
                     ? "<span class=\"badge badge-pass\">Reproducible</span>"
                     : (req.verify_reproducible ? "<span class=\"badge badge-fail\">Mismatch</span>"
                                                : "<span class=\"badge badge-info\">Repro Skipped</span>"))
             << "</div>\n</div>\n"
             << "<div class=\"meta-line\">Schema: <code>salus.build_report.v1</code>";
        if (sde) html << " &middot; Source Date Epoch: <code>" << *sde << "</code>";
        html << " &middot; Entry: <code>" << html_escape(entry_display)
             << "</code> &middot; Bundle SHA-256: <code>" << html_escape(bundle_digest) << "</code></div>\n</div>\n";

        html << "<div class=\"kpi-grid\">\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">Artifact</div><div class=\"kpi-val\">"
             << prov.binary_size << " B</div><div class=\"kpi-sub\"><code>" << html_escape(binary_display)
             << "</code> (" << html_escape(target_display) << ")</div></div>\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">Traceability</div><div class=\"kpi-val\">"
             << (write_trace ? (std::to_string(trace_ver) + " / " + std::to_string(trace.rows.size())) : "N/A")
             << "</div><div class=\"kpi-sub\">"
             << (write_trace ? (std::to_string(trace.issues.size()) + " issues, " +
                                std::to_string(trace.evidence_records_count) + " evidence")
                             : "Not configured")
             << "</div></div>\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">Project Static Safety</div><div class=\"kpi-val\">"
             << audit_bd.project_unsafe_block_count << " unsafe</div><div class=\"kpi-sub\">"
             << audit_bd.project_extern_function_count << " project extern &middot; "
             << audit_bd.project_plaintext_allow_count << " plaintext allows</div></div>\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">SBOM &amp; API</div><div class=\"kpi-val\">"
             << sbom.components.size() << " pkgs</div><div class=\"kpi-sub\">"
             << api_items.size() << " exported declarations</div></div>\n"
             << "</div>\n";

        html << "<section>\n<h2>Build &amp; Artifact Summary</h2>\n<div class=\"table-wrap\">\n<table><tbody>\n";
        append_html_kv_row(html, "Schema", "salus.build_report.v1", true);
        if (sde) append_html_kv_row(html, "Source Date Epoch", std::to_string(*sde), true);
        if (req.manifest_path) append_html_kv_row(html, "Manifest", manifest_display, true);
        append_html_kv_row(html, "Entry", entry_display, true);
        append_html_kv_row(html, "Binary Artifact", binary_display + " (" + std::to_string(prov.binary_size) + " bytes)", true);
        append_html_kv_row(html, "Profile", req.release_build ? "release" : "debug", true);
        append_html_kv_row(html, "Target", target_display, true);
        append_html_kv_row(html, "Runtime Backend", req.backend.backend, true);
        append_html_kv_row(html, "Safety Class", safety_str.empty() ? "unspecified" : safety_str, true);
        append_html_kv_row(html, "Recording Stripped (CL-01)", recording_stripped ? "true" : "false", true);
        append_html_kv_row(html, "Reproducibility Check",
                           prov.host_release_comparison + " (" + (prov.reproducible ? "true" : "false") + ")", true);
        append_html_kv_row(html, "Source Digest (SHA-256)", prov.source_digest, true);
        append_html_kv_row(html, "MIR Digest (SHA-256)", prov.mir_digest, true);
        append_html_kv_row(html, "Binary Digest (SHA-256)", prov.binary_digest, true);
        append_html_kv_row(html, "Bundle Digest (SHA-256)", bundle_digest, true);
        html << "</tbody></table>\n</div>\n</section>\n";

        html << "<section>\n<h2>Module &amp; MIR Complexity</h2>\n<div class=\"table-wrap\">\n<table><tbody>\n";
        append_html_kv_row(html, "Project Source Files", std::to_string(linked_paths.size()));
        append_html_kv_row(html, "Functions (linked AST)", std::to_string(req.program.functions.size()));
        append_html_kv_row(html, "Extern Functions", std::to_string(req.program.extern_functions.size()));
        append_html_kv_row(html, "MIR Decision Points", std::to_string(mir_decision_points));
        html << "</tbody></table>\n</div>\n";
        if (!linked_paths.empty()) {
            html << "<details" << (linked_paths.size() <= 8 ? " open" : "") << "><summary>Project Files ("
                 << linked_paths.size() << ")</summary>\n<ul>\n";
            for (const auto& lp : linked_paths) {
                html << "<li><code>" << html_escape(lp) << "</code></li>\n";
            }
            html << "</ul>\n</details>\n";
        }
        html << "</section>\n";

        append_html_audit_section(html, audit, audit_bd);
        append_html_trace_section(html, trace, write_trace, norm);
        append_html_sbom_api_companions(html, sbom, api_items, companions, bundle_digest, norm);
        html_text = std::move(html).str();
    }

    std::optional<std::pair<std::string, std::string>> pjson;
    std::optional<std::pair<std::string, std::string>> pmd;
    std::optional<std::pair<std::string, std::string>> phtml;
    if (emit_json) pjson.emplace("build-report.json", json_text);
    if (emit_md) pmd.emplace("build-report.md", md_text);
    if (emit_html) phtml.emplace("build-report.html", html_text);

    if (!write_report_bundle(out_dir, companions, pjson, pmd, phtml, error_out)) {
        return false;
    }
    if (emit_json) out.build_report_json_path = (out_dir / "build-report.json").string();
    if (emit_md) out.build_report_md_path = (out_dir / "build-report.md").string();
    if (emit_html) out.build_report_html_path = (out_dir / "build-report.html").string();
    return true;
}

bool emit_verify_report(const VerifyReportRequest& req, VerifyReportOutcome& out, std::string& error_out) {
    const std::filesystem::path base_dir = weakly_canonical_path(req.manifest_path).parent_path();
    const ReportPathNormalizer norm(base_dir, req.driver);
    const std::string manifest_display = norm.normalize(req.manifest_path);
    const std::string entry_display = norm.normalize(req.manifest.entry);
    const std::string checks_display = norm.normalize(req.manifest.checks);
    const std::string reqs_display = req.requirements_effective ? norm.normalize(*req.requirements_effective) : "";

    const std::string resolved_backend = req.manifest.runtime_backend.value_or(
        req.runtime_backend.empty() ? std::string("standalone") : req.runtime_backend);
    salus::mir::BuildBackendOptions backend_opts;
    backend_opts.backend = resolved_backend;
    if (resolved_backend == "kcenon" && req.manifest.kcenon_adapters) {
        backend_opts.kcenon_adapters.push_back(*req.manifest.kcenon_adapters);
    }
    std::vector<std::string> resolved_adapters;
    if (resolved_backend == "kcenon") {
        if (req.entry_mir) {
            resolved_adapters = salus::mir::resolve_native_kcenon_adapters(*req.entry_mir, backend_opts);
        } else {
            std::vector<std::string> sources;
            sources.reserve(req.entry_files.size());
            for (const auto& f : req.entry_files) sources.push_back(f.path);
            resolved_adapters = salus::mir::resolve_kcenon_adapters_for_sources(sources, false, backend_opts);
        }
    }

    const cli_sub::AuditReport audit = normalize_audit_report(
        cli_sub::collect_audit(req.entry_program, req.entry_analysis, req.entry_files, req.manifest.entry,
                               resolved_backend), norm);
    const AuditBreakdown audit_bd = compute_audit_breakdown(audit, norm);

    cli_sub::SbomReport sbom;
    try {
        sbom = cli_sub::collect_sbom_report(
            req.manifest_path, req.manifest.entry, req.entry_program, req.entry_files, resolved_backend, "",
            req.driver, "cyclonedx", false, resolved_adapters);
    } catch (const std::exception& e) {
        error_out = std::string("failed to collect SBOM for verification report: ") + e.what();
        return false;
    }

    std::optional<std::string> bin_digest;
    std::size_t bin_size = 0;
    std::optional<cli_sub::ProvenanceReport> prov;
    if (req.binary_path) {
        const auto bin_bytes = read_file(*req.binary_path);
        if (!bin_bytes) {
            error_out = "cannot read binary '" + *req.binary_path + "' for verification report";
            return false;
        }
        bin_size = bin_bytes->size();
        bin_digest = salus::replay::source_digest(*bin_bytes);
        if (!req.entry_mir) {
            error_out = "missing lowered MIR for verification report provenance";
            return false;
        }
        backend_opts.kcenon_adapters = resolved_adapters;
        try {
            prov = cli_sub::collect_provenance_report(
                req.manifest_path, req.manifest.entry, req.entry_files, *req.entry_mir, *bin_bytes,
                backend_opts, "", req.driver, req.verify_reproducible, true, false, entry_display);
            out.reproducible = prov->reproducible;
        } catch (const std::exception& e) {
            error_out = std::string("failed to collect provenance for verification report: ") + e.what();
            return false;
        }
    }

    const bool passed = (req.entry_check_status == 0) &&
                        (req.trace_report.status == 0) &&
                        (req.test_report.exit_code == 0) &&
                        (!req.verify_reproducible || !req.binary_path || out.reproducible);
    const std::string overall_status = passed ? "passed" : "failed";

    std::vector<CompanionFile> companions;
    auto push_companion = [&](std::string name, std::string content) {
        const std::string sha = salus::replay::source_digest(content);
        const std::size_t sz = content.size();
        companions.push_back({std::move(name), std::move(content), sha, sz});
    };
    push_companion("audit.json", cli_sub::format_audit_json(audit));
    if (prov) push_companion("provenance.json", prov->json);
    push_companion("sbom.cdx.json", sbom.json);
    push_companion("tests.json", req.test_report.json);
    push_companion("trace.json", req.trace_report.json);
    std::sort(companions.begin(), companions.end(), [](const CompanionFile& a, const CompanionFile& b) {
        return a.name < b.name;
    });

    const bool emit_json = (req.report_format == "json" || req.report_format == "both" || req.report_format == "all");
    const bool emit_md = (req.report_format == "markdown" || req.report_format == "both" || req.report_format == "all");
    const bool emit_html = (req.report_format == "html" || req.report_format == "all");
    std::vector<std::string> all_outputs;
    for (const auto& c : companions) all_outputs.push_back(c.name);
    if (emit_json) all_outputs.emplace_back("verification-report.json");
    if (emit_md) all_outputs.emplace_back("verification-report.md");
    if (emit_html) all_outputs.emplace_back("verification-report.html");

    std::vector<std::string> protected_inputs = {req.manifest_path, req.manifest.entry, req.manifest.checks};
    if (req.requirements_effective) protected_inputs.push_back(*req.requirements_effective);
    if (req.binary_path) protected_inputs.push_back(*req.binary_path);
    for (const auto& f : req.entry_files) protected_inputs.push_back(f.path);
    for (const auto& ev : req.evidence_files) protected_inputs.push_back(ev);

    const std::filesystem::path out_dir(req.report_dir);
    if (!check_no_output_collisions(out_dir, all_outputs, protected_inputs, error_out)) {
        return false;
    }

    const auto doc_files = collect_project_doc_files(req.entry_files, norm, req.manifest.checks);
    auto api_items = cli_sub::collect_doc_summary(doc_files);
    std::sort(api_items.begin(), api_items.end(), [&](const auto& a, const auto& b) {
        const auto pa = norm.normalize(a.file);
        const auto pb = norm.normalize(b.file);
        if (pa != pb) return pa < pb;
        return a.line < b.line;
    });

    const auto sde = parse_source_date_epoch();
    const std::string binary_display = req.binary_path ? norm.normalize(*req.binary_path) : "";

    std::ostringstream core;
    core << "\"schema\":\"salus.verification_report.v1\""
         << ",\"overall_status\":" << json_quoted(overall_status);
    if (sde) core << ",\"source_date_epoch\":" << *sde;
    core << ",\"project\":{\"manifest\":" << json_quoted(manifest_display)
         << ",\"entry\":" << json_quoted(entry_display)
         << ",\"checks\":" << json_quoted(checks_display)
         << ",\"requirements\":" << (req.requirements_effective ? json_quoted(reqs_display) : "null")
         << ",\"runtime_backend\":" << json_quoted(req.runtime_backend)
         << ",\"report_format\":" << json_quoted(req.report_format) << '}';
    core << ",\"entry_check\":{\"status\":" << (req.entry_check_status == 0 ? "\"passed\"" : "\"failed\"")
         << ",\"exit_code\":" << req.entry_check_status << '}';
    std::size_t executed_cases = 0;
    for (const auto& c : req.test_report.cases) {
        if (!c.engines.empty()) ++executed_cases;
    }
    auto format_engine_set_display = [](const std::string& csv) {
        std::string out;
        out.reserve(csv.size() + 4);
        for (char ch : csv) {
            if (ch == ',') out += ", ";
            else out.push_back(ch);
        }
        return out;
    };
    auto format_case_engines = [](const std::vector<std::string>& engines) {
        std::string out;
        for (std::size_t j = 0; j < engines.size(); ++j) {
            if (j) out += ", ";
            out += engines[j];
        }
        return out;
    };
    std::string engine_sets_display;
    if (req.test_report.engine_sets.empty()) {
        engine_sets_display = "none";
    } else {
        for (std::size_t i = 0; i < req.test_report.engine_sets.size(); ++i) {
            if (i) engine_sets_display += "; ";
            engine_sets_display += format_engine_set_display(req.test_report.engine_sets[i]);
        }
    }
    std::string counts_summary = std::to_string(req.test_report.passed) + " passed, " +
                                 std::to_string(req.test_report.failed) + " failed";
    if (req.test_report.unsupported > 0) {
        counts_summary += ", " + std::to_string(req.test_report.unsupported) + " unsupported";
    }
    counts_summary += ", " + std::to_string(req.test_report.errors) + " errors";

    core << ",\"tests\":{\"engines\":" << json_quoted(req.test_report.engines)
         << ",\"engine_sets\":[";
    for (std::size_t i = 0; i < req.test_report.engine_sets.size(); ++i) {
        if (i) core << ',';
        core << json_quoted(req.test_report.engine_sets[i]);
    }
    core << ']'
         << ",\"without_ast\":" << req.test_report.without_ast
         << ",\"exit_code\":" << req.test_report.exit_code
         << ",\"total\":" << req.test_report.total
         << ",\"passed\":" << req.test_report.passed
         << ",\"failed\":" << req.test_report.failed
         << ",\"unsupported\":" << req.test_report.unsupported
         << ",\"errors\":" << req.test_report.errors
         << ",\"cases\":[";
    for (std::size_t i = 0; i < req.test_report.cases.size(); ++i) {
        if (i) core << ',';
        const auto& c = req.test_report.cases[i];
        core << "{\"name\":" << json_quoted(c.name)
             << ",\"file\":" << json_quoted(norm.normalize(c.file))
             << ",\"line\":" << c.line
             << ",\"status\":" << json_quoted(c.status)
             << ",\"engines\":[";
        for (std::size_t j = 0; j < c.engines.size(); ++j) {
            if (j) core << ',';
            core << json_quoted(c.engines[j]);
        }
        core << ']';
        if (c.reason) core << ",\"reason\":" << json_quoted(*c.reason);
        if (c.test_id) core << ",\"test_id\":" << json_quoted(*c.test_id);
        core << ",\"verifies\":[";
        for (std::size_t j = 0; j < c.verifies.size(); ++j) {
            if (j) core << ',';
            core << json_quoted(c.verifies[j]);
        }
        core << ']';
        if (c.failure_code) core << ",\"failure_code\":" << json_quoted(*c.failure_code);
        core << '}';
    }
    core << "]}";
    if (req.binary_path && bin_digest) {
        core << ",\"binary\":{\"path\":" << json_quoted(binary_display)
             << ",\"size\":" << bin_size
             << ",\"sha256\":" << json_quoted(*bin_digest)
             << ",\"reproducible_check\":" << (prov ? json_quoted(prov->host_release_comparison) : "\"skipped\"")
             << ",\"reproducible\":" << ((prov && prov->reproducible) ? "true" : "false") << '}';
    } else {
        core << ",\"binary\":null";
    }
    append_trace_summary_json(core, req.trace_report, true, norm);
    append_audit_summary_json(core, audit, audit_bd);
    append_sbom_summary_json(core, sbom);
    append_api_summary_json(core, api_items, norm);
    append_companions_json(core, companions);
    append_regulatory_scope_json(core);

    const std::string core_str = core.str();
    const std::string bundle_digest = salus::replay::source_digest(core_str);
    const std::string json_text = "{" + core_str + ",\"bundle_digest\":" + json_quoted(bundle_digest) + "}\n";

    std::string md_text;
    if (emit_md) {
        std::ostringstream md;
        md << "# Salus Verification Report\n\n"
           << "## Verification Overview\n\n"
           << "| Field | Value |\n|---|---|\n"
           << "| Schema | `salus.verification_report.v1` |\n"
           << "| Overall Status | `" << overall_status << "` |\n";
        if (sde) md << "| Source Date Epoch | `" << *sde << "` |\n";
        md << "| Manifest | `" << manifest_display << "` |\n"
           << "| Entry | `" << entry_display << "` |\n"
           << "| Checks Scope | `" << checks_display << "` |\n"
           << "| Requirements | `" << (req.requirements_effective ? reqs_display : "none") << "` |\n"
           << "| Entry Check | `" << (req.entry_check_status == 0 ? "passed" : "failed") << "` |\n"
           << "| Verification Tests (`" << engine_sets_display << "`) | `" << counts_summary << "` |\n"
           << "| Cases Without AST Comparison | `" << req.test_report.without_ast << " / " << executed_cases << "` |\n";
        if (req.binary_path && bin_digest) {
            md << "| Linked Binary | `" << binary_display << "` (" << bin_size << " bytes, sha256 `" << *bin_digest << "`) |\n"
               << "| Reproducibility Check | `" << (prov ? prov->host_release_comparison : "skipped") << "` |\n";
        }
        md << "| Bundle Digest (SHA-256) | `" << bundle_digest << "` |\n\n";

        md << "## Test Cases\n\n"
           << "| ID | Name | Location | Engines | Status | Verifies |\n|---|---|---|---|---|---|\n";
        for (const auto& c : req.test_report.cases) {
            std::string ver;
            for (std::size_t j = 0; j < c.verifies.size(); ++j) {
                if (j) ver += ", ";
                ver += "`" + md_escape(c.verifies[j]) + "`";
            }
            if (ver.empty()) ver = "-";
            const std::string eng = format_case_engines(c.engines);
            md << "| `" << (c.test_id ? md_escape(*c.test_id) : "-") << "` | `" << md_escape(c.name) << "` | `"
               << norm.normalize(c.file) << ":" << c.line << "` | " << (eng.empty() ? "-" : "`" + eng + "`")
               << " | `" << c.status << "` | " << ver << " |\n";
        }
        md << '\n';

        append_markdown_trace_section(md, req.trace_report, true, norm);
        append_markdown_audit_section(md, audit, norm, audit_bd);
        append_markdown_sbom_api_companions(md, sbom, api_items, companions, bundle_digest, norm);
        md_text = std::move(md).str();
    }

    std::string html_text;
    if (emit_html) {
        std::size_t trace_ver = 0;
        for (const auto& row : req.trace_report.rows) {
            if (row.test_count > 0 || row.has_passing_evidence) ++trace_ver;
        }
        std::ostringstream html;
        append_html_head(html, "Salus Verification Report — " + manifest_display);
        html << "<div class=\"header\">\n<div class=\"title-row\">\n<h1>Salus Verification Report</h1>\n"
             << "<div class=\"badges\">"
             << "<span class=\"badge " << (passed ? "badge-pass" : "badge-fail") << "\">"
             << (passed ? "PASSED" : "FAILED") << "</span>"
             << "<span class=\"badge " << (req.entry_check_status == 0 ? "badge-pass" : "badge-fail") << "\">Entry Check</span>"
             << (prov ? (prov->reproducible
                             ? "<span class=\"badge badge-pass\">Reproducible</span>"
                             : (req.verify_reproducible ? "<span class=\"badge badge-fail\">Mismatch</span>"
                                                        : "<span class=\"badge badge-info\">Repro Skipped</span>"))
                      : "")
             << "</div>\n</div>\n"
             << "<div class=\"meta-line\">Schema: <code>salus.verification_report.v1</code>";
        if (sde) html << " &middot; Source Date Epoch: <code>" << *sde << "</code>";
        html << " &middot; Manifest: <code>" << html_escape(manifest_display)
             << "</code> &middot; Bundle SHA-256: <code>" << html_escape(bundle_digest) << "</code></div>\n</div>\n";

        html << "<div class=\"kpi-grid\">\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">Overall Status</div><div class=\"kpi-val\">"
             << html_escape(overall_status) << "</div><div class=\"kpi-sub\">Entry check: "
             << (req.entry_check_status == 0 ? "passed" : "failed") << "</div></div>\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">Verification Tests</div><div class=\"kpi-val\">"
             << req.test_report.passed << " / " << req.test_report.total << "</div><div class=\"kpi-sub\">Engines: <code>"
             << html_escape(engine_sets_display) << "</code> &middot; Without AST: <code>"
             << req.test_report.without_ast << '/' << executed_cases << "</code> (" << req.test_report.failed
             << " failed, " << req.test_report.errors << " errors)</div></div>\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">Traceability</div><div class=\"kpi-val\">"
             << trace_ver << " / " << req.trace_report.rows.size() << "</div><div class=\"kpi-sub\">"
             << req.trace_report.evidence_records_count << " evidence &middot; "
             << req.trace_report.issues.size() << " issues</div></div>\n"
             << "<div class=\"kpi-card\"><div class=\"kpi-label\">Binary &amp; Project Safety</div><div class=\"kpi-val\">"
             << (req.binary_path && bin_digest ? (std::to_string(bin_size) + " B") : "No Binary")
             << "</div><div class=\"kpi-sub\">" << audit_bd.project_unsafe_block_count << " project unsafe &middot; "
             << audit_bd.project_extern_function_count << " project extern</div></div>\n"
             << "</div>\n";

        html << "<section>\n<h2>Verification Overview</h2>\n<div class=\"table-wrap\">\n<table><tbody>\n";
        append_html_kv_row(html, "Schema", "salus.verification_report.v1", true);
        append_html_kv_row(html, "Overall Status", overall_status, true);
        if (sde) append_html_kv_row(html, "Source Date Epoch", std::to_string(*sde), true);
        append_html_kv_row(html, "Manifest", manifest_display, true);
        append_html_kv_row(html, "Entry", entry_display, true);
        append_html_kv_row(html, "Checks Scope", checks_display, true);
        append_html_kv_row(html, "Requirements", req.requirements_effective ? reqs_display : "none", true);
        append_html_kv_row(html, "Entry Check", req.entry_check_status == 0 ? "passed" : "failed", true);
        append_html_kv_row(html, "Verification Tests", counts_summary + " (" + engine_sets_display + ")", true);
        append_html_kv_row(html, "Cases Without AST Comparison",
                           std::to_string(req.test_report.without_ast) + " / " + std::to_string(executed_cases), true);
        if (req.binary_path && bin_digest) {
            append_html_kv_row(html, "Linked Binary",
                               binary_display + " (" + std::to_string(bin_size) + " bytes, sha256 " + *bin_digest + ")",
                               true);
            append_html_kv_row(html, "Reproducibility Check", prov ? prov->host_release_comparison : "skipped", true);
        }
        append_html_kv_row(html, "Bundle Digest (SHA-256)", bundle_digest, true);
        html << "</tbody></table>\n</div>\n</section>\n";

        html << "<section>\n<h2>Test Cases</h2>\n<div class=\"table-wrap\">\n"
             << "<table><thead><tr><th>ID</th><th>Name</th><th>Location</th><th>Engines</th><th>Status</th><th>Verifies</th></tr></thead><tbody>\n";
        for (const auto& c : req.test_report.cases) {
            const std::string eng = format_case_engines(c.engines);
            const char* badge_cls =
                c.status == "passed" ? "badge-pass" : (c.status == "unsupported" ? "badge-info" : "badge-fail");
            html << "<tr><td><code>" << (c.test_id ? html_escape(*c.test_id) : "-") << "</code></td>"
                 << "<td><code>" << html_escape(c.name) << "</code></td>"
                 << "<td><code>" << html_escape(norm.normalize(c.file)) << ':' << c.line << "</code></td>"
                 << "<td>" << (eng.empty() ? "-" : "<code>" + html_escape(eng) + "</code>") << "</td>"
                 << "<td><span class=\"badge " << badge_cls << "\">" << html_escape(c.status) << "</span>";
            if (c.failure_code) {
                html << " <code>" << html_escape(*c.failure_code) << "</code>";
            } else if (c.reason) {
                html << ' ' << html_escape(*c.reason);
            }
            html << "</td><td>";
            if (c.verifies.empty()) {
                html << "-";
            } else {
                for (std::size_t j = 0; j < c.verifies.size(); ++j) {
                    if (j) html << ", ";
                    html << "<code>" << html_escape(c.verifies[j]) << "</code>";
                }
            }
            html << "</td></tr>\n";
        }
        html << "</tbody></table>\n</div>\n</section>\n";

        append_html_trace_section(html, req.trace_report, true, norm);
        append_html_audit_section(html, audit, audit_bd);
        append_html_sbom_api_companions(html, sbom, api_items, companions, bundle_digest, norm);
        html_text = std::move(html).str();
    }

    std::optional<std::pair<std::string, std::string>> pjson;
    std::optional<std::pair<std::string, std::string>> pmd;
    std::optional<std::pair<std::string, std::string>> phtml;
    if (emit_json) pjson.emplace("verification-report.json", json_text);
    if (emit_md) pmd.emplace("verification-report.md", md_text);
    if (emit_html) phtml.emplace("verification-report.html", html_text);

    if (!write_report_bundle(out_dir, companions, pjson, pmd, phtml, error_out)) {
        return false;
    }
    if (emit_json) out.verification_report_json_path = (out_dir / "verification-report.json").string();
    if (emit_md) out.verification_report_md_path = (out_dir / "verification-report.md").string();
    if (emit_html) out.verification_report_html_path = (out_dir / "verification-report.html").string();
    return true;
}

} // namespace salus::cli
