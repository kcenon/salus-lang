#include "cli_sbom_internal.hpp"
#include "cli_subcommands.hpp"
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
#include "third_party/monocypher/monocypher.h"
#include "units.hpp"
#include "version.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <windows.h>
#include <bcrypt.h>
#endif
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace salus::cli_sub {
using sbom_detail::compute_mir_digest;
using sbom_detail::resolve_backend_options;

namespace {
constexpr std::uint32_t kArgon2BlocksKiB = 19456u;
constexpr std::uint32_t kArgon2Passes = 3u;
constexpr std::uint32_t kArgon2Lanes = 1u;
constexpr std::string_view kVendoredMonocypherSha256 =
    "a4ea948225b6a9c14801fb353a07a8db9e5b1d36b81ed0a55944e4508117cd7c";
constexpr std::string_view kVendoredPicoSha2Sha256 =
    "e6bb873ecc1661a5d2d6541801e58a12e6772a7d15bf0c1d343ed8ffc1eef7b2";

std::filesystem::path weakly_canonical_fallback(const std::filesystem::path& p) {
    if (p.empty()) return {};
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(p, ec);
    if (!ec && !canon.empty()) return canon;
    const auto abs = std::filesystem::absolute(p, ec);
    return (!ec && !abs.empty()) ? abs.lexically_normal() : p.lexically_normal();
}

std::filesystem::path locate_compiler_binary(const char* driver) {
    std::error_code ec;
    const std::filesystem::path resolved = salus::modules::resolve_self_executable(
        driver && *driver ? std::filesystem::path(driver) : std::filesystem::path{});
    if (!resolved.empty() && std::filesystem::is_regular_file(resolved, ec) && !ec) {
        return resolved;
    }
    return {};
}

std::optional<std::filesystem::path> locate_proto_root(const std::filesystem::path& compiler_bin) {
    if (compiler_bin.empty()) return std::nullopt;
    std::error_code ec;
    std::filesystem::path cur = compiler_bin.parent_path();
    for (int depth = 0; depth < 6 && !cur.empty(); ++depth) {
        if (std::filesystem::is_regular_file(cur / "third_party" / "monocypher" / "monocypher.c", ec)) return cur;
        if (std::filesystem::is_regular_file(cur / "compiler" / "prototype" / "third_party" / "monocypher" / "monocypher.c", ec))
            return cur / "compiler" / "prototype";
        const auto parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return std::nullopt;
}

std::filesystem::path locate_invoked_binary(const char* driver) {
    std::error_code ec;
    const std::filesystem::path resolved = salus::modules::resolve_invoked_executable(
        driver && *driver ? std::filesystem::path(driver) : std::filesystem::path{});
    if (!resolved.empty() && std::filesystem::is_regular_file(resolved, ec) && !ec) {
        return resolved;
    }
    return {};
}

std::optional<std::filesystem::path> locate_repo_root(const std::filesystem::path& compiler_bin,
                                                      const std::optional<std::filesystem::path>& proto_root,
                                                      const std::filesystem::path& invoked_bin = {}) {
    std::error_code ec;
    auto has_stdlib_shims = [&](const std::filesystem::path& candidate) {
        std::error_code lec;
        return !candidate.empty() &&
               std::filesystem::is_regular_file(candidate / "stdlib" / "salus" / "tls_http_shim.c", lec) && !lec;
    };
    if (const char* env_dir = std::getenv("SALUS_STDLIB_DIR"); env_dir && *env_dir) {
        const std::filesystem::path env_p(env_dir);
        for (const auto& cand : {env_p, env_p / "share" / "salus", env_p.parent_path(), env_p.parent_path().parent_path()}) {
            if (has_stdlib_shims(cand)) return weakly_canonical_fallback(cand);
        }
    }
    if (const char* home_dir = std::getenv("SALUS_HOME"); home_dir && *home_dir) {
        const std::filesystem::path home_p(home_dir);
        for (const auto& cand : {home_p / "share" / "salus", home_p}) {
            if (has_stdlib_shims(cand)) return weakly_canonical_fallback(cand);
        }
    }
    if (proto_root) {
        const auto cand = proto_root->parent_path().parent_path();
        if (has_stdlib_shims(cand)) return weakly_canonical_fallback(cand);
    }
    for (const auto& bin : {compiler_bin, invoked_bin}) {
        if (bin.empty() || !bin.has_parent_path()) continue;
        std::filesystem::path cur = bin.parent_path();
        for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
            if (has_stdlib_shims(cur)) return weakly_canonical_fallback(cur);
            const auto share = cur / "share" / "salus";
            if (has_stdlib_shims(share)) return weakly_canonical_fallback(share);
            const auto parent = cur.parent_path();
            if (parent == cur) break;
            cur = parent;
        }
    }
    if (const char* xdg_data = std::getenv("XDG_DATA_HOME"); xdg_data && *xdg_data) {
        const auto cand = std::filesystem::path(xdg_data) / "salus";
        if (has_stdlib_shims(cand)) return weakly_canonical_fallback(cand);
    }
    if (const char* user_home = std::getenv("HOME"); user_home && *user_home) {
        const auto cand = std::filesystem::path(user_home) / ".local" / "share" / "salus";
        if (has_stdlib_shims(cand)) return weakly_canonical_fallback(cand);
    }
    for (const char* sys_dir : {"/usr/local/share/salus", "/usr/local/lib/salus/share/salus",
                                "/opt/homebrew/share/salus", "/usr/share/salus"}) {
        if (has_stdlib_shims(sys_dir)) return weakly_canonical_fallback(sys_dir);
    }
    return std::nullopt;
}

std::filesystem::path resolve_runtime_archive(const std::filesystem::path& compiler_bin,
                                              const std::optional<std::filesystem::path>& proto_root,
                                              const std::filesystem::path& invoked_bin = {}) {
    std::error_code ec;
    std::vector<std::filesystem::path> candidates;
    for (const auto& bin : {compiler_bin, invoked_bin}) {
        if (bin.empty() || !bin.has_parent_path()) continue;
        const auto bin_dir = bin.parent_path();
        const auto prefix = bin_dir.parent_path();
        candidates.push_back(bin_dir / "libsalus_rt.a");
        candidates.push_back(prefix / "lib" / "salus" / "libsalus_rt.a");
        candidates.push_back(prefix / "lib" / "libsalus_rt.a");
        candidates.push_back(prefix / "lib64" / "salus" / "libsalus_rt.a");
        candidates.push_back(prefix / "lib64" / "libsalus_rt.a");
    }
    if (proto_root) {
        candidates.push_back(*proto_root / "build" / "libsalus_rt.a");
    }
    if (const char* home_dir = std::getenv("SALUS_HOME"); home_dir && *home_dir) {
        const std::filesystem::path base(home_dir);
        candidates.push_back(base / "bin" / "libsalus_rt.a");
        candidates.push_back(base / "lib" / "salus" / "libsalus_rt.a");
        candidates.push_back(base / "lib" / "libsalus_rt.a");
    }
    if (const char* user_home = std::getenv("HOME"); user_home && *user_home) {
        candidates.push_back(std::filesystem::path(user_home) / ".local" / "lib" / "salus" / "libsalus_rt.a");
    }
    for (const char* sys_dir : {"/usr/local/lib/salus", "/usr/local/lib",
                                "/opt/homebrew/lib/salus", "/opt/homebrew/lib", "/usr/lib/salus"}) {
        candidates.push_back(std::filesystem::path(sys_dir) / "libsalus_rt.a");
    }
    for (const auto& cand : candidates) {
        if (!cand.empty() && std::filesystem::is_regular_file(cand, ec) && !ec) {
            return weakly_canonical_fallback(cand);
        }
        ec.clear();
    }
    return {};
}

std::optional<std::string> digest_files_concat_exact(const std::vector<std::filesystem::path>& paths) {
    if (paths.empty()) return std::nullopt;
    std::string acc;
    for (const auto& p : paths) {
        const auto bytes = salus::cli::read_file(p.string());
        if (!bytes) return std::nullopt;
        acc.append(p.filename().string());
        acc.push_back('\0');
        acc.append(*bytes);
        acc.push_back('\0');
    }
    return salus::replay::source_digest(acc);
}

std::optional<std::string> digest_single_file_exact(const std::filesystem::path& path) {
    if (path.empty()) return std::nullopt;
    const auto bytes = salus::cli::read_file(path.string());
    if (!bytes) return std::nullopt;
    return salus::replay::source_digest(*bytes);
}

std::vector<std::string> split_csv_tokens(std::string_view text) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const auto comma = text.find(',', pos);
        const std::size_t end = (comma == std::string_view::npos) ? text.size() : comma;
        std::string_view tok = text.substr(pos, end - pos);
        const auto first = tok.find_first_not_of(" \t\r\n");
        if (first != std::string_view::npos) {
            const auto last = tok.find_last_not_of(" \t\r\n");
            out.emplace_back(tok.substr(first, last - first + 1));
        }
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return out;
}

std::vector<std::string> expand_sbom_kcenon_adapters(const std::vector<std::string>& raw) {
    static constexpr std::array<const char*, 6> kAllAdapters = {
        "pool", "container", "observability", "database", "network", "pacs",
    };
    auto is_known = [](std::string_view token) {
        return token == "pool" || token == "container" || token == "observability" ||
               token == "database" || token == "network" || token == "pacs";
    };
    std::vector<std::string> expanded;
    std::set<std::string> seen;
    for (const auto& item : raw) {
        for (const auto& token : split_csv_tokens(item)) {
            if (token == "all") {
                for (const char* name : kAllAdapters) {
                    if (seen.insert(name).second) expanded.emplace_back(name);
                }
            } else {
                if (!is_known(token)) {
                    throw std::runtime_error(
                        "unknown kcenon adapter '" + token +
                        "' (available: all, pool, container, observability, database, network, pacs)");
                }
                if (seen.insert(token).second) expanded.push_back(token);
            }
        }
    }
    if (!raw.empty() && expanded.empty()) {
        throw std::runtime_error(
            "empty kcenon adapter specification (expected adapter names or all)");
    }
    return expanded;
}

std::string bytes_to_hex(const std::uint8_t* data, std::size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(n * 2, '\0');
    for (std::size_t i = 0; i < n; ++i) {
        out[i * 2] = kHex[(data[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

bool csprng_fill(std::uint8_t* dst, std::size_t len) {
#ifdef _WIN32
    return BCryptGenRandom(nullptr, dst, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    const int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    std::size_t off = 0;
    while (off < len) {
        const ssize_t r = ::read(fd, dst + off, len - off);
        if (r < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return false;
        }
        if (r == 0) {
            ::close(fd);
            return false;
        }
        off += static_cast<std::size_t>(r);
    }
    ::close(fd);
    return true;
#endif
}

void derive_seal_key(const std::string& key_text, const std::uint8_t salt[16], std::uint8_t key32[32]) {
    std::vector<std::uint8_t> work(static_cast<std::size_t>(kArgon2BlocksKiB) * 1024u);
    crypto_argon2_config cfg{CRYPTO_ARGON2_ID, kArgon2BlocksKiB, kArgon2Passes, kArgon2Lanes};
    crypto_argon2_inputs in{
        reinterpret_cast<const std::uint8_t*>(key_text.data()),
        salt,
        static_cast<std::uint32_t>(key_text.size()),
        16u,
    };
    crypto_argon2(key32, 32u, work.data(), cfg, in, crypto_argon2_no_extras);
    crypto_wipe(work.data(), work.size());
}

bool ci_starts_with(std::string_view text, std::string_view lit) {
    if (text.size() < lit.size()) return false;
    for (std::size_t i = 0; i < lit.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(lit[i]))) {
            return false;
        }
    }
    return true;
}

bool contains_ci_substr(std::string_view haystack, std::string_view needle) {
    if (needle.empty() || haystack.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        if (ci_starts_with(haystack.substr(i), needle)) return true;
    }
    return false;
}

bool detect_unmasked_phi(std::string_view text, std::string& marker_out) {
    const std::size_t n = text.size();
    auto is_d = [](char c) { return c >= '0' && c <= '9'; };
    auto is_al = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (std::size_t i = 0; i < n; ++i) {
        const std::string_view rem = text.substr(i);
        for (std::string_view pat : {"phi:", "rrn:", "ssn:", "pid-5|", "patientname=", "patient_name=", "mrn=", "dob=", "bearer ", "basic "}) {
            if (ci_starts_with(rem, pat)) {
                marker_out = std::string(pat);
                return true;
            }
        }
        if ((i == 0 || text[i - 1] == '\r' || text[i - 1] == '\n') &&
            (ci_starts_with(rem, "pid|") || ci_starts_with(rem, "nk1|"))) {
            marker_out = std::string(rem.substr(0, 4));
            return true;
        }
        if (i + 11 <= n && (i == 0 || !is_d(text[i - 1])) && (i + 11 == n || !is_d(text[i + 11])) &&
            is_d(text[i]) && is_d(text[i + 1]) && is_d(text[i + 2]) && text[i + 3] == '-' &&
            is_d(text[i + 4]) && is_d(text[i + 5]) && text[i + 6] == '-' &&
            is_d(text[i + 7]) && is_d(text[i + 8]) && is_d(text[i + 9]) && is_d(text[i + 10])) {
            marker_out = "SSN";
            return true;
        }
        if (i + 14 <= n && (i == 0 || !is_d(text[i - 1])) && (i + 14 == n || !is_d(text[i + 14])) &&
            text[i + 6] == '-' && is_d(text[i]) && is_d(text[i + 1]) && is_d(text[i + 2]) &&
            is_d(text[i + 3]) && is_d(text[i + 4]) && is_d(text[i + 5]) && is_d(text[i + 7]) &&
            is_d(text[i + 8]) && is_d(text[i + 9]) && is_d(text[i + 10]) && is_d(text[i + 11]) &&
            is_d(text[i + 12]) && is_d(text[i + 13])) {
            marker_out = "RRN";
            return true;
        }
        if (i + 13 <= n && (i == 0 || !is_al(text[i - 1])) && (i + 13 == n || !is_al(text[i + 13]))) {
            bool all_d = true;
            for (std::size_t k = 0; k < 13; ++k) {
                if (!is_d(text[i + k])) { all_d = false; break; }
            }
            if (all_d) {
                const int mm = (text[i + 2] - '0') * 10 + (text[i + 3] - '0');
                const int dd = (text[i + 4] - '0') * 10 + (text[i + 5] - '0');
                const char g = text[i + 6];
                if (mm >= 1 && mm <= 12 && dd >= 1 && dd <= 31 && g >= '1' && g <= '4') {
                    marker_out = "RRN-13";
                    return true;
                }
            }
        }
    }
    if ((contains_ci_substr(text, "\"resourcetype\"") && contains_ci_substr(text, "\"patient\"")) ||
        contains_ci_substr(text, "\"birthdate\"")) {
        marker_out = "FHIR-Patient";
        return true;
    }
    return false;
}

std::optional<std::string> read_secret_key_file(const std::string& path) {
    auto content = salus::cli::read_file(path);
    if (!content) return std::nullopt;
    while (!content->empty() && (content->back() == '\n' || content->back() == '\r')) {
        content->pop_back();
    }
    return content;
}

void scrub_argv_secret(char* arg) {
    if (!arg) return;
    volatile char* p = arg;
    while (*p) *p++ = '\0';
}
} // namespace

namespace sbom_detail {

salus::mir::BuildBackendOptions resolve_backend_options(const std::string& raw_arg,
                                                        const std::string& cli_backend,
                                                        const std::string& cli_kcenon_prefix,
                                                        const std::string& cli_kcenon_adapters) {
    salus::mir::BuildBackendOptions opts;
    if (!cli_backend.empty()) opts.backend = cli_backend;
    if (!cli_kcenon_prefix.empty()) opts.kcenon_prefix = cli_kcenon_prefix;
    if (!cli_kcenon_adapters.empty()) opts.kcenon_adapters = split_csv_tokens(cli_kcenon_adapters);
    if (salus::project::is_manifest(raw_arg)) {
        const auto manifest = salus::project::load(raw_arg);
        if (cli_backend.empty() && manifest.runtime_backend) {
            opts.backend = *manifest.runtime_backend;
        }
        if (opts.kcenon_adapters.empty() && manifest.kcenon_adapters) {
            opts.kcenon_adapters = split_csv_tokens(*manifest.kcenon_adapters);
        }
    }
    return opts;
}


std::string compute_mir_digest(const salus::mir::Module& mod) {
    std::string acc = "salus.mir.v2\n";
    auto put_u64 = [&](std::uint64_t v) { acc += std::to_string(v) + ";"; };
    auto put_i64 = [&](std::int64_t v) { acc += std::to_string(v) + ";"; };
    auto put_str = [&](std::string_view s) {
        acc += std::to_string(s.size()) + ":" + std::string(s) + ";";
    };
    auto put_pos = [&](const salus::Position& p) {
        put_u64(p.file);
        put_i64(p.line);
        put_i64(p.column);
    };
    auto put_type = [&](const salus::mir::Type& t) {
        put_i64(static_cast<int>(t.kind));
        put_u64(t.shape);
    };
    put_u64(mod.entry);
    put_u64(mod.live_io ? 1 : 0);
    put_u64(mod.tasks ? 1 : 0);
    put_u64(mod.result_main ? 1 : 0);
    acc += "|arr:" + std::to_string(mod.arrays.size()) + "\n";
    for (const auto& a : mod.arrays) {
        put_type(a.element);
        put_i64(a.length);
    }
    acc += "|str:" + std::to_string(mod.structures.size()) + "\n";
    for (const auto& s : mod.structures) {
        put_u64(s.fields.size());
        for (const auto& f : s.fields) put_type(f);
        put_u64(s.destructor);
        put_u64(s.variants.size());
        for (const auto& v : s.variants) {
            put_u64(v.size());
            for (const auto& f : v) put_type(f);
        }
        put_u64(s.vector_element ? 1 : 0);
        if (s.vector_element) put_type(*s.vector_element);
    }
    acc += "|ps:" + std::to_string(mod.point_spaces.size()) + "\n";
    for (const auto& ps : mod.point_spaces) put_str(ps);
    acc += "|inf:" + std::to_string(mod.inferred_results.size()) + "\n";
    for (const auto& [k, v] : mod.inferred_results) {
        put_u64(k.first);
        put_str(k.second);
        put_str(v);
    }
    acc += "|eff:" + std::to_string(mod.effectful_functions.size()) + "\n";
    for (const auto& [file_id, fn_name] : mod.effectful_functions) {
        put_u64(file_id);
        put_str(fn_name);
    }
    acc += "|ext:" + std::to_string(mod.externs.size()) + "\n";
    for (const auto& ext : mod.externs) {
        put_str(ext.name);
        put_u64(ext.params.size());
        for (const auto& p : ext.params) put_type(p);
        put_type(ext.result);
    }
    acc += "|fns:" + std::to_string(mod.functions.size()) + "\n";
    for (const auto& mfn : mod.functions) {
        acc += "fn:";
        put_str(mfn.name);
        put_pos(mfn.pos);
        put_type(mfn.result);
        put_u64(mfn.parameters);
        put_u64(mfn.slots.size());
        for (const auto& s : mfn.slots) put_type(s);
        put_u64(mfn.owners.size());
        for (const auto o : mfn.owners) put_u64(o);
        put_u64(mfn.protected_result);
        put_u64(mfn.block_local ? 1 : 0);
        put_u64(mfn.method_specialization ? 1 : 0);
        put_u64(mfn.phi_map_body ? 1 : 0);
        put_u64(mfn.code.size());
        acc += "\n";
        for (const auto& ins : mfn.code) {
            put_i64(static_cast<int>(ins.op));
            put_pos(ins.pos);
            put_u64(ins.dst);
            put_u64(ins.args.size());
            for (const auto a : ins.args) put_u64(a);
            put_str(ins.text);
            put_i64(ins.integer);
            put_u64(ins.i64_scale);
            put_u64(ins.unit_ratio_num);
            put_u64(ins.unit_ratio_den);
            put_u64(std::bit_cast<std::uint32_t>(ins.number32));
            put_u64(std::bit_cast<std::uint64_t>(ins.number));
            put_u64(std::bit_cast<std::uint64_t>(ins.offset));
            put_u64(ins.target);
            put_u64(ins.otherwise);
            put_u64(ins.secondary_target);
            put_u64(ins.format_units.size());
            for (const auto& fu : ins.format_units) put_str(fu);
            put_u64(ins.predicate_call ? 1 : 0);
            put_u64(ins.local_closure_call ? 1 : 0);
            put_u64(ins.direct_repl_call ? 1 : 0);
            acc.push_back('|');
        }
        acc.push_back('\n');
    }
    return salus::replay::source_digest(acc);
}


} // namespace sbom_detail


std::optional<std::string> resolve_kcenon_lock_path(const std::string& raw_arg,
                                                    const std::string& explicit_lock,
                                                    const char* driver,
                                                    bool force_kcenon) {
    if (!explicit_lock.empty()) return explicit_lock;
    bool use_kcenon = force_kcenon;
    if (!use_kcenon && salus::project::is_manifest(raw_arg)) {
        const auto manifest = salus::project::load(raw_arg);
        use_kcenon = manifest.runtime_backend && *manifest.runtime_backend == "kcenon";
    }
    if (!use_kcenon) return std::nullopt;
    std::error_code ec;
    const auto local_lock = std::filesystem::path(raw_arg).parent_path() / "kcenon.lock.json";
    if (std::filesystem::is_regular_file(local_lock, ec) && !ec) return local_lock.string();
    const auto compiler_bin = locate_compiler_binary(driver);
    const auto invoked_bin = locate_invoked_binary(driver);
    if (const auto repo_root = locate_repo_root(compiler_bin, locate_proto_root(compiler_bin), invoked_bin)) {
        const auto repo_lock = *repo_root / "runtime" / "adapters" / "kcenon.lock.json";
        if (std::filesystem::is_regular_file(repo_lock, ec) && !ec) return repo_lock.string();
    }
    std::filesystem::path cur = compiler_bin.empty()
        ? std::filesystem::weakly_canonical(std::filesystem::path(driver ? driver : ""), ec).parent_path()
        : compiler_bin.parent_path();
    for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
        const auto cand = cur / "runtime" / "adapters" / "kcenon.lock.json";
        if (std::filesystem::is_regular_file(cand, ec) && !ec) return cand.string();
        const auto parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return std::nullopt;
}

SbomReport collect_sbom_report(const std::string& raw_arg,
                               const std::string& target,
                               const salus::Program& program,
                               const std::vector<salus::modules::File>& files,
                               const std::string& cli_backend,
                               const std::string& kcenon_lock_arg,
                               const char* driver,
                               const std::string& format,
                               bool require_kcenon_lock,
                               const std::vector<std::string>& kcenon_adapters) {
    (void)program;
    std::vector<salus::project::LockedPackage> locked;
    const auto lock_path = std::filesystem::path(raw_arg).parent_path() / "salus.lock";
    std::error_code ec;
    if (std::filesystem::exists(lock_path, ec) && !ec) {
        locked = salus::project::verify_lockfile(lock_path.string());
    }

    std::vector<std::string> effective_raw_adapters = kcenon_adapters;
    bool manifest_forces_kcenon = false;
    if (cli_backend != "standalone" && salus::project::is_manifest(raw_arg)) {
        const auto manifest = salus::project::load(raw_arg);
        manifest_forces_kcenon = manifest.runtime_backend && *manifest.runtime_backend == "kcenon";
        const bool manifest_uses_kcenon =
            cli_backend == "kcenon" || !kcenon_lock_arg.empty() || manifest_forces_kcenon;
        if (effective_raw_adapters.empty() && manifest_uses_kcenon && manifest.kcenon_adapters) {
            effective_raw_adapters.push_back(*manifest.kcenon_adapters);
        }
    }
    const std::vector<std::string> active_adapters = expand_sbom_kcenon_adapters(effective_raw_adapters);
    const bool filter_kcenon_adapters = !active_adapters.empty();
    std::set<std::string> selected_adapter_set(active_adapters.begin(), active_adapters.end());

    const bool force_kcenon =
        (cli_backend == "kcenon") || manifest_forces_kcenon || (cli_backend.empty() && filter_kcenon_adapters);
    std::vector<salus::project::LockedKcenonRepo> kcenon_soup;
    std::vector<salus::project::LockedTransitiveSoup> kcenon_transitive;
    if (cli_backend != "standalone") {
        if (const auto kl = resolve_kcenon_lock_path(raw_arg, kcenon_lock_arg, driver, force_kcenon)) {
            kcenon_soup = salus::project::read_kcenon_lock(*kl);
            kcenon_transitive = salus::project::read_kcenon_transitive_soup(*kl);
        } else if (force_kcenon && require_kcenon_lock) {
            throw std::runtime_error("kcenon runtime backend requires a valid kcenon.lock.json (pass --kcenon-lock FILE)");
        }
    }

    const bool kcenon_active = !kcenon_soup.empty() || force_kcenon;
    std::set<std::string> effective_adapter_set;
    if (filter_kcenon_adapters) {
        effective_adapter_set = selected_adapter_set;
    } else if (kcenon_active) {
        for (const char* name : {"pool", "container", "observability", "database", "network", "pacs"}) {
            effective_adapter_set.insert(name);
        }
    }

    std::set<std::string> selected_kcenon_repos;
    bool selected_simdutf = false;
    if (kcenon_active && !kcenon_soup.empty()) {
        selected_kcenon_repos.insert("common_system");
        if (effective_adapter_set.contains("pool")) {
            selected_kcenon_repos.insert("thread_system");
            selected_simdutf = true;
        }
        if (effective_adapter_set.contains("container")) {
            selected_kcenon_repos.insert("container_system");
        }
        if (effective_adapter_set.contains("observability")) {
            selected_kcenon_repos.insert("logger_system");
            selected_kcenon_repos.insert("monitoring_system");
            selected_kcenon_repos.insert("thread_system");
            selected_simdutf = true;
        }
        if (effective_adapter_set.contains("database")) {
            selected_kcenon_repos.insert("database_system");
        }
        if (effective_adapter_set.contains("network")) {
            selected_kcenon_repos.insert("network_system");
        }
        if (effective_adapter_set.contains("pacs")) {
            selected_kcenon_repos.insert("pacs_system");
            selected_kcenon_repos.insert("pacs_bridge");
            selected_kcenon_repos.insert("container_system");
            selected_kcenon_repos.insert("thread_system");
            selected_kcenon_repos.insert("network_system");
            selected_simdutf = true;
        }
        std::set<std::string> available_kcenon_repos;
        for (const auto& k : kcenon_soup) available_kcenon_repos.insert(k.name);
        for (const auto& req_repo : selected_kcenon_repos) {
            if (!available_kcenon_repos.contains(req_repo)) {
                throw std::runtime_error(
                    "kcenon lockfile is missing required repository '" + req_repo + "' for selected adapters");
            }
        }
        std::vector<salus::project::LockedKcenonRepo> filtered_soup;
        for (const auto& k : kcenon_soup) {
            if (selected_kcenon_repos.contains(k.name)) filtered_soup.push_back(k);
        }
        kcenon_soup = std::move(filtered_soup);

        std::set<std::string> selected_transitive_names;
        if (selected_simdutf) selected_transitive_names.insert("simdutf");
        std::vector<salus::project::LockedTransitiveSoup> filtered_trans;
        for (const auto& t : kcenon_transitive) {
            if (selected_transitive_names.contains(t.name)) filtered_trans.push_back(t);
        }
        kcenon_transitive = std::move(filtered_trans);
    }

    const auto compiler_bin = locate_compiler_binary(driver);
    const auto invoked_bin = locate_invoked_binary(driver);
    const auto proto_root = locate_proto_root(compiler_bin);
    const auto repo_root = locate_repo_root(compiler_bin, proto_root, invoked_bin);
    const auto rt_archive = resolve_runtime_archive(compiler_bin, proto_root, invoked_bin);

    struct SbomComponent {
        std::string bom_ref;
        std::string type;
        std::string name;
        std::string version;
        std::string purl;
        std::string scope;
        std::string license;
        std::string sha256;
        std::string sha1;
        std::string component_class;
        std::string support_status;
        std::string eol_date;
        std::string hash_status;
    };

    std::vector<SbomComponent> components;
    std::set<std::string> used_names;
    auto unique_name = [&](std::string base, std::string_view disambig) {
        if (used_names.insert(base).second) return base;
        const std::string suff = disambig.empty() ? std::to_string(components.size()) : std::string(disambig.substr(0, std::min<std::size_t>(8, disambig.size())));
        std::string cand = base + "#" + suff;
        std::size_t counter = 1;
        while (!used_names.insert(cand).second) {
            cand = base + "#" + suff + "-" + std::to_string(++counter);
        }
        return cand;
    };

    const auto canon_target = weakly_canonical_fallback(std::filesystem::path(target));
    const auto project_root = canon_target.parent_path();
    std::optional<std::filesystem::path> canon_stdlib_dir;
    std::optional<std::filesystem::path> canon_repo_root;
    if (repo_root) {
        canon_repo_root = weakly_canonical_fallback(*repo_root);
        canon_stdlib_dir = weakly_canonical_fallback(*repo_root / "stdlib");
    }
    auto is_within = [](const std::filesystem::path& child, const std::filesystem::path& parent) {
        const auto rel = child.lexically_relative(parent);
        return !rel.empty() && rel != "." && *rel.begin() != ".." && !rel.is_absolute();
    };

    bool uses_framing = false;
    bool uses_observability = false;
    bool uses_sqlite = false;
    bool uses_openssl = false;
    bool uses_icu = false;
    for (const auto& f : files) {
        std::string norm_p = f.path;
        std::replace(norm_p.begin(), norm_p.end(), '\\', '/');
        if (norm_p.ends_with("/salus/framing.sal") || norm_p == "salus/framing.sal") uses_framing = true;
        if (norm_p.ends_with("/salus/log.sal") || norm_p == "salus/log.sal" ||
            norm_p.ends_with("/salus/audit.sal") || norm_p == "salus/audit.sal") uses_observability = true;
        if (norm_p.ends_with("/salus/db.sal") || norm_p == "salus/db.sal") uses_sqlite = true;
        if (norm_p.ends_with("/salus/http.sal") || norm_p == "salus/http.sal" ||
            norm_p.ends_with("/salus/tls.sal") || norm_p == "salus/tls.sal") uses_openssl = true;
        if (norm_p.ends_with("/salus/dicom.sal") || norm_p == "salus/dicom.sal") uses_icu = true;

        const auto canon_f = weakly_canonical_fallback(std::filesystem::path(f.path));
        std::string comp_name;
        if (canon_stdlib_dir && canon_repo_root && is_within(canon_f, *canon_stdlib_dir)) {
            comp_name = canon_f.lexically_relative(*canon_repo_root).generic_string();
        } else if (!project_root.empty() && is_within(canon_f, project_root)) {
            comp_name = canon_f.lexically_relative(project_root).generic_string();
        } else if (canon_repo_root && is_within(canon_f, *canon_repo_root)) {
            comp_name = canon_f.lexically_relative(*canon_repo_root).generic_string();
        } else {
            comp_name = canon_f.generic_string();
        }
        const std::string src_sha = salus::replay::source_digest(f.text);
        comp_name = unique_name(std::move(comp_name), src_sha);
        components.push_back({comp_name, "library", comp_name, "", "", "required", "", src_sha, "", "", "", "", ""});
    }

    const std::string salus_ver(salus::kSalusVersion);
    const std::string salus_support =
        salus_ver.find('-') != std::string::npos ? "pre-release" : "active";
    const auto compiler_sha = digest_single_file_exact(compiler_bin);
    components.push_back({
        unique_name("salus", compiler_sha.value_or("")),
        "application",
        "salus",
        salus_ver,
        "pkg:generic/salus@" + salus_ver,
        "required",
        "Apache-2.0 WITH LLVM-exception",
        compiler_sha.value_or(""),
        "",
        "toolchain",
        salus_support,
        "unknown",
        compiler_sha ? "" : "unavailable",
    });

    const std::string mono_sha = (proto_root
        ? digest_files_concat_exact({*proto_root / "third_party" / "monocypher" / "monocypher.c",
                                     *proto_root / "third_party" / "monocypher" / "monocypher.h"})
        : std::nullopt).value_or(std::string(kVendoredMonocypherSha256));
    const std::string pico_sha = (proto_root
        ? digest_files_concat_exact({*proto_root / "third_party" / "picosha2.h"})
        : std::nullopt).value_or(std::string(kVendoredPicoSha2Sha256));
    const auto rt_sha = digest_single_file_exact(rt_archive);

    components.push_back({
        unique_name("monocypher", mono_sha),
        "library",
        "monocypher",
        "4.0.3",
        "pkg:generic/monocypher@4.0.3",
        "required",
        "BSD-2-Clause OR CC0-1.0",
        mono_sha,
        "",
        "soup",
        "unknown",
        "unknown",
        "",
    });
    components.push_back({
        unique_name("picosha2", pico_sha),
        "library",
        "picosha2",
        "1.0.1",
        "pkg:generic/picosha2@1.0.1",
        "required",
        "MIT",
        pico_sha,
        "",
        "soup",
        "unmaintained",
        "unknown",
        "",
    });
    components.push_back({
        unique_name("libsalus_rt", rt_sha.value_or("")),
        "library",
        "libsalus_rt",
        salus_ver,
        "pkg:generic/libsalus_rt@" + salus_ver,
        "required",
        "Apache-2.0 WITH LLVM-exception",
        rt_sha.value_or(""),
        "",
        "runtime",
        salus_support,
        "unknown",
        rt_sha ? "" : "unavailable-relocated",
    });
    components.push_back({
        unique_name("host-clang-llvm", ""),
        "application",
        "host-clang-llvm",
        "host-provided",
        "",
        "required",
        "Apache-2.0 WITH LLVM-exception",
        "",
        "",
        "host-toolchain",
        "host-managed",
        "unknown",
        "host-dynamic-library",
    });
    components.push_back({
        unique_name("host-libc-libcxx", ""),
        "library",
        "host-libc-libcxx",
        "host-provided",
        "",
        "required",
        "NOASSERTION",
        "",
        "",
        "host-runtime",
        "host-managed",
        "unknown",
        "host-dynamic-library",
    });

    {
        auto maybe_add_shim = [&](bool active, std::string_view shim_file, std::string_view purl_name) {
            if (!active) return;
            const std::string comp_name = "stdlib/salus/" + std::string(shim_file);
            const auto shim_sha = repo_root
                ? digest_single_file_exact(*repo_root / "stdlib" / "salus" / shim_file)
                : std::nullopt;
            components.push_back({
                unique_name(comp_name, shim_sha.value_or("")),
                "library",
                comp_name,
                salus_ver,
                "pkg:generic/" + std::string(purl_name) + "@" + salus_ver,
                "required",
                "Apache-2.0 WITH LLVM-exception",
                shim_sha.value_or(""),
                "",
                "runtime-shim",
                salus_support,
                "unknown",
                shim_sha ? "" : "unavailable-relocated",
            });
        };
        maybe_add_shim(uses_framing && !(kcenon_active && effective_adapter_set.contains("container")),
                       "framing_shim.c", "salus-framing-shim");
        maybe_add_shim(uses_observability && !(kcenon_active && effective_adapter_set.contains("observability")),
                       "observability_shim.c", "salus-observability-shim");
        maybe_add_shim(uses_sqlite && !(kcenon_active && effective_adapter_set.contains("database")),
                       "sqlite_shim.c", "salus-sqlite-shim");
        maybe_add_shim(uses_openssl && !(kcenon_active && effective_adapter_set.contains("network")),
                       "tls_http_shim.c", "salus-tls-http-shim");
        maybe_add_shim(uses_icu && !(kcenon_active && effective_adapter_set.contains("pacs")),
                       "pacs_bridge_shim.c", "salus-pacs-bridge-shim");
    }

    if (uses_sqlite || (kcenon_active && effective_adapter_set.contains("database"))) {
        components.push_back({
            unique_name("sqlite3", ""),
            "library",
            "sqlite3",
            "system",
            "",
            "optional",
            "blessing",
            "",
            "",
            "soup",
            "host-managed",
            "unknown",
            "host-dynamic-library",
        });
    }
    if (uses_openssl || uses_icu ||
        (kcenon_active && (effective_adapter_set.contains("observability") ||
                           effective_adapter_set.contains("network") ||
                           effective_adapter_set.contains("pacs")))) {
        components.push_back({
            unique_name("openssl", ""),
            "library",
            "openssl",
            "3.x",
            "",
            "optional",
            "Apache-2.0",
            "",
            "",
            "soup",
            "host-managed",
            "unknown",
            "host-dynamic-library",
        });
    }
    if (kcenon_active && effective_adapter_set.contains("pacs")) {
        components.push_back({
            unique_name("icu4c", ""),
            "library",
            "icu4c",
            "system",
            "",
            "optional",
            "Unicode-3.0",
            "",
            "",
            "soup",
            "host-managed",
            "unknown",
            "host-dynamic-library",
        });
    }

    for (const auto& p : locked) {
        const std::string cname = unique_name(p.name, p.digest);
        components.push_back({
            cname,
            "library",
            cname,
            "",
            "",
            "required",
            "NOASSERTION",
            p.digest,
            "",
            "soup",
            "unknown",
            "unknown",
            "",
        });
    }

    bool has_thread_system = false;
    for (const auto& k : kcenon_soup) {
        if (k.name == "thread_system") has_thread_system = true;
        const std::string cname = unique_name("kcenon/" + k.name, k.commit_sha);
        components.push_back({
            cname,
            "library",
            cname,
            k.commit_sha,
            "pkg:github/kcenon/" + k.name + "@" + k.commit_sha,
            "required",
            k.license.empty() ? "NOASSERTION" : k.license,
            k.tree_sha256,
            k.commit_sha,
            "soup",
            "unknown",
            "unknown",
            "",
        });
    }
    for (const auto& t : kcenon_transitive) {
        const std::string ver = !t.version.empty() ? t.version : t.commit_sha;
        std::string purl;
        if (t.repo.starts_with("https://github.com/")) {
            std::string slug = t.repo.substr(19);
            if (slug.ends_with(".git")) slug.resize(slug.size() - 4);
            purl = "pkg:github/" + slug + "@" + t.commit_sha;
        }
        const std::string cname = unique_name(t.name, t.commit_sha);
        components.push_back({
            cname,
            "library",
            cname,
            ver,
            purl,
            "required",
            t.license.empty() ? "NOASSERTION" : t.license,
            t.tree_sha256,
            t.commit_sha,
            "soup",
            "unknown",
            "unknown",
            "",
        });
    }
    if (has_thread_system && kcenon_transitive.empty() && !used_names.contains("simdutf")) {
        components.push_back({
            unique_name("simdutf", ""),
            "library",
            "simdutf",
            "5.2.5+",
            "pkg:github/simdutf/simdutf@v5.2.5",
            "optional",
            "Apache-2.0 OR MIT",
            "",
            "",
            "soup",
            "unknown",
            "unknown",
            "",
        });
    }

    SbomReport out;
    out.format = format;
    out.components.reserve(components.size());
    for (const auto& c : components) {
        out.components.push_back({c.name, c.version, c.type, c.scope, c.license, c.sha256, c.component_class});
    }

    const std::string doc_name = std::filesystem::path(raw_arg).filename().string();
    if (format == "spdx") {
        auto make_spdx_id = [](std::size_t idx, std::string_view name) {
            std::string id = "SPDXRef-Pkg-" + std::to_string(idx) + "-";
            for (unsigned char ch : name) {
                const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                                (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
                id.push_back(ok ? static_cast<char>(ch) : '-');
            }
            return id;
        };
        std::string ns_slug;
        for (unsigned char ch : doc_name) {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                            (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_';
            ns_slug.push_back(ok ? static_cast<char>(ch) : '-');
        }
        const std::string effective_backend = kcenon_active ? "kcenon" : "standalone";
        std::string ns_material = salus::modules::digest(files) + "|" + effective_backend;
        for (const auto& a : effective_adapter_set) {
            ns_material += "|" + a;
        }
        for (const auto& c : components) {
            const std::string lic = c.license.empty() ? "NOASSERTION" : c.license;
            ns_material += "|" + c.name + ":" + c.version + ":" + lic + ":" + c.sha256 + ":" + c.sha1;
        }
        const std::string doc_digest = salus::replay::source_digest(ns_material);
        const std::string doc_ns = "https://salus-lang.org/spdx/" + ns_slug + "-" + doc_digest.substr(0, 16);
        out.serial_number = doc_ns;
        std::vector<std::string> spdx_ids;
        spdx_ids.reserve(components.size());

        std::ostringstream spdx;
        spdx << "{\"spdxVersion\":\"SPDX-2.3\",\"dataLicense\":\"CC0-1.0\","
             << "\"SPDXID\":\"SPDXRef-DOCUMENT\",\"name\":" << json_escape(doc_name)
             << ",\"documentNamespace\":" << json_escape(doc_ns)
             << ",\"creationInfo\":{\"created\":\"1970-01-01T00:00:00Z\",\"creators\":[\"Tool: salus-"
             << salus::kSalusVersion << "\"]}"
             << ",\"packages\":[";
        for (std::size_t ci = 0; ci < components.size(); ++ci) {
            const auto& c = components[ci];
            const std::string spdx_id = make_spdx_id(ci + 1, c.name);
            spdx_ids.push_back(spdx_id);
            if (ci) spdx << ',';
            spdx << "{\"name\":" << json_escape(c.name)
                 << ",\"SPDXID\":" << json_escape(spdx_id);
            if (!c.version.empty()) spdx << ",\"versionInfo\":" << json_escape(c.version);
            const std::string lic = c.license.empty() ? "NOASSERTION" : c.license;
            spdx << ",\"downloadLocation\":\"NOASSERTION\""
                 << ",\"filesAnalyzed\":false"
                 << ",\"licenseConcluded\":" << json_escape(lic)
                 << ",\"licenseDeclared\":" << json_escape(lic);
            if (!c.sha256.empty() || !c.sha1.empty()) {
                spdx << ",\"checksums\":[";
                bool need_comma = false;
                if (!c.sha256.empty()) {
                    spdx << "{\"algorithm\":\"SHA256\",\"checksumValue\":" << json_escape(c.sha256) << '}';
                    need_comma = true;
                }
                if (!c.sha1.empty()) {
                    if (need_comma) spdx << ',';
                    spdx << "{\"algorithm\":\"SHA1\",\"checksumValue\":" << json_escape(c.sha1) << '}';
                }
                spdx << ']';
            }
            if (!c.purl.empty()) {
                spdx << ",\"externalRefs\":[{\"referenceCategory\":\"PACKAGE-MANAGER\","
                     << "\"referenceType\":\"purl\",\"referenceLocator\":" << json_escape(c.purl) << "}]";
            }
            if (!c.component_class.empty() || !c.support_status.empty() || !c.eol_date.empty() || !c.hash_status.empty()) {
                std::string comment;
                auto add_kv = [&](std::string_view k, std::string_view v) {
                    if (v.empty()) return;
                    if (!comment.empty()) comment += "; ";
                    comment += std::string(k) + "=" + std::string(v);
                };
                add_kv("salus:component_class", c.component_class);
                add_kv("salus:support_status", c.support_status);
                add_kv("salus:eol_date", c.eol_date);
                add_kv("salus:hash_status", c.hash_status);
                spdx << ",\"comment\":" << json_escape(comment);
            }
            spdx << '}';
        }
        spdx << "],\"relationships\":[";
        for (std::size_t ri = 0; ri < spdx_ids.size(); ++ri) {
            if (ri) spdx << ',';
            spdx << "{\"spdxElementId\":\"SPDXRef-DOCUMENT\",\"relationshipType\":\"DESCRIBES\","
                 << "\"relatedSpdxElement\":" << json_escape(spdx_ids[ri]) << '}';
        }
        spdx << "]}\n";
        out.json = std::move(spdx).str();
        return out;
    }

    auto emit_licenses = [](std::ostream& os, std::string_view lic) {
        if (lic.empty()) return;
        if (lic == "NOASSERTION") {
            os << ",\"licenses\":[{\"license\":{\"name\":\"NOASSERTION\"}}]";
            return;
        }
        const bool is_expr = lic.find(" WITH ") != std::string_view::npos
            || lic.find(" OR ") != std::string_view::npos
            || lic.find(" AND ") != std::string_view::npos;
        if (is_expr) {
            os << ",\"licenses\":[{\"expression\":" << json_escape(std::string(lic)) << "}]";
        } else {
            os << ",\"licenses\":[{\"license\":{\"id\":" << json_escape(std::string(lic)) << "}}]";
        }
    };
    auto emit_soup_props = [](std::ostream& os, std::string_view cls, std::string_view status,
                              std::string_view eol, std::string_view hash_status) {
        if (cls.empty() && status.empty() && eol.empty() && hash_status.empty()) return;
        os << ",\"properties\":[";
        bool need_comma = false;
        auto put_prop = [&](std::string_view k, std::string_view v) {
            if (v.empty()) return;
            if (need_comma) os << ',';
            need_comma = true;
            os << "{\"name\":" << json_escape(k) << ",\"value\":" << json_escape(v) << '}';
        };
        put_prop("salus:component_class", cls);
        put_prop("salus:support_status", status);
        put_prop("salus:eol_date", eol);
        put_prop("salus:hash_status", hash_status);
        os << ']';
    };
    auto format_deterministic_uuid_v5 = [](std::string_view hex_digest) -> std::string {
        std::string h(32, '0');
        const std::size_t n = std::min<std::size_t>(hex_digest.size(), 32u);
        for (std::size_t idx = 0; idx < n; ++idx) {
            const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(hex_digest[idx])));
            const bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            h[idx] = is_hex ? c : '0';
        }
        h[12] = '5';
        const int vch = h[16];
        const int vval = (vch >= '0' && vch <= '9') ? (vch - '0') : (10 + (vch - 'a'));
        static constexpr char kRfc4122Variant[] = "89ab";
        h[16] = kRfc4122Variant[vval & 0x3];
        return "urn:uuid:" + h.substr(0, 8) + "-" + h.substr(8, 4) + "-" +
               h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20, 12);
    };

    std::ostringstream cdx_body;
    cdx_body << "\"metadata\":{\"component\":{\"type\":\"application\",\"name\":" << json_escape(doc_name) << "}}"
             << ",\"components\":[";
    for (std::size_t ci = 0; ci < components.size(); ++ci) {
        const auto& c = components[ci];
        if (ci) cdx_body << ',';
        cdx_body << "{\"bom-ref\":" << json_escape(c.bom_ref)
                 << ",\"type\":" << json_escape(c.type)
                 << ",\"name\":" << json_escape(c.name);
        if (!c.version.empty()) cdx_body << ",\"version\":" << json_escape(c.version);
        if (!c.purl.empty()) cdx_body << ",\"purl\":" << json_escape(c.purl);
        cdx_body << ",\"scope\":" << json_escape(c.scope);
        emit_licenses(cdx_body, c.license);
        if (!c.sha256.empty() || !c.sha1.empty()) {
            cdx_body << ",\"hashes\":[";
            bool need_comma = false;
            if (!c.sha256.empty()) {
                cdx_body << "{\"alg\":\"SHA-256\",\"content\":" << json_escape(c.sha256) << '}';
                need_comma = true;
            }
            if (!c.sha1.empty()) {
                if (need_comma) cdx_body << ',';
                cdx_body << "{\"alg\":\"SHA-1\",\"content\":" << json_escape(c.sha1) << '}';
            }
            cdx_body << ']';
        }
        emit_soup_props(cdx_body, c.component_class, c.support_status, c.eol_date, c.hash_status);
        cdx_body << '}';
    }
    cdx_body << ']';
    const std::string body_str = cdx_body.str();
    const std::string cdx_digest = salus::replay::source_digest("salus.cyclonedx.1.5:" + doc_name + ":" + body_str);
    const std::string serial_num = format_deterministic_uuid_v5(cdx_digest);
    out.serial_number = serial_num;

    std::ostringstream cdx;
    cdx << "{\"bomFormat\":\"CycloneDX\",\"specVersion\":\"1.5\",\"serialNumber\":"
        << json_escape(serial_num) << ",\"version\":1," << body_str << "}\n";
    out.json = std::move(cdx).str();
    return out;
}

int sbom_command(int argc, char** argv) {
    std::string kcenon_lock_arg;
    std::string format = "cyclonedx";
    std::string cli_backend;
    std::string cli_kcenon_adapters;
    bool has_kcenon_adapters_flag = false;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "--format" && i + 2 < argc) {
            format = argv[i + 1];
            i += 2;
        } else if (flag.starts_with("--format=")) {
            format = std::string(flag.substr(9));
            ++i;
        } else if (flag == "--backend" && cli_backend.empty() && i + 2 < argc) {
            cli_backend = argv[i + 1];
            i += 2;
        } else if (flag.starts_with("--backend=") && cli_backend.empty()) {
            cli_backend = std::string(flag.substr(10));
            ++i;
        } else if (flag == "--kcenon-adapters" && !has_kcenon_adapters_flag && i + 2 < argc) {
            cli_kcenon_adapters = argv[i + 1];
            has_kcenon_adapters_flag = true;
            i += 2;
        } else if (flag.starts_with("--kcenon-adapters=") && !has_kcenon_adapters_flag) {
            cli_kcenon_adapters = std::string(flag.substr(18));
            has_kcenon_adapters_flag = true;
            ++i;
        } else if (flag == "--kcenon-lock" && kcenon_lock_arg.empty() && i + 2 < argc) {
            kcenon_lock_arg = argv[i + 1];
            i += 2;
        } else break;
    }
    if (i != argc - 1) {
        return usage_error("expected sbom [--json] [--format cyclonedx|spdx] [--backend standalone|kcenon] [--kcenon-adapters LIST] [--kcenon-lock FILE] FILE.salproj|FILE.sal");
    }
    if (format != "cyclonedx" && format != "spdx") {
        return usage_error("--format expects cyclonedx or spdx");
    }
    if (!cli_backend.empty() && cli_backend != "standalone" && cli_backend != "kcenon") {
        return usage_error("--backend expects standalone or kcenon");
    }
    if (cli_backend == "standalone" && !kcenon_lock_arg.empty()) {
        return usage_error("--backend standalone cannot be combined with --kcenon-lock");
    }
    if (cli_backend == "standalone" && has_kcenon_adapters_flag) {
        return usage_error("--backend standalone cannot be combined with --kcenon-adapters");
    }
    const std::string raw_arg = argv[i];
    std::vector<std::string> cli_adapter_tokens;
    if (has_kcenon_adapters_flag) {
        cli_adapter_tokens = split_csv_tokens(cli_kcenon_adapters);
        if (cli_adapter_tokens.empty()) {
            return usage_error("--kcenon-adapters expects at least one adapter name");
        }
    }
    const std::string effective_cli_backend =
        (cli_backend.empty() && !cli_adapter_tokens.empty()) ? "kcenon" : cli_backend;
    const std::string target = entry_file(raw_arg);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);

        const SbomReport out = collect_sbom_report(
            raw_arg, target, program, files, effective_cli_backend, kcenon_lock_arg, argv[0], format, true,
            cli_adapter_tokens);
        std::cout << out.json;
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
    } catch (const std::exception& e) {
        return usage_error(e.what());
    }
}

