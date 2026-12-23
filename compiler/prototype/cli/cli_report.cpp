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

std::filesystem::path weakly_canonical_path(const std::filesystem::path& p) {
    if (p.empty()) return {};
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(p, ec);
    if (!ec && !canon.empty()) return canon;
    const auto abs = std::filesystem::absolute(p, ec);
    return (!ec && !abs.empty()) ? abs.lexically_normal() : p.lexically_normal();
}

std::string normalize_display_path(const std::string& raw, const std::filesystem::path& base_dir) {
    if (raw.empty()) return {};
    const std::filesystem::path p(raw);
    const auto canon_p = weakly_canonical_path(p);
    const auto canon_base = weakly_canonical_path(base_dir);
    if (!canon_base.empty()) {
        const auto rel = canon_p.lexically_relative(canon_base);
        if (!rel.empty() && !rel.is_absolute() && *rel.begin() != "..") {
            return rel.generic_string();
        }
    }
    if (p.is_relative()) return p.lexically_normal().generic_string();
    return canon_p.generic_string();
}

bool is_within_dir(const std::filesystem::path& child, const std::filesystem::path& parent) {
    const auto canon_c = weakly_canonical_path(child);
    const auto canon_p = weakly_canonical_path(parent);
    if (canon_c == canon_p) return true;
    const auto rel = canon_c.lexically_relative(canon_p);
    return !rel.empty() && rel != "." && *rel.begin() != ".." && !rel.is_absolute();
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
    return true;
}

