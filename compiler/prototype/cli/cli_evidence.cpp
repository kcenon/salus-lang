#include "cli_sbom_internal.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "cli_recording.hpp"
#include "live_io.hpp"
#include "mir.hpp"
#include "mir_verify.hpp"
#include "modules.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include "syntax.hpp"
#include "units.hpp"
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace salus::cli_sub {
using sbom_detail::compute_mir_digest;
using sbom_detail::resolve_backend_options;

int coverage_matrix_command(int argc, char** argv) {
    bool library = false;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "--library" && !library) { library = true; ++i; }
        else break;
    }
    if (i != argc - 1) return usage_error("expected coverage-matrix [--json] [--library] FILE");
    const std::string target = entry_file(argv[i]);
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
        auto mod = salus::mir::lower(program, analysis);
        if (files.size() > 1) {
            for (const auto& f : files) mod.sources.push_back(f.path);
        }

        std::optional<std::string> mir_digest;
        if (!library) {
            mir_digest = compute_mir_digest(mod);
        }

        auto mir_index_of = [&](const salus::Function& fn) -> salus::mir::Index {
            for (salus::mir::Index mi = 0; mi < mod.functions.size(); ++mi) {
                const auto& mfn = mod.functions[mi];
                if (!mfn.block_local && !mfn.method_specialization && mfn.name == fn.name &&
                    mfn.pos.file == fn.pos.file && mfn.pos.line == fn.pos.line && mfn.pos.column == fn.pos.column) {
                    return mi;
                }
            }
            return salus::mir::none;
        };

        const auto pos_le = [](const salus::Position& a, const salus::Position& b) {
            return a.line < b.line || (a.line == b.line && a.column <= b.column);
        };
        std::vector<std::size_t> fn_branches(program.functions.size(), 0);
        std::size_t total_decisions = 0;
        for (const auto& mfn : mod.functions) {
            std::size_t branches = 0;
            for (const auto& ins : mfn.code) {
                if (ins.op == salus::mir::Op::Branch) ++branches;
            }
            total_decisions += branches;
            if (branches == 0) continue;
            std::optional<std::size_t> owner;
            for (std::size_t fi = 0; fi < program.functions.size(); ++fi) {
                const auto& fn = program.functions[fi];
                if (fn.pos.file != mfn.pos.file) continue;
                if (!mfn.block_local && fn.pos.line == mfn.pos.line && fn.pos.column == mfn.pos.column &&
                    (mfn.name == fn.name || mfn.method_specialization)) {
                    owner = fi;
                    break;
                }
                if (mfn.block_local && pos_le(fn.pos, mfn.pos)) {
                    if (!owner || pos_le(program.functions[*owner].pos, fn.pos)) {
                        owner = fi;
                    }
                }
            }
            if (owner) fn_branches[*owner] += branches;
        }

        std::set<std::string> verified_ids;
        const salus::mir::Index orig_entry = mod.entry;
        const bool orig_result_main = mod.result_main;
        for (std::size_t fi = 0; fi < program.functions.size(); ++fi) {
            const auto& fn = program.functions[fi];
            if (!fn.is_test || fn.trace.verifies.empty()) continue;
            const salus::mir::Index mi = mir_index_of(fn);
            if (mi == salus::mir::none) continue;
            mod.entry = mi;
            mod.result_main = (mod.functions[mi].result.kind == salus::mir::Type::Struct);
            try {
                std::ostringstream test_out, test_err;
                salus::RunOptions test_opts;
                const salus::EntryOutcome outcome = salus::mir::run(mod, test_out, test_err, nullptr, test_opts);
                const bool passed = (outcome.kind == salus::EntryKind::Unit) || (outcome.value == 0);
                if (passed) {
                    for (const auto& v : fn.trace.verifies) verified_ids.insert(v);
                }
            } catch (const salus::Diagnostic& d) {
                if (d.code != "E_RUNTIME") throw;
            }
        }
        mod.entry = orig_entry;
        mod.result_main = orig_result_main;

        std::cout << "{\"schema\":\"salus.coverage_matrix.v1\",\"functions\":[";
        for (std::size_t fi = 0; fi < program.functions.size(); ++fi) {
            const auto& fn = program.functions[fi];
            const std::size_t decisions = fn_branches[fi];
            if (fi) std::cout << ',';
            std::cout << "{\"name\":" << json_escape(fn.name)
                      << ",\"is_test\":" << (fn.is_test ? "true" : "false");
            if (fn.trace.test_id) std::cout << ",\"test_id\":" << json_escape(*fn.trace.test_id);
            std::cout << ",\"mir_decision_points\":" << decisions
                      << ",\"requirements\":[";
            std::size_t ri = 0;
            for (const auto& r : fn.trace.requirements) {
                if (ri++) std::cout << ',';
                std::cout << "{\"id\":" << json_escape(r)
                          << ",\"verified\":" << (verified_ids.contains(r) ? "true" : "false") << '}';
            }
            std::cout << "],\"risk_controls\":[";
            std::size_t ci = 0;
            for (const auto& [cid, hz] : fn.trace.controls) {
                if (ci++) std::cout << ',';
                std::cout << "{\"id\":" << json_escape(cid)
                          << ",\"hazard\":" << json_escape(hz)
                          << ",\"verified\":" << (verified_ids.contains(cid) ? "true" : "false") << '}';
            }
            std::cout << "],\"verifies\":[";
            std::size_t vi = 0;
            for (const auto& v : fn.trace.verifies) {
                if (vi++) std::cout << ',';
                std::cout << json_escape(v);
            }
            std::cout << "]}";
        }
        std::cout << "],\"total_decision_points\":" << total_decisions
                  << ",\"verified_count\":" << verified_ids.size();
        if (mir_digest) std::cout << ",\"mir_digest\":" << json_escape(*mir_digest);
        std::cout << "}\n";
        return exit_ok;
    } catch (salus::mir::VerificationFailure& failure) {
        if (failure.sources.empty()) {
            for (const auto& f : files) failure.sources.push_back(f.path);
            if (failure.sources.empty()) failure.sources.push_back(target);
        }
        throw;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

int evidence_command(int argc, char** argv) {
    std::string binary_path, out_dir;
    std::string cli_backend, cli_kcenon_prefix, cli_kcenon_adapters, kcenon_lock_arg, usability_handoff_path;
    bool has_usability_handoff = false;
    char safety_class = 0;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--binary" && binary_path.empty() && i + 2 < argc) { binary_path = argv[i + 1]; i += 2; }
        else if (flag == "--backend" && cli_backend.empty() && i + 2 < argc) { cli_backend = argv[i + 1]; i += 2; }
        else if (flag.starts_with("--backend=") && cli_backend.empty()) { cli_backend = std::string(flag.substr(10)); ++i; }
        else if (flag == "--kcenon-prefix" && cli_kcenon_prefix.empty() && i + 2 < argc) { cli_kcenon_prefix = argv[i + 1]; i += 2; }
        else if (flag.starts_with("--kcenon-prefix=") && cli_kcenon_prefix.empty()) { cli_kcenon_prefix = std::string(flag.substr(16)); ++i; }
        else if (flag == "--kcenon-adapters" && cli_kcenon_adapters.empty() && i + 2 < argc) { cli_kcenon_adapters = argv[i + 1]; i += 2; }
        else if (flag.starts_with("--kcenon-adapters=") && cli_kcenon_adapters.empty()) { cli_kcenon_adapters = std::string(flag.substr(18)); ++i; }
        else if (flag == "--kcenon-lock" && kcenon_lock_arg.empty() && i + 2 < argc) { kcenon_lock_arg = argv[i + 1]; i += 2; }
        else if (flag == "--usability-handoff" && !has_usability_handoff && i + 2 < argc) {
            usability_handoff_path = argv[i + 1];
            has_usability_handoff = true;
            i += 2;
        } else if (flag.starts_with("--usability-handoff=") && !has_usability_handoff) {
            usability_handoff_path = std::string(flag.substr(20));
            has_usability_handoff = true;
            ++i;
        } else if (flag == "--safety-class" && !safety_class && i + 2 < argc) {
            const std::string_view cls = argv[i + 1];
            if (cls != "A" && cls != "B")
                return usage_error("evidence --safety-class supports release Class A or B");
            safety_class = cls[0];
            i += 2;
        } else if (flag == "-o" && out_dir.empty() && i + 2 < argc) { out_dir = argv[i + 1]; i += 2; }
        else break;
    }
    if (binary_path.empty() || !safety_class || out_dir.empty() || i != argc - 1 ||
        (has_usability_handoff && usability_handoff_path.empty()))
        return usage_error("expected evidence --binary BIN --safety-class A|B [--backend standalone|kcenon] [--kcenon-prefix DIR] [--kcenon-adapters LIST] [--kcenon-lock FILE] [--usability-handoff FILE] -o OUT_DIR FILE.salproj|FILE.sal");
    if (!cli_backend.empty() && cli_backend != "standalone" && cli_backend != "kcenon")
        return usage_error("--backend expects standalone or kcenon");
    if (cli_backend == "standalone" && !kcenon_lock_arg.empty())
        return usage_error("--backend standalone cannot be combined with --kcenon-lock");

    const std::string raw_arg = argv[i];
    const std::string effective_cli_backend = (cli_backend.empty() && !kcenon_lock_arg.empty()) ? "kcenon" : cli_backend;
    auto backend = resolve_backend_options(raw_arg, effective_cli_backend, cli_kcenon_prefix, cli_kcenon_adapters);
    if (backend.backend != "standalone" && backend.backend != "kcenon")
        return usage_error("unknown runtime backend '" + backend.backend + "'");

    const std::string target = entry_file(raw_arg);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    const auto bin_bytes = salus::cli::read_file(binary_path);
    if (!bin_bytes) return usage_error("cannot read release binary '" + binary_path + "'");

    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);
        const auto analysis = salus::detail::analyze(program, true, nullptr, nullptr, nullptr, safety_class);

        std::optional<std::string> kcenon_lock_digest;
        if (backend.backend == "kcenon" || !kcenon_lock_arg.empty()) {
            const auto kl = resolve_kcenon_lock_path(raw_arg, kcenon_lock_arg, argv[0], true);
            if (!kl) {
                return usage_error("kcenon evidence requires a valid kcenon.lock.json (pass --kcenon-lock FILE)");
            }
            (void)salus::project::read_kcenon_lock(*kl);
            if (const auto klb = salus::cli::read_file(*kl))
                kcenon_lock_digest = salus::replay::source_digest(*klb);
        }

        const auto mod = salus::cli::lower_linked(program, files, false);
        try {
            if (!salus::mir::matches_host_release(mod, target, argv[0], *bin_bytes, backend))
                return usage_error("binary does not match a fresh " + backend.backend + " host --release build");
        } catch (const std::exception& e) {
            return usage_error("cannot verify " + backend.backend + " host --release build: " + std::string(e.what()));
        }

        std::optional<std::string> handoff_text;
        std::optional<std::string> handoff_digest;
        if (has_usability_handoff) {
            handoff_text = salus::cli::read_file(usability_handoff_path);
            if (!handoff_text)
                return usage_error("cannot read usability handoff '" + usability_handoff_path + "'");
            const auto trim_ascii = [](std::string_view s) {
                const auto first = s.find_first_not_of(" \t\r\n");
                if (first == std::string_view::npos) return std::string_view{};
                return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
            };
            const auto formative = salus::live_io::json_get_string(*handoff_text, "formative_usability");
            if (!formative || trim_ascii(*formative).empty()) {
                return usage_error("E_EVIDENCE_USABILITY: usability_notes requires non-empty formative_usability");
            }
            const auto participants = salus::live_io::json_get_int(*handoff_text, "representative_user_participants");
            if (!participants || *participants < 0) {
                return usage_error("E_EVIDENCE_USABILITY: usability_notes requires non-negative integer representative_user_participants");
            }
            const auto residual_len = salus::live_io::json_array_len(*handoff_text, "residual_use_risks");
            if (!residual_len || *residual_len == 0) {
                return usage_error("E_EVIDENCE_USABILITY: usability_notes requires non-empty residual_use_risks");
            }
            const auto duties_len = salus::live_io::json_array_len(*handoff_text, "manufacturer_duties");
            if (!duties_len || *duties_len == 0) {
                return usage_error("E_EVIDENCE_USABILITY: usability_notes requires non-empty manufacturer_duties");
            }
            handoff_digest = salus::replay::source_digest(*handoff_text);
        }

        std::size_t total_decisions = 0;
        for (const auto& mfn : mod.functions) {
            for (const auto& ins : mfn.code) {
                if (ins.op == salus::mir::Op::Branch) ++total_decisions;
            }
        }
        std::size_t allow_count = 0, unsafe_count = 0;
        AstWalkCallbacks ev_cb;
        ev_cb.on_stmt = [&](const salus::Statement& st, const std::string&) {
            if (st.plaintext_allow) ++allow_count;
        };
        ev_cb.on_expr = [&](const salus::Expr& e, const std::string&, bool, bool) {
            if (e.is_unsafe) ++unsafe_count;
        };
        walk_program_ast(program, ev_cb);

        const std::string src_digest = salus::modules::digest(files);
        const std::string mir_digest = compute_mir_digest(mod);
        const std::string bin_digest = salus::replay::source_digest(*bin_bytes);
        std::string core = "{\"schema\":\"salus.evidence.v1\",\"release_only\":true"
                           ",\"safety_class\":" + json_escape(std::string(1, safety_class)) +
                           ",\"runtime_backend\":" + json_escape(backend.backend) +
                           ",\"entry\":" + json_escape(target) +
                           ",\"source_digest\":" + json_escape(src_digest) +
                           ",\"mir_digest\":" + json_escape(mir_digest) +
                           ",\"binary_digest\":" + json_escape(bin_digest) +
                           ",\"binary_size\":" + std::to_string(bin_bytes->size()) +
                           ",\"mir_decision_points\":" + std::to_string(total_decisions) +
                           ",\"plaintext_allows\":" + std::to_string(allow_count) +
                           ",\"unsafe_blocks\":" + std::to_string(unsafe_count) +
                           ",\"extern_functions\":" + std::to_string(program.extern_functions.size());
        if (kcenon_lock_digest) {
            core += ",\"kcenon_lock_digest\":" + json_escape(*kcenon_lock_digest);
        }
        if (handoff_digest) {
            core += ",\"usability_handoff\":\"usability/handoff.json\""
                    ",\"usability_handoff_sha256\":" + json_escape(*handoff_digest);
        }
        const std::string bundle_digest = salus::replay::source_digest(core);
        const std::string manifest = core + ",\"bundle_digest\":" + json_escape(bundle_digest) + "}\n";

        std::error_code ec;
        std::filesystem::create_directories(out_dir, ec);
        if (ec) return usage_error("cannot create evidence directory '" + out_dir + "'");
        const auto manifest_path = std::filesystem::path(out_dir) / "manifest.json";
        const auto handoff_out_path = std::filesystem::path(out_dir) / "usability" / "handoff.json";
        const auto aliases_output = [&](const std::filesystem::path& output, const std::string& input) {
            return std::filesystem::equivalent(output, input, ec);
        };
        if (aliases_output(manifest_path, binary_path) || aliases_output(manifest_path, argv[i]) ||
            (has_usability_handoff && aliases_output(manifest_path, usability_handoff_path)) ||
            std::ranges::any_of(files, [&](const auto& file) { return aliases_output(manifest_path, file.path); })) {
            return usage_error("evidence manifest would overwrite an input");
        }
        if (has_usability_handoff) {
            if (aliases_output(handoff_out_path, binary_path) || aliases_output(handoff_out_path, argv[i]) ||
                aliases_output(handoff_out_path, usability_handoff_path) ||
                std::ranges::any_of(files, [&](const auto& file) { return aliases_output(handoff_out_path, file.path); })) {
                return usage_error("evidence usability handoff would overwrite an input");
            }
            ec.clear();
            std::filesystem::create_directories(handoff_out_path.parent_path(), ec);
            if (ec) return usage_error("cannot create evidence usability directory");
            if (!salus::cli::write_file_atomic(handoff_out_path.string(), *handoff_text, false))
                return usage_error("cannot write evidence usability handoff");
        }
        if (!salus::cli::write_file_atomic(manifest_path.string(), manifest, false))
            return usage_error("cannot write evidence manifest");
        std::cout << manifest;
        return exit_ok;
    } catch (salus::mir::VerificationFailure& failure) {
        if (failure.sources.empty()) {
            for (const auto& f : files) failure.sources.push_back(f.path);
            if (failure.sources.empty()) failure.sources.push_back(target);
        }
        throw;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

namespace {
std::string_view trim_entry(std::string_view text, std::string_view blanks = " \t\r\n") {
    const auto first = text.find_first_not_of(blanks);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

bool check_display_unit(std::string_view unit) {
    // 언어의 단독 스칼라는 빈 단위를 허용하지만 표시·입력 명령은 단위 표기가 필수다.
    if (unit.empty()) {
        report("<units>", {{1, 1}, "E_UNIT", "missing explicit unit"});
        return false;
    }
    if (unit.find("mmHg") != std::string_view::npos) {
        report("<units>", {{1, 1}, "E_UNIT", "unit alias 'mmHg' requires --allow-alias mmHg=mm[Hg] in clinical entry"});
        return false;
    }
    try {
        (void)salus::parse_unit(unit, {1, 1});
    } catch (const salus::Diagnostic& d) {
        report("<units>", d);
        return false;
    }
    // 연산자 주변의 공백은 허용하되 별도 숫자 필드를 앞 기호의 지수로 읽지 않는다.
    const auto is_operator = [](char c) { return c == '.' || c == '/'; };
    for (auto i = unit.find_first_of(" \t"); i != unit.npos;) {
        const auto next = unit.find_first_not_of(" \t", i);
        if (next == unit.npos) break;
        if (i > 0 && !is_operator(unit[i - 1]) && !is_operator(unit[next])) {
            report("<units>", {{1, 1}, "E_UNIT", "unit exponents must be attached to the unit symbol"});
            return false;
        }
        i = unit.find_first_of(" \t", next);
    }
    return true;
}
} // namespace

int units_command(int argc, char** argv) {
    if (argc < 3) return usage_error("expected units format|parse-entry ...");
    const std::string_view sub = argv[2];
    static constexpr std::array<std::string_view, 3> input_aliases{"ml=mL", "mmHg=mm[Hg]", "mcg=ug"};
    if (argc == 3 && (sub == "--help" || sub == "-h")) {
        std::cout << "salus units format [--kind dose|measurement] VALUE UNIT\n"
                     "salus units parse-entry [--allow-alias LIST] 'VALUE UNIT'\n"
                     "Use an explicit unit. Attach exponents to their symbols, as in kg/m2.\n"
                     "The default dose format removes trailing fractional zeros. Measurement preserves them.\n"
                     "LIST selects comma-separated whole-unit spellings. Each pair may appear once.\n"
                     "Supported pairs are";
        for (auto pair : input_aliases) std::cout << ' ' << pair;
        std::cout << "\nExit codes\n  0 success\n  1 invalid input (E_UNIT)\n  2 invalid options\n";
        return exit_ok;
    }

    auto normalize_number = [](std::string_view raw, bool strip_trailing_zeros) -> std::optional<std::string> {
        std::string s(trim_entry(raw));
        bool neg = false;
        if (!s.empty() && (s.front() == '-' || s.front() == '+')) {
            neg = (s.front() == '-');
            s.erase(s.begin());
        }
        if (s.empty()) return std::nullopt;
        if (s.front() == '.') s.insert(s.begin(), '0'); // ISMP leading zero: .5 -> 0.5
        int dots = 0;
        for (char c : s) {
            if (c == '.') { if (++dots > 1) return std::nullopt; }
            else if (c < '0' || c > '9') return std::nullopt;
        }
        if (s.back() == '.') return std::nullopt;
        // Strip redundant leading zeros before decimal point (keep at least one digit)
        std::size_t dot = s.find('.');
        std::string int_part = dot == std::string::npos ? s : s.substr(0, dot);
        std::string frac_part = dot == std::string::npos ? "" : s.substr(dot + 1);
        std::size_t first_nz = int_part.find_first_not_of('0');
        int_part = first_nz == std::string::npos ? "0" : int_part.substr(first_nz);
        if (strip_trailing_zeros && !frac_part.empty()) {
            while (!frac_part.empty() && frac_part.back() == '0') frac_part.pop_back();
        }
        std::string out = (neg && (int_part != "0" || !frac_part.empty())) ? "-" : "";
        out += int_part;
        if (!frac_part.empty()) { out.push_back('.'); out += frac_part; }
        return out;
    };

    if (sub == "format") {
        std::string_view kind = "dose";
        int i = 3;
        if (i + 1 < argc && std::string_view(argv[i]) == "--kind") {
            kind = argv[i + 1];
            i += 2;
        }
        if (i + 2 != argc || std::string_view(argv[i]) == "--kind" ||
            (kind != "dose" && kind != "measurement"))
            return usage_error("expected units format [--kind dose|measurement] VALUE UNIT");
        const std::string_view val_str = argv[i];
        const auto unit_str = trim_entry(argv[i + 1], " \t");
        if (!check_display_unit(unit_str)) return exit_diagnosed;
        const auto formatted = normalize_number(val_str, kind == "dose");
        if (!formatted) {
            report("<units>", {{1, 1}, "E_UNIT", "invalid numeric value '" + std::string(val_str) + "'"});
            return exit_diagnosed;
        }
        std::cout << *formatted << ' ' << unit_str << '\n';
        return exit_ok;
    }

    if (sub == "parse-entry") {
        // 숫자를 환산하지 않는 입력 별칭이다. 기존 단위나 금지 약어의 재정의는 허용하지 않는다.
        std::map<std::string_view, std::string_view> aliases;
        int i = 3;
        while (i < argc && std::string_view(argv[i]) == "--allow-alias") {
            if (i + 2 >= argc) return usage_error("--allow-alias requires a list and an entry");
            std::string_view spec = argv[i + 1];
            for (;;) {
                const auto comma = spec.find(',');
                const auto pair = spec.substr(0, comma);
                if (std::find(input_aliases.begin(), input_aliases.end(), pair) == input_aliases.end())
                    return usage_error("invalid --allow-alias pair (see 'salus units --help')");
                const auto eq = pair.find('=');
                if (!aliases.emplace(pair.substr(0, eq), pair.substr(eq + 1)).second)
                    return usage_error("duplicate --allow-alias entry");
                if (comma == std::string_view::npos) break;
                spec.remove_prefix(comma + 1);
            }
            i += 2;
        }
        if (i != argc - 1) return usage_error("expected units parse-entry [--allow-alias a=b,...] ENTRY");
        const auto trimmed = trim_entry(argv[i]);
        if (trimmed.empty()) {
            report("<units>", {{1, 1}, "E_UNIT", "empty clinical unit entry"});
            return exit_diagnosed;
        }
        if (trimmed.find_first_of("\r\n") != trimmed.npos) {
            report("<units>", {{1, 1}, "E_UNIT", "unit entry must be on one line"});
            return exit_diagnosed;
        }
        const auto sep = trimmed.find_first_of(" \t");
        if (sep == std::string_view::npos) {
            report("<units>", {{1, 1}, "E_UNIT", "missing explicit unit in clinical entry '" + std::string(trimmed) + "'"});
            return exit_diagnosed;
        }
        const std::string_view num_part = trimmed.substr(0, sep);
        const auto entered = trim_entry(trimmed.substr(sep), " \t");
        const auto it = aliases.find(entered);
        const std::string unit_part(it == aliases.end() ? entered : it->second);
        if (!check_display_unit(unit_part)) return exit_diagnosed;
        const auto canonical = normalize_number(num_part, true);
        const auto preserved = normalize_number(num_part, false);
        if (!canonical || !preserved) {
            report("<units>", {{1, 1}, "E_UNIT", "invalid numeric value in clinical entry '" + std::string(num_part) + "'"});
            return exit_diagnosed;
        }
        std::cout << "{\"dose_display\":" << json_escape(*canonical + " " + unit_part)
                  << ",\"measurement_display\":" << json_escape(*preserved + " " + unit_part)
                  << ",\"unit\":" << json_escape(unit_part) << "}\n";
        return exit_ok;
    }

    return usage_error("expected units format or units parse-entry");
}

namespace {
std::string_view live_io_op_name(salus::live_io::Op op) {
    using L = salus::live_io::Op;
    switch (op) {
        case L::BytesNew: return "BytesNew";
        case L::BytesFromText: return "BytesFromText";
        case L::BytesLen: return "BytesLen";
        case L::BytesGet: return "BytesGet";
        case L::BytesPush: return "BytesPush";
        case L::BytesClear: return "BytesClear";
        case L::Listen: return "Listen";
        case L::Port: return "Port";
        case L::Accept: return "Accept";
        case L::Connect: return "Connect";
        case L::Read: return "Read";
        case L::Write: return "Write";
        case L::BytesToText: return "BytesToText";
        case L::FileRead: return "FileRead";
        case L::FilePublishNew: return "FilePublishNew";
        case L::TryConnect: return "TryConnect";
        case L::ConnectStatus: return "ConnectStatus";
        case L::TermIsTty: return "TermIsTty";
        case L::TermOpen: return "TermOpen";
        case L::TermCols: return "TermCols";
        case L::TermRows: return "TermRows";
        case L::TermWrite: return "TermWrite";
        case L::TermReadEvent: return "TermReadEvent";
        case L::EnvArgCount: return "EnvArgCount";
        case L::EnvArg: return "EnvArg";
        case L::EnvHas: return "EnvHas";
        case L::EnvGet: return "EnvGet";
        case L::IoEprintln: return "IoEprintln";
        case L::TimeNowUnixMs: return "TimeNowUnixMs";
        case L::TimeMonotonicMs: return "TimeMonotonicMs";
        case L::FileWrite: return "FileWrite";
        case L::FileAppend: return "FileAppend";
        case L::FileExists: return "FileExists";
        case L::FileSize: return "FileSize";
        case L::FileRemove: return "FileRemove";
        case L::FsMkdirAll: return "FsMkdirAll";
        case L::FsListDir: return "FsListDir";
        case L::MapNew: return "MapNew";
        case L::MapSet: return "MapSet";
        case L::MapGet: return "MapGet";
        case L::MapHas: return "MapHas";
        case L::MapRemove: return "MapRemove";
        case L::MapLen: return "MapLen";
        case L::MapKeys: return "MapKeys";
        case L::JsonValid: return "JsonValid";
        case L::JsonHas: return "JsonHas";
        case L::JsonGetStr: return "JsonGetStr";
        case L::JsonGetI64: return "JsonGetI64";
        case L::JsonEscape: return "JsonEscape";
        case L::ListenAddr: return "ListenAddr";
        case L::ConnectAddr: return "ConnectAddr";
        case L::TryConnectAddr: return "TryConnectAddr";
        case L::JsonIsStr: return "JsonIsStr";
        case L::JsonIsI64: return "JsonIsI64";
        case L::JsonArrayLen: return "JsonArrayLen";
        case L::JsonGetNumStr: return "JsonGetNumStr";
        case L::BytesIsValidUtf8: return "BytesIsValidUtf8";
    }
    return "Unknown";
}

std::string_view live_io_capability_category(salus::live_io::Op op) {
    using L = salus::live_io::Op;
    switch (op) {
        case L::BytesNew:
        case L::BytesFromText:
        case L::BytesLen:
        case L::BytesGet:
        case L::BytesPush:
        case L::BytesClear:
        case L::BytesToText:
        case L::BytesIsValidUtf8:
            return "bytes";
        case L::Listen:
        case L::Port:
        case L::Accept:
        case L::Connect:
        case L::Read:
        case L::Write:
        case L::TryConnect:
        case L::ConnectStatus:
        case L::ListenAddr:
        case L::ConnectAddr:
        case L::TryConnectAddr:
            return "network";
        case L::FileRead:
        case L::FilePublishNew:
        case L::FileWrite:
        case L::FileAppend:
        case L::FileExists:
        case L::FileSize:
        case L::FileRemove:
        case L::FsMkdirAll:
        case L::FsListDir:
            return "filesystem";
        case L::TermIsTty:
        case L::TermOpen:
        case L::TermCols:
        case L::TermRows:
        case L::TermWrite:
        case L::TermReadEvent:
            return "terminal";
        case L::EnvArgCount:
        case L::EnvArg:
        case L::EnvHas:
        case L::EnvGet:
            return "env";
        case L::IoEprintln:
            return "io";
        case L::TimeNowUnixMs:
        case L::TimeMonotonicMs:
            return "time";
        case L::MapNew:
        case L::MapSet:
        case L::MapGet:
        case L::MapHas:
        case L::MapRemove:
        case L::MapLen:
        case L::MapKeys:
            return "map";
        case L::JsonValid:
        case L::JsonHas:
        case L::JsonGetStr:
        case L::JsonGetI64:
        case L::JsonEscape:
        case L::JsonIsStr:
        case L::JsonIsI64:
        case L::JsonArrayLen:
        case L::JsonGetNumStr:
            return "json";
    }
    return "unknown";
}

std::string extract_doc_comment(const std::vector<std::string>& lines, int decl_line) {
    if (decl_line <= 1 || static_cast<std::size_t>(decl_line - 1) > lines.size()) return {};
    std::vector<std::string> doc_lines;
    bool seen_comment = false;
    for (int ln = decl_line - 2; ln >= 0; --ln) {
        const std::string& raw = lines[static_cast<std::size_t>(ln)];
        const auto first = raw.find_first_not_of(" \t\r");
        if (first == std::string::npos) break;
        std::string_view sv(raw.data() + first, raw.size() - first);
        if (!seen_comment && sv.starts_with("#[")) continue;
        if (!sv.starts_with("//")) break;
        seen_comment = true;
        sv.remove_prefix(2);
        if (!sv.empty() && sv.front() == '/') sv.remove_prefix(1);
        if (!sv.empty() && sv.front() == ' ') sv.remove_prefix(1);
        while (!sv.empty() && (sv.back() == '\r' || sv.back() == ' ')) sv.remove_suffix(1);
        doc_lines.emplace_back(sv);
    }
    std::reverse(doc_lines.begin(), doc_lines.end());
    std::string joined;
    for (std::size_t idx = 0; idx < doc_lines.size(); ++idx) {
        if (idx) joined.push_back('\n');
        joined += doc_lines[idx];
    }
    return joined;
}

std::vector<DocItemSummary> collect_doc_from_parsed(const std::string& path,
                                                    const std::string& text,
                                                    const salus::Program& prog) {
    std::vector<std::string> lines;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) lines.push_back(line);

    std::vector<DocItemSummary> items;
    for (const auto& fn : prog.functions) {
        if (!fn.exported) continue;
        std::string sig = (fn.is_async ? "async fn " : "fn ") + fn.name + "(";
        for (std::size_t p = 0; p < fn.params.size(); ++p) {
            if (p) sig += ", ";
            sig += fn.params[p].name + ": " + fn.params[p].type.name;
        }
        sig += ") -> " + fn.result.name;
        items.push_back({prog.module_name, path, "fn", fn.name, std::move(sig),
                         extract_doc_comment(lines, fn.pos.line), fn.pos.line});
    }
    for (const auto& st : prog.structures) {
        if (!st.exported) continue;
        const std::string kind = st.variants ? "enum" : "struct";
        items.push_back({prog.module_name, path, kind, st.name, kind + " " + st.name,
                         extract_doc_comment(lines, st.pos.line), st.pos.line});
    }
    for (const auto& c : prog.constants) {
        if (!c.exported) continue;
        items.push_back({prog.module_name, path, "const", c.name, "const " + c.name + ": " + c.type.name,
                         extract_doc_comment(lines, c.pos.line), c.pos.line});
    }
    return items;
}
} // namespace

AuditReport collect_audit(const salus::Program& program,
                          const salus::detail::Analysis& analysis,
                          const std::vector<salus::modules::File>& files,
                          const std::string& target,
                          const std::string& runtime_backend) {
    AuditReport out;
    out.runtime_backend = runtime_backend;
    auto file_of = [&](const salus::Position& pos) -> std::string {
        return pos.file < files.size() ? files[pos.file].path : target;
    };

    AstWalkCallbacks cb;
    cb.on_stmt = [&](const salus::Statement& st, const std::string& fn_name) {
        if (st.plaintext_allow) {
            const auto& a = *st.plaintext_allow;
            out.allows.push_back({file_of(a.pos), a.pos.line, a.pos.column, fn_name, a.risk, a.phi, a.reason});
        }
    };
    cb.on_expr = [&](const salus::Expr& e, const std::string& fn_name, bool, bool) {
        if (e.is_unsafe) {
            out.unsafes.push_back({file_of(e.pos), e.pos.line, e.pos.column, fn_name, e.safety_rationale});
        }
        const auto it = analysis.exprs.find(&e);
        if (it != analysis.exprs.end() &&
            (it->second.builtin == salus::detail::Builtin::LiveIo ||
             it->second.builtin == salus::detail::Builtin::LiveDrop)) {
            out.live_ios.push_back({
                file_of(e.pos),
                e.pos.line,
                e.pos.column,
                fn_name,
                e.text,
                std::string(live_io_op_name(it->second.live_op)),
                std::string(live_io_capability_category(it->second.live_op)),
                salus::live_io::may_block(it->second.live_op),
            });
        }
    };
    walk_program_ast(program, cb);

    for (const auto& ex : program.extern_functions) {
        out.externs.push_back({file_of(ex.pos), ex.pos.line, ex.pos.column, ex.abi, ex.name});
    }
    return out;
}

std::string format_audit_json(const AuditReport& report) {
    std::ostringstream os;
    os << "{\"runtime_backend\":" << json_escape(report.runtime_backend)
       << ",\"plaintext_allows\":[";
    for (std::size_t i = 0; i < report.allows.size(); ++i) {
        const auto& a = report.allows[i];
        if (i) os << ',';
        os << "{\"file\":" << json_escape(a.file)
           << ",\"line\":" << a.line
           << ",\"column\":" << a.column
           << ",\"function\":" << json_escape(a.function)
           << ",\"risk\":" << json_escape(a.risk)
           << ",\"phi\":" << json_escape(a.phi)
           << ",\"reason\":" << json_escape(a.reason) << '}';
    }
    os << "],\"unsafe_blocks\":[";
    for (std::size_t i = 0; i < report.unsafes.size(); ++i) {
        const auto& u = report.unsafes[i];
        if (i) os << ',';
        os << "{\"file\":" << json_escape(u.file)
           << ",\"line\":" << u.line
           << ",\"column\":" << u.column
           << ",\"function\":" << json_escape(u.function)
           << ",\"rationale\":" << json_escape(u.rationale) << '}';
    }
    os << "],\"extern_functions\":[";
    for (std::size_t i = 0; i < report.externs.size(); ++i) {
        const auto& ex = report.externs[i];
        if (i) os << ',';
        os << "{\"file\":" << json_escape(ex.file)
           << ",\"line\":" << ex.line
           << ",\"column\":" << ex.column
           << ",\"abi\":" << json_escape(ex.abi)
           << ",\"name\":" << json_escape(ex.name) << '}';
    }
    os << "],\"live_io_capabilities\":[";
    for (std::size_t i = 0; i < report.live_ios.size(); ++i) {
        const auto& l = report.live_ios[i];
        if (i) os << ',';
        os << "{\"file\":" << json_escape(l.file)
           << ",\"line\":" << l.line
           << ",\"column\":" << l.column
           << ",\"function\":" << json_escape(l.function)
           << ",\"call\":" << json_escape(l.call)
           << ",\"op\":" << json_escape(l.op)
           << ",\"category\":" << json_escape(l.category)
           << ",\"may_block\":" << (l.may_block ? "true" : "false") << '}';
    }
    os << "]}\n";
    return std::move(os).str();
}

std::vector<DocItemSummary> collect_doc_summary(const std::vector<salus::modules::File>& files) {
    std::vector<DocItemSummary> all;
    for (const auto& f : files) {
        salus::Program prog;
        try {
            prog = salus::parse(f.text);
        } catch (const salus::Diagnostic&) {
            continue;
        }
        auto items = collect_doc_from_parsed(f.path, f.text, prog);
        all.insert(all.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
    }
    return all;
}

int doc_command(int argc, char** argv) {
    bool as_json = false;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { as_json = true; ++i; }
        else if (flag == "--markdown") { as_json = false; ++i; }
        else break;
    }
    if (i != argc - 1) return usage_error("expected doc [--json|--markdown] FILE|DIR");
    const std::string input = argv[i];
    std::error_code ec;
    std::vector<std::string> targets;
    if (std::filesystem::is_directory(input, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(input, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".sal") {
                targets.push_back(entry.path().string());
            }
        }
        std::sort(targets.begin(), targets.end());
    } else {
        targets.push_back(entry_file(input));
    }
    if (targets.empty()) return usage_error("no .sal files found at '" + input + "'");

    struct DocModule { std::string module_name, file; std::vector<DocItemSummary> items; };
    std::vector<DocModule> modules;

    for (const auto& path : targets) {
        const auto text = salus::cli::read_file(path);
        if (!text) return usage_error("cannot read source file '" + path + "'");
        salus::Program prog;
        try {
            prog = salus::parse(*text);
        } catch (const salus::Diagnostic& d) {
            report(path, d);
            return exit_diagnosed;
        }
        modules.push_back({prog.module_name, path, collect_doc_from_parsed(path, *text, prog)});
    }

    if (as_json) {
        std::cout << "{\"modules\":[";
        for (std::size_t mi = 0; mi < modules.size(); ++mi) {
            const auto& m = modules[mi];
            if (mi) std::cout << ',';
            std::cout << "{\"module\":" << json_escape(m.module_name)
                      << ",\"file\":" << json_escape(m.file) << ",\"items\":[";
            for (std::size_t ii = 0; ii < m.items.size(); ++ii) {
                const auto& it = m.items[ii];
                if (ii) std::cout << ',';
                std::cout << "{\"kind\":" << json_escape(it.kind)
                          << ",\"name\":" << json_escape(it.name)
                          << ",\"signature\":" << json_escape(it.signature)
                          << ",\"doc\":" << json_escape(it.doc)
                          << ",\"line\":" << it.line << '}';
            }
            std::cout << "]}";
        }
        std::cout << "]}\n";
    } else {
        for (const auto& m : modules) {
            std::cout << "# Module `" << m.module_name << "`\n\n";
            for (const auto& it : m.items) {
                std::cout << "## `" << it.signature << "`\n\n";
                if (!it.doc.empty()) std::cout << it.doc << "\n\n";
            }
        }
    }
    return exit_ok;
}

} // namespace salus::cli_sub