ProvenanceReport collect_provenance_report(const std::string& raw_arg,
                                           const std::string& target,
                                           const std::vector<salus::modules::File>& files,
                                           const salus::mir::Module& mod,
                                           const std::string& bin_bytes,
                                           const salus::mir::BuildBackendOptions& backend,
                                           const std::string& kcenon_lock_arg,
                                           const char* driver,
                                           bool verify_reproducible,
                                           bool release_profile,
                                           bool require_kcenon_lock,
                                           std::string_view display_entry) {
    ProvenanceReport out;
    out.runtime_backend = backend.backend;
    out.entry = display_entry.empty() ? target : std::string(display_entry);
    out.source_digest = salus::modules::digest(files);
    out.binary_digest = salus::replay::source_digest(bin_bytes);
    out.binary_size = bin_bytes.size();

    const auto lock_path = std::filesystem::path(raw_arg).parent_path() / "salus.lock";
    std::error_code ec;
    if (std::filesystem::exists(lock_path, ec) && !ec) {
        if (const auto lb = salus::cli::read_file(lock_path.string()))
            out.lockfile_digest = salus::replay::source_digest(*lb);
    }

    if (backend.backend == "kcenon" || !kcenon_lock_arg.empty()) {
        const auto kl = resolve_kcenon_lock_path(raw_arg, kcenon_lock_arg, driver, true);
        if (!kl) {
            if (require_kcenon_lock) {
                throw std::runtime_error("kcenon provenance requires a valid kcenon.lock.json (pass --kcenon-lock FILE)");
            }
        } else {
            (void)salus::project::read_kcenon_lock(*kl);
            if (const auto klb = salus::cli::read_file(*kl))
                out.kcenon_lock_digest = salus::replay::source_digest(*klb);
        }
    }

    out.mir_digest = compute_mir_digest(mod);
    if (verify_reproducible) {
        out.host_release_comparison = "unavailable";
        try {
            out.host_release_comparison = salus::mir::matches_host_release(mod, target, driver, bin_bytes, backend)
                                              ? "match" : "mismatch";
        } catch (const std::exception&) {
            out.host_release_comparison = "unavailable";
        }
        out.reproducible = (out.host_release_comparison == "match");
        if (out.reproducible) out.profile = "release";
    } else {
        out.host_release_comparison = "skipped";
        out.reproducible = false;
        out.profile = release_profile ? "release" : "debug";
    }

    std::ostringstream os;
    os << "{\"schema\":\"salus.provenance.v1\",\"reproducible\":"
       << (out.reproducible ? "true" : "false")
       << ",\"profile\":" << (out.profile.empty() ? "null" : json_escape(out.profile))
       << ",\"runtime_backend\":" << json_escape(out.runtime_backend)
       << ",\"host_release_comparison\":" << json_escape(out.host_release_comparison)
       << ",\"entry\":" << json_escape(out.entry)
       << ",\"source_digest\":" << json_escape(out.source_digest)
       << ",\"lockfile_digest\":" << (out.lockfile_digest ? json_escape(*out.lockfile_digest) : "null")
       << ",\"mir_digest\":" << json_escape(out.mir_digest);
    if (out.kcenon_lock_digest) {
        os << ",\"kcenon_lock_digest\":" << json_escape(*out.kcenon_lock_digest);
    }
    os << ",\"binary_digest\":" << json_escape(out.binary_digest)
       << ",\"binary_size\":" << out.binary_size << "}\n";
    out.json = std::move(os).str();
    return out;
}

