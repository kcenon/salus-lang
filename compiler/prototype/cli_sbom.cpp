#include "cli_subcommands.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "cli_recording.hpp"
#include "live_io.hpp"
#include "mir.hpp"
#include "modules.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include "syntax.hpp"
#include "third_party/monocypher/monocypher.h"
#include "units.hpp"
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
namespace {
bool uses_host_backend(const std::string& input) {
    if (!salus::project::is_manifest(input)) return true;
    const auto manifest = salus::project::load(input);
    return manifest.runtime_backend.value_or("standalone") == "standalone";
}

std::filesystem::path locate_compiler_binary(const char* driver) {
    std::error_code ec;
    if (driver && *driver) {
        const auto p = std::filesystem::weakly_canonical(std::filesystem::path(driver), ec);
        if (!ec && std::filesystem::is_regular_file(p, ec)) return p;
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

std::string digest_files_concat(const std::vector<std::filesystem::path>& paths, std::string_view fallback_tag) {
    std::string acc;
    bool any = false;
    for (const auto& p : paths) {
        if (const auto bytes = salus::cli::read_file(p.string())) {
            acc.append(p.filename().string());
            acc.push_back('\0');
            acc.append(*bytes);
            acc.push_back('\0');
            any = true;
        }
    }
    return salus::replay::source_digest(any ? std::string_view(acc) : fallback_tag);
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
    constexpr std::uint32_t kBlocks = 1024;
    std::vector<std::uint8_t> work(static_cast<std::size_t>(kBlocks) * 1024u);
    crypto_argon2_config cfg{CRYPTO_ARGON2_I, kBlocks, 3u, 1u};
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

std::optional<std::string> resolve_kcenon_lock_path(const std::string& raw_arg,
                                                    const std::string& explicit_lock,
                                                    const char* driver) {
    if (!explicit_lock.empty()) return explicit_lock;
    if (!salus::project::is_manifest(raw_arg)) return std::nullopt;
    const auto manifest = salus::project::load(raw_arg);
    if (!manifest.runtime_backend || *manifest.runtime_backend != "kcenon") return std::nullopt;
    std::error_code ec;
    const auto local_lock = std::filesystem::path(raw_arg).parent_path() / "kcenon.lock.json";
    if (std::filesystem::is_regular_file(local_lock, ec) && !ec) return local_lock.string();
    std::filesystem::path cur = std::filesystem::weakly_canonical(std::filesystem::path(driver), ec).parent_path();
    for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
        const auto cand = cur / "runtime" / "adapters" / "kcenon.lock.json";
        if (std::filesystem::is_regular_file(cand, ec) && !ec) return cand.string();
        const auto parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return std::nullopt;
}

int sbom_command(int argc, char** argv) {
    std::string kcenon_lock_arg;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "--kcenon-lock" && kcenon_lock_arg.empty() && i + 2 < argc) {
            kcenon_lock_arg = argv[i + 1];
            i += 2;
        } else break;
    }
    if (i != argc - 1) return usage_error("expected sbom [--json] [--kcenon-lock FILE] FILE.salproj|FILE.sal");
    const std::string raw_arg = argv[i];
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

        std::vector<salus::project::LockedPackage> locked;
        const auto lock_path = std::filesystem::path(raw_arg).parent_path() / "salus.lock";
        std::error_code ec;
        if (std::filesystem::exists(lock_path, ec) && !ec) {
            locked = salus::project::verify_lockfile(lock_path.string());
        }

        std::vector<salus::project::LockedKcenonRepo> kcenon_soup;
        if (const auto kl = resolve_kcenon_lock_path(raw_arg, kcenon_lock_arg, argv[0])) {
            kcenon_soup = salus::project::read_kcenon_lock(*kl);
        }

        const auto compiler_bin = locate_compiler_binary(argv[0]);
        const auto proto_root = locate_proto_root(compiler_bin);
        const auto emit_soup_props = [](std::string_view cls, std::string_view status, std::string_view eol) {
            std::cout << ",\"properties\":[{\"name\":\"salus:component_class\",\"value\":" << json_escape(cls)
                      << "},{\"name\":\"salus:support_status\",\"value\":" << json_escape(status)
                      << "},{\"name\":\"salus:eol_date\",\"value\":" << json_escape(eol) << "}]";
        };

        std::cout << "{\"bomFormat\":\"CycloneDX\",\"specVersion\":\"1.5\",\"version\":1,\"components\":[";
        bool first = true;
        bool uses_sqlite = false;
        bool uses_openssl = false;
        bool uses_icu = false;
        for (const auto& f : files) {
            if (!first) std::cout << ',';
            first = false;
            std::string norm_p = f.path;
            std::replace(norm_p.begin(), norm_p.end(), '\\', '/');
            if (norm_p.ends_with("/salus/db.sal") || norm_p == "salus/db.sal") uses_sqlite = true;
            if (norm_p.ends_with("/salus/http.sal") || norm_p == "salus/http.sal" ||
                norm_p.ends_with("/salus/tls.sal") || norm_p == "salus/tls.sal") uses_openssl = true;
            if (norm_p.ends_with("/salus/dicom.sal") || norm_p == "salus/dicom.sal") uses_icu = true;
            std::cout << "{\"type\":\"library\",\"name\":" << json_escape(std::filesystem::path(f.path).filename().string())
                      << ",\"scope\":\"required\",\"hashes\":[{\"alg\":\"SHA-256\",\"content\":"
                      << json_escape(salus::replay::source_digest(f.text)) << "}]}";
        }
        {
            const std::string mono_sha = proto_root
                ? digest_files_concat({*proto_root / "third_party" / "monocypher" / "monocypher.c",
                                       *proto_root / "third_party" / "monocypher" / "monocypher.h"},
                                      "salus-bundled-monocypher-4.0.3")
                : salus::replay::source_digest("salus-bundled-monocypher-4.0.3");
            const std::string pico_sha = proto_root
                ? digest_files_concat({*proto_root / "third_party" / "picosha2.h"},
                                      "salus-bundled-picosha2-1.0.1")
                : salus::replay::source_digest("salus-bundled-picosha2-1.0.1");
            std::string rt_sha = salus::replay::source_digest("salus-runtime-libsalus_rt-0.1.6");
            if (!compiler_bin.empty()) {
                const auto rt_path = compiler_bin.parent_path() / "libsalus_rt.a";
                std::error_code rec;
                if (std::filesystem::is_regular_file(rt_path, rec)) {
                    rt_sha = digest_files_concat({rt_path}, "salus-runtime-libsalus_rt-0.1.6");
                }
            }
            auto emit_licenses = [](std::string_view lic) {
                const bool is_expr = lic.find(" WITH ") != std::string_view::npos
                    || lic.find(" OR ") != std::string_view::npos
                    || lic.find(" AND ") != std::string_view::npos;
                if (is_expr) {
                    std::cout << ",\"licenses\":[{\"expression\":" << json_escape(std::string(lic)) << "}]";
                } else {
                    std::cout << ",\"licenses\":[{\"license\":{\"id\":" << json_escape(std::string(lic)) << "}}]";
                }
            };
            struct BuiltinSoup { const char* name; const char* ver; const char* purl; const char* lic; const std::string* sha; const char* cls; const char* eol; };
            const std::array<BuiltinSoup, 3> builtins{{
                {"monocypher", "4.0.3", "pkg:generic/monocypher@4.0.3", "BSD-2-Clause", &mono_sha, "soup", "2028-12-31"},
                {"picosha2", "1.0.1", "pkg:generic/picosha2@1.0.1", "MIT", &pico_sha, "soup", "2028-12-31"},
                {"libsalus_rt", "0.1.6", "pkg:generic/libsalus_rt@0.1.6", "Apache-2.0 WITH LLVM-exception", &rt_sha, "runtime", "2029-12-31"},
            }};
            for (const auto& b : builtins) {
                std::cout << ",{\"type\":\"library\",\"name\":" << json_escape(b.name)
                          << ",\"version\":" << json_escape(b.ver)
                          << ",\"purl\":" << json_escape(b.purl)
                          << ",\"scope\":\"required\"";
                emit_licenses(b.lic);
                std::cout << ",\"hashes\":[{\"alg\":\"SHA-256\",\"content\":" << json_escape(*b.sha) << "}]";
                emit_soup_props(b.cls, "supported", b.eol);
                std::cout << '}';
            }
        }
        if (uses_sqlite || !kcenon_soup.empty()) {
            std::cout << ",{\"type\":\"library\",\"name\":\"sqlite3\",\"version\":\"system\",\"scope\":\"optional\""
                      << ",\"licenses\":[{\"license\":{\"id\":\"blessing\"}}]";
            emit_soup_props("soup", "supported", "2030-12-31");
            std::cout << '}';
        }
        if (uses_openssl || !kcenon_soup.empty()) {
            std::cout << ",{\"type\":\"library\",\"name\":\"openssl\",\"version\":\"3.x\",\"scope\":\"optional\""
                      << ",\"licenses\":[{\"license\":{\"id\":\"Apache-2.0\"}}]";
            emit_soup_props("soup", "supported", "2029-09-07");
            std::cout << '}';
        }
        if (uses_icu && !kcenon_soup.empty()) {
            std::cout << ",{\"type\":\"library\",\"name\":\"icu4c\",\"version\":\"system\",\"scope\":\"optional\""
                      << ",\"licenses\":[{\"license\":{\"id\":\"Unicode-3.0\"}}]";
            emit_soup_props("soup", "supported", "2028-12-31");
            std::cout << '}';
        }
        for (const auto& p : locked) {
            std::cout << ",{\"type\":\"library\",\"name\":" << json_escape(p.name)
                      << ",\"scope\":\"required\",\"licenses\":[{\"license\":{\"id\":\"NOASSERTION\"}}]"
                      << ",\"hashes\":[{\"alg\":\"SHA-256\",\"content\":" << json_escape(p.digest) << "}]";
            emit_soup_props("soup", "supported", "2028-12-31");
            std::cout << '}';
        }
        for (const auto& k : kcenon_soup) {
            std::cout << ",{\"type\":\"library\",\"name\":" << json_escape("kcenon/" + k.name)
                      << ",\"version\":" << json_escape(k.commit_sha)
                      << ",\"purl\":" << json_escape("pkg:github/kcenon/" + k.name + "@" + k.commit_sha)
                      << ",\"scope\":\"required\",\"licenses\":[{\"expression\":\"Apache-2.0 WITH LLVM-exception\"}]"
                      << ",\"hashes\":[";
            if (!k.tree_sha256.empty()) {
                std::cout << "{\"alg\":\"SHA-256\",\"content\":" << json_escape(k.tree_sha256) << "},";
            }
            std::cout << "{\"alg\":\"SHA-1\",\"content\":" << json_escape(k.commit_sha) << "}]";
            emit_soup_props("soup", "supported", "2028-12-31");
            std::cout << '}';
        }
        std::cout << "]}\n";
        return exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

int provenance_command(int argc, char** argv) {
    std::string binary_path;
    std::string kcenon_lock_arg;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "-b" && binary_path.empty() && i + 2 < argc) { binary_path = argv[i + 1]; i += 2; }
        else if (flag == "--kcenon-lock" && kcenon_lock_arg.empty() && i + 2 < argc) { kcenon_lock_arg = argv[i + 1]; i += 2; }
        else break;
    }
    if (binary_path.empty() || i != argc - 1)
        return usage_error("expected provenance -b BINARY [--json] [--kcenon-lock FILE] FILE.salproj|FILE.sal");
    const std::string raw_arg = argv[i];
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

        const std::string src_digest = salus::modules::digest(files);
        const std::string bin_digest = salus::replay::source_digest(*bin_bytes);
        std::optional<std::string> lock_digest;
        const auto lock_path = std::filesystem::path(raw_arg).parent_path() / "salus.lock";
        std::error_code ec;
        if (std::filesystem::exists(lock_path, ec) && !ec) {
            if (const auto lb = salus::cli::read_file(lock_path.string()))
                lock_digest = salus::replay::source_digest(*lb);
        }

        std::optional<std::string> kcenon_lock_digest;
        if (const auto kl = resolve_kcenon_lock_path(raw_arg, kcenon_lock_arg, argv[0])) {
            (void)salus::project::read_kcenon_lock(*kl);
            if (const auto klb = salus::cli::read_file(*kl))
                kcenon_lock_digest = salus::replay::source_digest(*klb);
        }

        // 다른 백엔드의 출처도 읽을 수 있지만 재빌드 성공으로 표시하지 않는다.
        std::string comparison = "unsupported-backend";
        std::optional<std::string> mir_digest;
        if (kcenon_lock_arg.empty() && uses_host_backend(raw_arg)) {
            salus::check(program, true);
            const auto module = salus::cli::lower_linked(program, files, false);
            mir_digest = compute_mir_digest(module);
            try {
                comparison = salus::mir::matches_host_release(module, target, argv[0], *bin_bytes)
                                 ? "match" : "mismatch";
            } catch (const std::exception&) {
                comparison = "unavailable";
            }
        }
        std::cout << "{\"schema\":\"salus.provenance.v1\",\"reproducible\":"
                  << (comparison == "match" ? "true" : "false")
                  << ",\"profile\":" << (comparison == "match" ? "\"release\"" : "null")
                  << ",\"host_release_comparison\":" << json_escape(comparison)
                  << ",\"entry\":" << json_escape(target)
                  << ",\"source_digest\":" << json_escape(src_digest)
                  << ",\"lockfile_digest\":" << (lock_digest ? json_escape(*lock_digest) : "null");
        if (mir_digest) {
            std::cout << ",\"mir_digest\":" << json_escape(*mir_digest);
        }
        if (kcenon_lock_digest) {
            std::cout << ",\"kcenon_lock_digest\":" << json_escape(*kcenon_lock_digest);
        }
        std::cout << ",\"binary_digest\":" << json_escape(bin_digest)
                  << ",\"binary_size\":" << bin_bytes->size() << "}\n";
        return exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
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
    static constexpr char kTagDomain[] = "salus-seal-tag-v2";
    crypto_blake2b_keyed(tag_key, sizeof(tag_key), key32, sizeof(key32),
                         reinterpret_cast<const std::uint8_t*>(kTagDomain), sizeof(kTagDomain) - 1);
    std::uint8_t seal_tag_raw[32]{};
    crypto_blake2b_keyed(seal_tag_raw, sizeof(seal_tag_raw), tag_key, sizeof(tag_key),
                         reinterpret_cast<const std::uint8_t*>(plain->data()), plain->size());
    const std::string seal_tag = bytes_to_hex(seal_tag_raw, sizeof(seal_tag_raw));
    crypto_wipe(tag_key, sizeof(tag_key));

    const std::int64_t expires_unix = now_unix + static_cast<std::int64_t>(retention_days) * 86400LL;
    const std::string header = "{\"schema\":\"salus.sealed_diag.v2\",\"consent\":" + json_escape(consent) +
                               ",\"retention_days\":" + std::to_string(retention_days) +
                               ",\"channel\":" + json_escape(channel) +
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
    bundle.append("SALDIAG2", 8);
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
    if (raw->size() < 8 + 4 + 16 + 24 + 16 || std::string_view(*raw).substr(0, 8) != "SALDIAG2") {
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

        std::vector<std::size_t> fn_branches(program.functions.size(), 0);
        for (std::size_t fi = 0; fi < program.functions.size(); ++fi) {
            const salus::mir::Index mi = mir_index_of(program.functions[fi]);
            if (mi == salus::mir::none) continue;
            std::size_t branches = 0;
            for (const auto& ins : mod.functions[mi].code) {
                if (ins.op == salus::mir::Op::Branch) ++branches;
            }
            fn_branches[fi] = branches;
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
            } catch (const salus::Diagnostic&) {
            } catch (const std::exception&) {
            }
        }
        mod.entry = orig_entry;
        mod.result_main = orig_result_main;

        std::size_t total_decisions = 0;
        std::cout << "{\"schema\":\"salus.coverage_matrix.v1\",\"functions\":[";
        for (std::size_t fi = 0; fi < program.functions.size(); ++fi) {
            const auto& fn = program.functions[fi];
            const std::size_t decisions = fn_branches[fi];
            total_decisions += decisions;
            if (fi) std::cout << ',';
            std::cout << "{\"name\":" << json_escape(fn.name)
                      << ",\"is_test\":" << (fn.is_test ? "true" : "false")
                      << ",\"mir_decision_points\":" << decisions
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
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

int evidence_command(int argc, char** argv) {
    std::string binary_path, out_dir;
    char safety_class = 0;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--binary" && binary_path.empty() && i + 2 < argc) { binary_path = argv[i + 1]; i += 2; }
        else if (flag == "--safety-class" && !safety_class && i + 2 < argc) {
            const std::string_view cls = argv[i + 1];
            if (cls != "A" && cls != "B")
                return usage_error("evidence --safety-class supports release Class A or B");
            safety_class = cls[0];
            i += 2;
        } else if (flag == "-o" && out_dir.empty() && i + 2 < argc) { out_dir = argv[i + 1]; i += 2; }
        else break;
    }
    if (binary_path.empty() || !safety_class || out_dir.empty() || i != argc - 1)
        return usage_error("expected evidence --binary BIN --safety-class A|B -o OUT_DIR FILE.salproj|FILE.sal");

    const std::string target = entry_file(argv[i]);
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

        const auto mod = salus::cli::lower_linked(program, files, false);
        if (!uses_host_backend(argv[i]))
            return usage_error("evidence requires a standalone host release build");
        try {
            if (!salus::mir::matches_host_release(mod, target, argv[0], *bin_bytes))
                return usage_error("binary does not match a fresh standalone host --release build");
        } catch (const std::exception& e) {
            return usage_error("cannot verify standalone host --release build: " + std::string(e.what()));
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
        const std::string core = "{\"schema\":\"salus.evidence.v1\",\"release_only\":true"
                                 ",\"safety_class\":" + json_escape(std::string(1, safety_class)) +
                                 ",\"entry\":" + json_escape(target) +
                                 ",\"source_digest\":" + json_escape(src_digest) +
                                 ",\"mir_digest\":" + json_escape(mir_digest) +
                                 ",\"binary_digest\":" + json_escape(bin_digest) +
                                 ",\"binary_size\":" + std::to_string(bin_bytes->size()) +
                                 ",\"mir_decision_points\":" + std::to_string(total_decisions) +
                                 ",\"plaintext_allows\":" + std::to_string(allow_count) +
                                 ",\"unsafe_blocks\":" + std::to_string(unsafe_count) +
                                 ",\"extern_functions\":" + std::to_string(program.extern_functions.size());
        const std::string bundle_digest = salus::replay::source_digest(core);
        const std::string manifest = core + ",\"bundle_digest\":" + json_escape(bundle_digest) + "}\n";

        std::error_code ec;
        std::filesystem::create_directories(out_dir, ec);
        if (ec) return usage_error("cannot create evidence directory '" + out_dir + "'");
        const auto manifest_path = std::filesystem::path(out_dir) / "manifest.json";
        const auto aliases_manifest = [&](const std::string& path) {
            return std::filesystem::equivalent(manifest_path, path, ec);
        };
        if (aliases_manifest(binary_path) || aliases_manifest(argv[i]) ||
            std::ranges::any_of(files, [&](const auto& file) { return aliases_manifest(file.path); }))
            return usage_error("evidence manifest would overwrite an input");
        if (!salus::cli::write_file_atomic(manifest_path.string(), manifest, false))
            return usage_error("cannot write evidence manifest");
        std::cout << manifest;
        return exit_ok;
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

    auto extract_doc = [](const std::vector<std::string>& lines, int decl_line) -> std::string {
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
    };

    struct DocItem { std::string kind, name, signature, doc; int line; };
    struct DocModule { std::string module_name, file; std::vector<DocItem> items; };
    std::vector<DocModule> modules;

    for (const auto& path : targets) {
        const auto text = salus::cli::read_file(path);
        if (!text) return usage_error("cannot read source file '" + path + "'");
        std::vector<std::string> lines;
        std::istringstream iss(*text);
        std::string line;
        while (std::getline(iss, line)) lines.push_back(line);
        salus::Program prog;
        try {
            prog = salus::parse(*text);
        } catch (const salus::Diagnostic& d) {
            report(path, d);
            return exit_diagnosed;
        }
        DocModule mod{prog.module_name, path, {}};
        for (const auto& fn : prog.functions) {
            if (!fn.exported) continue;
            std::string sig = (fn.is_async ? "async fn " : "fn ") + fn.name + "(";
            for (std::size_t p = 0; p < fn.params.size(); ++p) {
                if (p) sig += ", ";
                sig += fn.params[p].name + ": " + fn.params[p].type.name;
            }
            sig += ") -> " + fn.result.name;
            mod.items.push_back({"fn", fn.name, sig, extract_doc(lines, fn.pos.line), fn.pos.line});
        }
        for (const auto& st : prog.structures) {
            if (!st.exported) continue;
            const std::string kind = st.variants ? "enum" : "struct";
            mod.items.push_back({kind, st.name, kind + " " + st.name, extract_doc(lines, st.pos.line), st.pos.line});
        }
        for (const auto& c : prog.constants) {
            if (!c.exported) continue;
            mod.items.push_back({"const", c.name, "const " + c.name + ": " + c.type.name,
                                 extract_doc(lines, c.pos.line), c.pos.line});
        }
        modules.push_back(std::move(mod));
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