std::vector<salus::modules::File> collect_project_doc_files(const std::vector<salus::modules::File>& linked_files,
                                                            const std::filesystem::path& base_dir,
                                                            const std::optional<std::string>& checks_path) {
    std::vector<salus::modules::File> selected;
    std::set<std::filesystem::path> seen;
    for (std::size_t idx = 0; idx < linked_files.size(); ++idx) {
        const auto& f = linked_files[idx];
        const auto canon = weakly_canonical_path(f.path);
        if (idx == 0 || is_within_dir(canon, base_dir)) {
            if (seen.insert(canon).second) selected.push_back(f);
        }
    }
    if (checks_path && !checks_path->empty()) {
        std::error_code ec;
        if (std::filesystem::exists(*checks_path, ec) && !ec) {
            try {
                for (const auto& p : source_files(*checks_path)) {
                    const auto canon = weakly_canonical_path(p);
                    if (seen.contains(canon)) continue;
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
        return normalize_display_path(a.path, base_dir) < normalize_display_path(b.path, base_dir);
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
                               const std::filesystem::path& base_dir) {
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
            os << "{\"file\":" << json_quoted(normalize_display_path(is.file, base_dir))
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

void append_audit_summary_json(std::ostream& os, const cli_sub::AuditReport& audit) {
    std::size_t blocking = 0;
    for (const auto& l : audit.live_ios) {
        if (l.may_block) ++blocking;
    }
    os << ",\"audit\":{\"runtime_backend\":" << json_quoted(audit.runtime_backend)
       << ",\"plaintext_allow_count\":" << audit.allows.size()
       << ",\"unsafe_block_count\":" << audit.unsafes.size()
       << ",\"extern_function_count\":" << audit.externs.size()
       << ",\"live_io_count\":" << audit.live_ios.size()
       << ",\"live_io_blocking_count\":" << blocking << '}';
}

void append_sbom_summary_json(std::ostream& os, const cli_sub::SbomReport& sbom) {
    os << ",\"sbom\":{\"format\":" << json_quoted(sbom.format)
       << ",\"spec_version\":\"1.5\""
       << ",\"serial_number\":" << json_quoted(sbom.serial_number)
       << ",\"component_count\":" << sbom.components.size() << '}';
}

void append_api_summary_json(std::ostream& os,
                             const std::vector<cli_sub::DocItemSummary>& items,
                             const std::filesystem::path& base_dir) {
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
           << ",\"file\":" << json_quoted(normalize_display_path(it.file, base_dir))
           << ",\"kind\":" << json_quoted(it.kind)
           << ",\"name\":" << json_quoted(it.name)
           << ",\"signature\":" << json_quoted(it.signature)
           << ",\"documented\":" << (it.doc.empty() ? "false" : "true")
           << ",\"line\":" << it.line << '}';
    }
    os << "]}";
}

void append_markdown_audit_section(std::ostream& md, const cli_sub::AuditReport& audit,
                                   const std::filesystem::path& base_dir) {
    std::size_t blocking = 0;
    for (const auto& l : audit.live_ios) {
        if (l.may_block) ++blocking;
    }
    md << "## Static Safety Audit\n\n"
       << "| Metric | Count |\n|---|---|\n"
       << "| `#[allow(plaintext)]` | " << audit.allows.size() << " |\n"
       << "| `unsafe` blocks | " << audit.unsafes.size() << " |\n"
       << "| `extern` functions | " << audit.externs.size() << " |\n"
       << "| Live I/O call sites | " << audit.live_ios.size() << " (" << blocking << " blocking) |\n\n";

    if (!audit.allows.empty()) {
        md << "### Plaintext Allow Annotations\n\n"
           << "| Location | Function | Risk | PHI | Reason |\n|---|---|---|---|---|\n";
        for (const auto& a : audit.allows) {
            md << "| `" << normalize_display_path(a.file, base_dir) << ":" << a.line << ":" << a.column
               << "` | `" << md_escape(a.function) << "` | `" << md_escape(a.risk) << "` | `" << md_escape(a.phi)
               << "` | " << md_escape(a.reason) << " |\n";
        }
        md << '\n';
    }
    if (!audit.unsafes.empty()) {
        md << "### Unsafe Blocks\n\n"
           << "| Location | Function | Rationale |\n|---|---|---|\n";
        for (const auto& u : audit.unsafes) {
            md << "| `" << normalize_display_path(u.file, base_dir) << ":" << u.line << ":" << u.column
               << "` | `" << md_escape(u.function) << "` | " << md_escape(u.rationale) << " |\n";
        }
        md << '\n';
    }
}

void append_markdown_trace_section(std::ostream& md, const TraceReport& trace, bool enabled,
                                   const std::filesystem::path& base_dir) {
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
            md << "| `" << normalize_display_path(is.file, base_dir) << ":" << is.line << ":" << is.column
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
                                         const std::filesystem::path& base_dir) {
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
               << normalize_display_path(it.file, base_dir) << ":" << it.line << "` | `" << it.kind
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

} // namespace

bool emit_build_report(const BuildReportRequest& req, BuildReportOutcome& out, std::string& error_out) {
    const auto bin_bytes = read_file(req.output_binary);
    if (!bin_bytes) {
        error_out = "cannot read built binary '" + req.output_binary + "' for report generation";
        return false;
    }

    const std::filesystem::path base_dir = req.manifest_path
        ? weakly_canonical_path(*req.manifest_path).parent_path()
        : weakly_canonical_path(req.entry_path).parent_path();

    const std::string cli_backend_arg = req.backend_cli_set ? req.backend.backend : "";
    const cli_sub::AuditReport audit = cli_sub::collect_audit(
        req.program, req.analysis, req.files, req.entry_path, req.backend.backend);
    cli_sub::SbomReport sbom;
    try {
        sbom = cli_sub::collect_sbom_report(
            req.raw_arg, req.entry_path, req.program, req.files, cli_backend_arg, "", req.driver, "cyclonedx", false);
    } catch (const std::exception& e) {
        error_out = std::string("failed to collect SBOM for build report: ") + e.what();
        return false;
    }
    cli_sub::ProvenanceReport prov;
    try {
        prov = cli_sub::collect_provenance_report(
            req.raw_arg, req.entry_path, req.files, req.mir_module, *bin_bytes, req.backend, "", req.driver,
            req.verify_reproducible, req.release_build, false);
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
    const TraceReport trace = collect_trace_report(
        trace_target, trace_inv, trace_root, req.evidence_files, false, explicit_trace_cfg);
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

    const bool emit_json = (req.report_format == "json" || req.report_format == "both");
    const bool emit_md = (req.report_format == "markdown" || req.report_format == "both");
    std::vector<std::string> all_outputs;
    for (const auto& c : companions) all_outputs.push_back(c.name);
    if (emit_json) all_outputs.emplace_back("build-report.json");
    if (emit_md) all_outputs.emplace_back("build-report.md");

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
        req.files, base_dir, req.manifest ? std::optional<std::string>(req.manifest->checks) : std::nullopt);
    auto api_items = cli_sub::collect_doc_summary(doc_files);
    std::sort(api_items.begin(), api_items.end(), [&](const auto& a, const auto& b) {
        const auto pa = normalize_display_path(a.file, base_dir);
        const auto pb = normalize_display_path(b.file, base_dir);
        if (pa != pb) return pa < pb;
        return a.line < b.line;
    });

    std::vector<std::string> linked_paths;
    linked_paths.reserve(doc_files.size());
    for (const auto& f : doc_files) linked_paths.push_back(normalize_display_path(f.path, base_dir));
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

    std::ostringstream core;
    core << "\"schema\":\"salus.build_report.v1\"";
    if (sde) core << ",\"source_date_epoch\":" << *sde;
    core << ",\"project\":{\"manifest\":"
         << (req.manifest_path ? json_quoted(normalize_display_path(*req.manifest_path, base_dir)) : "null")
         << ",\"entry\":" << json_quoted(normalize_display_path(req.entry_path, base_dir))
         << ",\"checks\":" << (req.manifest ? json_quoted(normalize_display_path(req.manifest->checks, base_dir)) : "null")
         << ",\"requirements\":"
         << ((req.manifest && req.manifest->requirements)
                 ? json_quoted(normalize_display_path(*req.manifest->requirements, base_dir))
                 : "null")
         << ",\"runtime_backend\":" << json_quoted(req.backend.backend)
         << ",\"report_format\":" << json_quoted(req.report_format) << '}';
    core << ",\"artifact\":{\"path\":" << json_quoted(normalize_display_path(req.output_binary, base_dir))
         << ",\"profile\":" << json_quoted(req.release_build ? "release" : "debug")
         << ",\"target\":" << (req.target_triple.empty() ? "\"host\"" : json_quoted(req.target_triple))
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
    append_audit_summary_json(core, audit);
    append_trace_summary_json(core, trace, write_trace, base_dir);
    append_sbom_summary_json(core, sbom);
    append_api_summary_json(core, api_items, base_dir);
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
        if (req.manifest_path) {
            md << "| Manifest | `" << normalize_display_path(*req.manifest_path, base_dir) << "` |\n";
        }
        md << "| Entry | `" << normalize_display_path(req.entry_path, base_dir) << "` |\n"
           << "| Binary Artifact | `" << normalize_display_path(req.output_binary, base_dir) << "` (" << prov.binary_size << " bytes) |\n"
           << "| Profile | `" << (req.release_build ? "release" : "debug") << "` |\n"
           << "| Target | `" << (req.target_triple.empty() ? "host" : req.target_triple) << "` |\n"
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

        append_markdown_audit_section(md, audit, base_dir);
        append_markdown_trace_section(md, trace, write_trace, base_dir);
        append_markdown_sbom_api_companions(md, sbom, api_items, companions, bundle_digest, base_dir);
        md_text = std::move(md).str();
    }

    std::optional<std::pair<std::string, std::string>> pjson;
    std::optional<std::pair<std::string, std::string>> pmd;
    if (emit_json) pjson.emplace("build-report.json", json_text);
    if (emit_md) pmd.emplace("build-report.md", md_text);

    if (!write_report_bundle(out_dir, companions, pjson, pmd, error_out)) {
        return false;
    }
    if (emit_json) out.build_report_json_path = (out_dir / "build-report.json").string();
    if (emit_md) out.build_report_md_path = (out_dir / "build-report.md").string();
    return true;
}

bool emit_verify_report(const VerifyReportRequest& req, VerifyReportOutcome& out, std::string& error_out) {
    const std::filesystem::path base_dir = weakly_canonical_path(req.manifest_path).parent_path();

    const cli_sub::AuditReport audit = cli_sub::collect_audit(
        req.entry_program, req.entry_analysis, req.entry_files, req.manifest.entry, req.runtime_backend);
    cli_sub::SbomReport sbom;
    try {
        sbom = cli_sub::collect_sbom_report(
            req.manifest_path, req.manifest.entry, req.entry_program, req.entry_files, "", "", req.driver, "cyclonedx", false);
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
        if (req.entry_mir) {
            salus::mir::BuildBackendOptions backend;
            backend.backend = req.manifest.runtime_backend.value_or(req.runtime_backend);
            try {
                prov = cli_sub::collect_provenance_report(
                    req.manifest_path, req.manifest.entry, req.entry_files, *req.entry_mir, *bin_bytes,
                    backend, "", req.driver, req.verify_reproducible, true, false);
                out.reproducible = prov->reproducible;
            } catch (const std::exception& e) {
                error_out = std::string("failed to collect provenance for verification report: ") + e.what();
                return false;
            }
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

    const bool emit_json = (req.report_format == "json" || req.report_format == "both");
    const bool emit_md = (req.report_format == "markdown" || req.report_format == "both");
    std::vector<std::string> all_outputs;
    for (const auto& c : companions) all_outputs.push_back(c.name);
    if (emit_json) all_outputs.emplace_back("verification-report.json");
    if (emit_md) all_outputs.emplace_back("verification-report.md");

    std::vector<std::string> protected_inputs = {req.manifest_path, req.manifest.entry, req.manifest.checks};
    if (req.requirements_effective) protected_inputs.push_back(*req.requirements_effective);
    if (req.binary_path) protected_inputs.push_back(*req.binary_path);
    for (const auto& f : req.entry_files) protected_inputs.push_back(f.path);
    for (const auto& ev : req.evidence_files) protected_inputs.push_back(ev);

    const std::filesystem::path out_dir(req.report_dir);
    if (!check_no_output_collisions(out_dir, all_outputs, protected_inputs, error_out)) {
        return false;
    }

    const auto doc_files = collect_project_doc_files(req.entry_files, base_dir, req.manifest.checks);
    auto api_items = cli_sub::collect_doc_summary(doc_files);
    std::sort(api_items.begin(), api_items.end(), [&](const auto& a, const auto& b) {
        const auto pa = normalize_display_path(a.file, base_dir);
        const auto pb = normalize_display_path(b.file, base_dir);
        if (pa != pb) return pa < pb;
        return a.line < b.line;
    });

    const auto sde = parse_source_date_epoch();

    std::ostringstream core;
    core << "\"schema\":\"salus.verification_report.v1\""
         << ",\"overall_status\":" << json_quoted(overall_status);
    if (sde) core << ",\"source_date_epoch\":" << *sde;
    core << ",\"project\":{\"manifest\":" << json_quoted(normalize_display_path(req.manifest_path, base_dir))
         << ",\"entry\":" << json_quoted(normalize_display_path(req.manifest.entry, base_dir))
         << ",\"checks\":" << json_quoted(normalize_display_path(req.manifest.checks, base_dir))
         << ",\"requirements\":" << (req.requirements_effective
                                         ? json_quoted(normalize_display_path(*req.requirements_effective, base_dir))
                                         : "null")
         << ",\"runtime_backend\":" << json_quoted(req.runtime_backend)
         << ",\"report_format\":" << json_quoted(req.report_format) << '}';
    core << ",\"entry_check\":{\"status\":" << (req.entry_check_status == 0 ? "\"passed\"" : "\"failed\"")
         << ",\"exit_code\":" << req.entry_check_status << '}';
    core << ",\"tests\":{\"engines\":" << json_quoted(req.test_report.engines)
         << ",\"exit_code\":" << req.test_report.exit_code
         << ",\"total\":" << req.test_report.total
         << ",\"passed\":" << req.test_report.passed
         << ",\"failed\":" << req.test_report.failed
         << ",\"errors\":" << req.test_report.errors
         << ",\"cases\":[";
    for (std::size_t i = 0; i < req.test_report.cases.size(); ++i) {
        if (i) core << ',';
        const auto& c = req.test_report.cases[i];
        core << "{\"name\":" << json_quoted(c.name)
             << ",\"file\":" << json_quoted(normalize_display_path(c.file, base_dir))
             << ",\"line\":" << c.line
             << ",\"status\":" << json_quoted(c.status);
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
        core << ",\"binary\":{\"path\":" << json_quoted(normalize_display_path(*req.binary_path, base_dir))
             << ",\"size\":" << bin_size
             << ",\"sha256\":" << json_quoted(*bin_digest)
             << ",\"reproducible_check\":" << (prov ? json_quoted(prov->host_release_comparison) : "\"skipped\"")
             << ",\"reproducible\":" << ((prov && prov->reproducible) ? "true" : "false") << '}';
    } else {
        core << ",\"binary\":null";
    }
    append_trace_summary_json(core, req.trace_report, true, base_dir);
    append_audit_summary_json(core, audit);
    append_sbom_summary_json(core, sbom);
    append_api_summary_json(core, api_items, base_dir);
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
        md << "| Manifest | `" << normalize_display_path(req.manifest_path, base_dir) << "` |\n"
           << "| Entry | `" << normalize_display_path(req.manifest.entry, base_dir) << "` |\n"
           << "| Checks Scope | `" << normalize_display_path(req.manifest.checks, base_dir) << "` |\n"
           << "| Requirements | `" << (req.requirements_effective
                                           ? normalize_display_path(*req.requirements_effective, base_dir)
                                           : "none") << "` |\n"
           << "| Entry Check | `" << (req.entry_check_status == 0 ? "passed" : "failed") << "` |\n"
           << "| Three-Engine Tests (`" << req.test_report.engines << "`) | `"
           << req.test_report.passed << " passed, " << req.test_report.failed << " failed, "
           << req.test_report.errors << " errors` |\n";
        if (req.binary_path && bin_digest) {
            md << "| Linked Binary | `" << normalize_display_path(*req.binary_path, base_dir)
               << "` (" << bin_size << " bytes, sha256 `" << *bin_digest << "`) |\n"
               << "| Reproducibility Check | `" << (prov ? prov->host_release_comparison : "skipped") << "` |\n";
        }
        md << "| Bundle Digest (SHA-256) | `" << bundle_digest << "` |\n\n";

        md << "## Test Cases\n\n"
           << "| ID | Name | Location | Status | Verifies |\n|---|---|---|---|---|\n";
        for (const auto& c : req.test_report.cases) {
            std::string ver;
            for (std::size_t j = 0; j < c.verifies.size(); ++j) {
                if (j) ver += ", ";
                ver += "`" + md_escape(c.verifies[j]) + "`";
            }
            if (ver.empty()) ver = "-";
            md << "| `" << (c.test_id ? md_escape(*c.test_id) : "-") << "` | `" << md_escape(c.name) << "` | `"
               << normalize_display_path(c.file, base_dir) << ":" << c.line << "` | `" << c.status << "` | "
               << ver << " |\n";
        }
        md << '\n';

        append_markdown_trace_section(md, req.trace_report, true, base_dir);
        append_markdown_audit_section(md, audit, base_dir);
        append_markdown_sbom_api_companions(md, sbom, api_items, companions, bundle_digest, base_dir);
        md_text = std::move(md).str();
    }

    std::optional<std::pair<std::string, std::string>> pjson;
    std::optional<std::pair<std::string, std::string>> pmd;
    if (emit_json) pjson.emplace("verification-report.json", json_text);
    if (emit_md) pmd.emplace("verification-report.md", md_text);

    if (!write_report_bundle(out_dir, companions, pjson, pmd, error_out)) {
        return false;
    }
    if (emit_json) out.verification_report_json_path = (out_dir / "verification-report.json").string();
    if (emit_md) out.verification_report_md_path = (out_dir / "verification-report.md").string();
    return true;
}

} // namespace salus::cli