int provenance_command(int argc, char** argv) {
    std::string binary_path;
    std::string kcenon_lock_arg;
    std::string cli_backend;
    std::string cli_kcenon_prefix;
    std::string cli_kcenon_adapters;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "-b" && binary_path.empty() && i + 2 < argc) { binary_path = argv[i + 1]; i += 2; }
        else if (flag == "--backend" && cli_backend.empty() && i + 2 < argc) { cli_backend = argv[i + 1]; i += 2; }
        else if (flag.starts_with("--backend=") && cli_backend.empty()) { cli_backend = std::string(flag.substr(10)); ++i; }
        else if (flag == "--kcenon-prefix" && cli_kcenon_prefix.empty() && i + 2 < argc) { cli_kcenon_prefix = argv[i + 1]; i += 2; }
        else if (flag.starts_with("--kcenon-prefix=") && cli_kcenon_prefix.empty()) { cli_kcenon_prefix = std::string(flag.substr(16)); ++i; }
        else if (flag == "--kcenon-adapters" && cli_kcenon_adapters.empty() && i + 2 < argc) { cli_kcenon_adapters = argv[i + 1]; i += 2; }
        else if (flag.starts_with("--kcenon-adapters=") && cli_kcenon_adapters.empty()) { cli_kcenon_adapters = std::string(flag.substr(18)); ++i; }
        else if (flag == "--kcenon-lock" && kcenon_lock_arg.empty() && i + 2 < argc) { kcenon_lock_arg = argv[i + 1]; i += 2; }
        else break;
    }
    if (binary_path.empty() || i != argc - 1)
        return usage_error("expected provenance -b BINARY [--json] [--backend standalone|kcenon] [--kcenon-prefix DIR] [--kcenon-adapters LIST] [--kcenon-lock FILE] FILE.salproj|FILE.sal");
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
    if (!bin_bytes) return usage_error("cannot read binary '" + binary_path + "'");
    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);

        salus::check(program, true);
        const auto module = salus::cli::lower_linked(program, files, false);
        const ProvenanceReport out = collect_provenance_report(
            raw_arg, target, files, module, *bin_bytes, backend, kcenon_lock_arg, argv[0], true, true, true);
        std::cout << out.json;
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
    } catch (const std::exception& e) {
        return usage_error(e.what());
    }
}

int verify_binary_command(int argc, char** argv) {
    std::string prov_path;
    std::string policy = "fail-closed";
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--provenance" && prov_path.empty() && i + 2 < argc) { prov_path = argv[i + 1]; i += 2; }
        else if (flag == "--policy" && i + 2 < argc) { policy = argv[i + 1]; i += 2; }
        else break;
    }
    if (prov_path.empty() || i != argc - 1)
        return usage_error("expected verify-binary --provenance PROV.json [--policy fail-closed|degraded] BINARY");
    if (policy != "fail-closed" && policy != "degraded")
        return usage_error("--policy expects fail-closed or degraded");
    const std::string bin_path = argv[i];
    const auto prov_text = salus::cli::read_file(prov_path);
    if (!prov_text) return usage_error("cannot read provenance '" + prov_path + "'");
    const auto bin_bytes = salus::cli::read_file(bin_path);
    if (!bin_bytes) return usage_error("cannot read binary '" + bin_path + "'");

    // Validate strict duplicate-free provenance schema, release profile, and rebuild match.
    std::string expected;
    const auto schema = salus::live_io::json_get_string(*prov_text, "schema");
    const auto profile = salus::live_io::json_get_string(*prov_text, "profile");
    const auto reproducible = salus::live_io::json_get_bool(*prov_text, "reproducible");
    const auto comparison = salus::live_io::json_get_string(*prov_text, "host_release_comparison");
    const auto digest = salus::live_io::json_get_string(*prov_text, "binary_digest");
    if (!digest || !salus::replay::is_digest(*digest))
        return usage_error("expected a valid provenance object with one top-level binary_digest string");
    expected = *digest;
    if (!schema || *schema != "salus.provenance.v1")
        return usage_error("provenance missing schema 'salus.provenance.v1'");
    if (!profile || *profile != "release" || !reproducible || !*reproducible ||
        !comparison || *comparison != "match") {
        if (policy == "degraded") {
            std::cout << "{\"status\":\"degraded\",\"policy\":\"degraded\",\"reason\":\"provenance does not confirm a reproducible release build\"}\n";
            return exit_usage;
        }
        std::cerr << bin_path << ":1:1: [E_PROJECT] provenance check failed (fail-closed): requires profile=release, reproducible=true, host_release_comparison=match\n";
        return exit_diagnosed;
    }
    const std::string actual = salus::replay::source_digest(*bin_bytes);

    if (actual == expected) {
        std::cout << "{\"status\":\"verified\",\"policy\":" << json_escape(policy)
                  << ",\"binary_digest\":" << json_escape(actual) << "}\n";
        return exit_ok;
    }
    if (policy == "degraded") {
        std::cout << "{\"status\":\"degraded\",\"policy\":\"degraded\",\"reason\":\"binary digest mismatch\""
                  << ",\"expected\":" << json_escape(expected)
                  << ",\"actual\":" << json_escape(actual) << "}\n";
        return exit_usage;
    }
    std::cerr << bin_path << ":1:1: [E_PROJECT] binary integrity check failed (fail-closed): expected "
              << expected << ", got " << actual << '\n';
    return exit_diagnosed;
}

int seal_command(int argc, char** argv) {
    std::string consent, key_text, key_file, out_path;
    std::string channel = "diag";
    int retention_days = 30;
    std::int64_t now_unix = static_cast<std::int64_t>(std::time(nullptr));
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--consent" && i + 2 < argc) { consent = argv[i + 1]; i += 2; }
        else if (flag == "--key" && i + 2 < argc) {
            key_text = argv[i + 1];
            scrub_argv_secret(argv[i + 1]);
            i += 2;
        } else if (flag == "--key-file" && i + 2 < argc) {
            key_file = argv[i + 1];
            i += 2;
        } else if (flag == "--channel" && i + 2 < argc) { channel = argv[i + 1]; i += 2; }
        else if (flag == "--retention" && i + 2 < argc) {
            const std::string_view num = argv[i + 1];
            const auto [end, ec] = std::from_chars(num.data(), num.data() + num.size(), retention_days);
            if (ec != std::errc{} || end != num.data() + num.size())
                return usage_error("--retention expects an integer number of days");
            if (retention_days <= 0 || retention_days > 90) {
                std::cerr << "salus: [E_SEALED_TTL] --retention must be within 1..=90 days\n";
                return exit_diagnosed;
            }
            i += 2;
        } else if (flag == "--now-unix" && i + 2 < argc) {
            const std::string_view num = argv[i + 1];
            const auto [end, ec] = std::from_chars(num.data(), num.data() + num.size(), now_unix);
            if (ec != std::errc{} || end != num.data() + num.size() || now_unix < 0)
                return usage_error("--now-unix expects a non-negative Unix timestamp");
            i += 2;
        } else if (flag == "-o" && out_path.empty() && i + 2 < argc) { out_path = argv[i + 1]; i += 2; }
        else break;
    }
    if (key_text.empty() && !key_file.empty()) {
        const auto loaded = read_secret_key_file(key_file);
        if (!loaded || loaded->empty()) return usage_error("cannot read key file '" + key_file + "'");
        key_text = *loaded;
    }
    if (key_text.empty()) {
        if (const char* env_key = std::getenv("SALUS_SEAL_KEY"); env_key && *env_key) {
            key_text = env_key;
        }
    }
    if (i != argc - 1 || out_path.empty() || key_text.empty()) {
        if (!key_text.empty()) crypto_wipe(key_text.data(), key_text.size());
        return usage_error("expected seal --consent ID [--retention 1..90] [--channel diag|ops|audit|security] (--key-file FILE | --key KEY | SALUS_SEAL_KEY) -o BUNDLE INPUT");
    }
    if (consent.find_first_not_of(" \t\r\n") == std::string::npos) {
        crypto_wipe(key_text.data(), key_text.size());
        std::cerr << "salus: [E_PROJECT] sealed diagnostics require a non-empty --consent ID\n";
        return exit_diagnosed;
    }
    if (channel != "diag" && channel != "ops" && channel != "audit" && channel != "security") {
        crypto_wipe(key_text.data(), key_text.size());
        return usage_error("--channel expects diag, ops, audit or security");
    }

    const std::string in_path = argv[i];
    auto plain = salus::cli::read_file(in_path);
    if (!plain) {
        crypto_wipe(key_text.data(), key_text.size());
        return usage_error("cannot read input '" + in_path + "'");
    }

    if (channel == "diag" || channel == "ops") {
        std::string marker;
        if (detect_unmasked_phi(*plain, marker)) {
            crypto_wipe(plain->data(), plain->size());
            crypto_wipe(key_text.data(), key_text.size());
            std::cerr << in_path << ":1:1: [E_PHI] unmasked PHI marker '" << marker
                      << "' is forbidden in '" << channel << "' channel\n";
            return exit_diagnosed;
        }
    }

    std::uint8_t salt[16]{};
    std::uint8_t nonce[24]{};
    if (!csprng_fill(salt, sizeof(salt)) || !csprng_fill(nonce, sizeof(nonce))) {
        crypto_wipe(plain->data(), plain->size());
        crypto_wipe(key_text.data(), key_text.size());
        return usage_error("CSPRNG failure while sealing diagnostic bundle");
    }

    std::uint8_t key32[32]{};
    derive_seal_key(key_text, salt, key32);
    crypto_wipe(key_text.data(), key_text.size());

    std::uint8_t tag_key[32]{};
    static constexpr char kTagDomain[] = "salus-seal-tag-v3";
    crypto_blake2b_keyed(tag_key, sizeof(tag_key), key32, sizeof(key32),
                         reinterpret_cast<const std::uint8_t*>(kTagDomain), sizeof(kTagDomain) - 1);
    std::uint8_t seal_tag_raw[32]{};
    crypto_blake2b_keyed(seal_tag_raw, sizeof(seal_tag_raw), tag_key, sizeof(tag_key),
                         reinterpret_cast<const std::uint8_t*>(plain->data()), plain->size());
    const std::string seal_tag = bytes_to_hex(seal_tag_raw, sizeof(seal_tag_raw));
    crypto_wipe(tag_key, sizeof(tag_key));

    const std::int64_t expires_unix = now_unix + static_cast<std::int64_t>(retention_days) * 86400LL;
    const std::string header = "{\"schema\":\"salus.sealed_diag.v3\",\"consent\":" + json_escape(consent) +
                               ",\"retention_days\":" + std::to_string(retention_days) +
                               ",\"channel\":" + json_escape(channel) +
                               ",\"kdf\":{\"alg\":\"argon2id\",\"m_kib\":" + std::to_string(kArgon2BlocksKiB) +
                               ",\"t\":" + std::to_string(kArgon2Passes) +
                               ",\"p\":" + std::to_string(kArgon2Lanes) + "}" +
                               ",\"created_unix\":" + std::to_string(now_unix) +
                               ",\"expires_unix\":" + std::to_string(expires_unix) +
                               ",\"seal_tag\":" + json_escape(seal_tag) + "}";

    std::uint8_t mac[16]{};
    std::string cipher(plain->size(), '\0');
    crypto_aead_lock(reinterpret_cast<std::uint8_t*>(cipher.data()), mac, key32, nonce,
                     reinterpret_cast<const std::uint8_t*>(header.data()), header.size(),
                     reinterpret_cast<const std::uint8_t*>(plain->data()), plain->size());
    crypto_wipe(key32, sizeof(key32));
    crypto_wipe(plain->data(), plain->size());

    const std::uint32_t hlen = static_cast<std::uint32_t>(header.size());
    std::string bundle;
    bundle.reserve(8 + 4 + 16 + 24 + header.size() + 16 + cipher.size());
    bundle.append("SALDIAG3", 8);
    bundle.push_back(static_cast<char>(hlen & 0xffU));
    bundle.push_back(static_cast<char>((hlen >> 8) & 0xffU));
    bundle.push_back(static_cast<char>((hlen >> 16) & 0xffU));
    bundle.push_back(static_cast<char>((hlen >> 24) & 0xffU));
    bundle.append(reinterpret_cast<const char*>(salt), 16);
    bundle.append(reinterpret_cast<const char*>(nonce), 24);
    bundle.append(header);
    bundle.append(reinterpret_cast<const char*>(mac), 16);
    bundle.append(cipher);
    if (!salus::cli::write_file_atomic(out_path, bundle, false, 0600)) {
        return usage_error("cannot write sealed bundle '" + out_path + "' cleanly with 0600 permissions");
    }
    std::cout << header << '\n';
    return exit_ok;
}

int unseal_command(int argc, char** argv) {
    std::string key_text, key_file;
    bool meta_only = false;
    std::int64_t now_unix = static_cast<std::int64_t>(std::time(nullptr));
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--key" && i + 2 < argc) {
            key_text = argv[i + 1];
            scrub_argv_secret(argv[i + 1]);
            i += 2;
        } else if (flag == "--key-file" && i + 2 < argc) {
            key_file = argv[i + 1];
            i += 2;
        } else if (flag == "--now-unix" && i + 2 < argc) {
            const std::string_view num = argv[i + 1];
            const auto [end, ec] = std::from_chars(num.data(), num.data() + num.size(), now_unix);
            if (ec != std::errc{} || end != num.data() + num.size() || now_unix < 0)
                return usage_error("--now-unix expects a non-negative Unix timestamp");
            i += 2;
        } else if (flag == "--meta-only" && !meta_only) { meta_only = true; ++i; }
        else break;
    }
    if (key_text.empty() && !key_file.empty()) {
        const auto loaded = read_secret_key_file(key_file);
        if (!loaded || loaded->empty()) return usage_error("cannot read key file '" + key_file + "'");
        key_text = *loaded;
    }
    if (key_text.empty()) {
        if (const char* env_key = std::getenv("SALUS_SEAL_KEY"); env_key && *env_key) {
            key_text = env_key;
        }
    }
    if (i != argc - 1 || key_text.empty()) {
        if (!key_text.empty()) crypto_wipe(key_text.data(), key_text.size());
        return usage_error("expected unseal (--key-file FILE | --key KEY | SALUS_SEAL_KEY) [--meta-only] [--now-unix SECS] BUNDLE");
    }
    const std::string path = argv[i];
    const auto raw = salus::cli::read_file(path);
    if (!raw) {
        crypto_wipe(key_text.data(), key_text.size());
        return usage_error("cannot read sealed bundle '" + path + "'");
    }
    if (raw->size() < 8 + 4 + 16 + 24 + 16 || std::string_view(*raw).substr(0, 8) != "SALDIAG3") {
        crypto_wipe(key_text.data(), key_text.size());
        std::cerr << path << ":1:1: [E_PROJECT] invalid sealed diagnostic bundle header\n";
        return exit_diagnosed;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(raw->data());
    const std::uint32_t hlen = static_cast<std::uint32_t>(bytes[8]) |
                               (static_cast<std::uint32_t>(bytes[9]) << 8) |
                               (static_cast<std::uint32_t>(bytes[10]) << 16) |
                               (static_cast<std::uint32_t>(bytes[11]) << 24);
    if (raw->size() < 12ULL + 16ULL + 24ULL + hlen + 16ULL) {
        crypto_wipe(key_text.data(), key_text.size());
        std::cerr << path << ":1:1: [E_PROJECT] truncated sealed diagnostic bundle\n";
        return exit_diagnosed;
    }
    const std::uint8_t* salt = reinterpret_cast<const std::uint8_t*>(raw->data() + 12);
    const std::uint8_t* nonce = salt + 16;
    const std::string_view header(raw->data() + 12 + 16 + 24, hlen);
    const std::uint8_t* mac = reinterpret_cast<const std::uint8_t*>(header.data() + hlen);
    const std::uint8_t* cipher = mac + 16;
    const std::size_t cipher_len = raw->size() - (12 + 16 + 24 + hlen + 16);

    std::uint8_t key32[32]{};
    derive_seal_key(key_text, salt, key32);
    crypto_wipe(key_text.data(), key_text.size());

    std::string plain(cipher_len, '\0');
    const int rc = crypto_aead_unlock(reinterpret_cast<std::uint8_t*>(plain.data()), mac, key32, nonce,
                                      reinterpret_cast<const std::uint8_t*>(header.data()), header.size(),
                                      cipher, cipher_len);
    crypto_wipe(key32, sizeof(key32));
    if (rc != 0) {
        crypto_wipe(plain.data(), plain.size());
        std::cerr << path << ":1:1: [E_PROJECT] sealed diagnostic authentication failed (wrong key or tampered bundle)\n";
        return exit_diagnosed;
    }

    const auto header_schema = salus::live_io::json_get_string(header, "schema");
    const auto kdf_alg = salus::live_io::json_get_string(header, "kdf.alg");
    const auto kdf_mem = salus::live_io::json_get_int(header, "kdf.m_kib");
    const auto kdf_passes = salus::live_io::json_get_int(header, "kdf.t");
    const auto kdf_lanes = salus::live_io::json_get_int(header, "kdf.p");
    if (!header_schema || *header_schema != "salus.sealed_diag.v3" ||
        !kdf_alg || *kdf_alg != "argon2id" ||
        !kdf_mem || *kdf_mem != static_cast<std::int64_t>(kArgon2BlocksKiB) ||
        !kdf_passes || *kdf_passes != static_cast<std::int64_t>(kArgon2Passes) ||
        !kdf_lanes || *kdf_lanes != static_cast<std::int64_t>(kArgon2Lanes)) {
        crypto_wipe(plain.data(), plain.size());
        std::cerr << path << ":1:1: [E_PROJECT] malformed or unsupported sealed diagnostic metadata\n";
        return exit_diagnosed;
    }

    const auto expires_unix = salus::live_io::json_get_int(header, "expires_unix");
    const auto retention = salus::live_io::json_get_int(header, "retention_days");
    if (!expires_unix || !retention || *retention <= 0 || *retention > 90) {
        crypto_wipe(plain.data(), plain.size());
        std::cerr << path << ":1:1: [E_SEALED_TTL] malformed or out-of-policy retention metadata\n";
        return exit_diagnosed;
    }
    if (now_unix > *expires_unix) {
        crypto_wipe(plain.data(), plain.size());
        std::cerr << path << ":1:1: [E_SEALED_EXPIRED] sealed diagnostic retention window expired; bundle must be purged\n";
        return exit_diagnosed;
    }

    if (meta_only) std::cout << header << '\n';
    else std::cout << plain;
    crypto_wipe(plain.data(), plain.size());
    return exit_ok;
}


} // namespace salus::cli_sub
